// SPDX-License-Identifier: Apache-2.0
#include "qr_net.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_transport_ssl.h"
#include "esp_transport_ws.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

#include "qr_protocol.h"
#include "qr_transport.h"
#include "qwen_realtime.h"

#ifndef CONFIG_ESP_WS_CLIENT_SEPARATE_TX_LOCK
#error "Qwen duplex audio requires the WebSocket client separate TX lock"
#endif

static const char *TAG = "qwen_ws";
static atomic_flag started = ATOMIC_FLAG_INIT;
enum {
    IO_BYTES = 4096,
    RX_SLOTS = 8,
    HANDSHAKE_TIMEOUT_MS = 20000,
    SEND_TIMEOUT_MS = 1500,
    POLL_MS = 50,
    RETRY_MIN_SEC = 2,
    RETRY_MAX_SEC = 60,
    STABLE_SEC = 30,
    RX_STACK = 8192,
    TX_STACK = 5120,
    WS_STACK = 6144,
    RX_PRIORITY = 6,
    TX_PRIORITY = 5,
    WS_PRIORITY = 5,
};

// These are the only error details sent to the UI. Server strings, headers,
// transport errors and URLs must never be forwarded verbatim.
typedef enum {
    NET_OK, NET_LINK, NET_AUTH, NET_LIMIT, NET_REPLY, NET_HANDSHAKE,
    NET_FRAME, NET_BACKLOG, NET_TX, NET_ALLOC, NET_REDIRECT, NET_LOG,
} net_fault_t;

static const char *const reasons[] = {
    [NET_LINK] = "WSS disconnected. Check Wi-Fi, TLS, workspace and region",
    [NET_AUTH] = "Authorization failed. Check the API key and workspace permissions",
    [NET_LIMIT] = "Service limit reached. Check quota or rate limits",
    [NET_REPLY] = "Qwen request failed. Check the workspace, model, voice and VAD",
    [NET_HANDSHAKE] = "Timed out waiting for session.created or session.updated",
    [NET_FRAME] = "Invalid or oversized Qwen message",
    [NET_BACKLOG] = "WebSocket receive queue full",
    [NET_TX] = "WebSocket send failed",
    [NET_ALLOC] = "WebSocket initialization failed",
    [NET_REDIRECT] = "Endpoint redirected. Configure the final workspace WSS URL",
    [NET_LOG] = "Cannot suppress WebSocket transport logs",
};

typedef struct {
    char *data;
    size_t length;
    int64_t arrival_us;
} packet_t;

typedef struct {
    char slots[RX_SLOTS][QR_MESSAGE_MAX + 1];
    int16_t decoded[QR_MESSAGE_MAX * 3 / 4 / sizeof(int16_t)];
    int16_t mic[QR_AUDIO_FRAME_SAMPLES];
    char append[1536];
    char update[768];
    char auth[sizeof(((qr_config_t *)0)->api_key) + 32];
    esp_websocket_client_config_t ws_cfg;
} buffers_t;

typedef struct {
    const qr_config_t *cfg;
    qr_audio_handle_t audio;
    buffers_t *buf;
    QueueHandle_t free_slots;
    QueueHandle_t packets;
    SemaphoreHandle_t tx_idle;
    TaskHandle_t tx;

    // RX owns connection setup and teardown. TX may borrow client only from
    // notification until tx_idle. Destroy joins the callback before pool reuse.
    esp_transport_handle_t ws;
    esp_websocket_client_handle_t client;
    atomic_int fault;

    // Callback only.
    char *incoming;
    qr_fragment_t fragment;

    // RX only.
    qr_session_t session;
    uint32_t cancel_id;
    int64_t update_us;
    int64_t ready_us;
    int64_t last_delta_us;
    uint32_t max_gap_ms;
    uint32_t delta_count;
} net_t;

static void fail(net_t *n, net_fault_t reason)
{
    int ok = NET_OK;
    atomic_compare_exchange_strong(&n->fault, &ok, (int)reason);
}

static void collect_fragment(net_t *n, const esp_websocket_event_data_t *d)
{
    if (d->op_code & 0x08) {
        return;
    }
    if (!n->incoming && xQueueReceive(n->free_slots, &n->incoming, 0) != pdTRUE) {
        fail(n, NET_BACKLOG);
        return;
    }
    qr_piece_result_t result = qr_fragment_push(&n->fragment, n->incoming, d->op_code, d->fin,
                                               d->payload_offset, d->payload_len, d->data_ptr, d->data_len);
    if (result == QR_DROP) {
        // The discarded message may have been a turn boundary. Resynchronize
        // with a fresh session instead of playing audio from the wrong turn.
        xQueueSend(n->free_slots, &n->incoming, 0);
        n->incoming = NULL;
        fail(n, NET_FRAME);
    } else if (result == QR_COMPLETE) {
        packet_t packet = {
            .data = n->incoming,
            .length = n->fragment.used,
            .arrival_us = esp_timer_get_time(),
        };
        if (xQueueSend(n->packets, &packet, 0) != pdTRUE) {
            xQueueSend(n->free_slots, &n->incoming, 0);
            fail(n, NET_BACKLOG);
        }
        n->incoming = NULL;
        n->fragment = (qr_fragment_t){0};
    }
}

static void ws_event(void *arg, esp_event_base_t base, int32_t id, void *event)
{
    (void)base;
    net_t *n = arg;
    const esp_websocket_event_data_t *d = event;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        qr_link.deadline_us = 0;
        break;
    case WEBSOCKET_EVENT_DATA:
        if (d && atomic_load(&n->fault) == NET_OK) {
            qr_tls_frame_progress(d->payload_offset, d->payload_len, d->data_len);
            if (d->op_code == WS_TRANSPORT_OPCODES_CLOSE) {
                fail(n, NET_LINK);
            } else {
                collect_fragment(n, d);
            }
        }
        break;
    case WEBSOCKET_EVENT_ERROR:
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_FINISH: {
        if (qr_link.redirected) {
            fail(n, NET_REDIRECT);
            break;
        }
        int status = d ? d->error_handle.esp_ws_handshake_status_code : 0;
        fail(n, status == 401 || status == 403 ? NET_AUTH : status == 429 ? NET_LIMIT : NET_LINK);
        break;
    }
    default:
        break;
    }
}

static bool start_client(net_t *n)
{
    // IDF 6.1.1 transport_ws includes the entire Upgrade request even in an
    // error-level write-failure log, so suppress that tag before adding auth.
    esp_log_level_set("transport_ws", ESP_LOG_NONE);
    // A redirect Location is untrusted, and the client logs it verbatim.
    esp_log_level_set("websocket_client", ESP_LOG_NONE);
    if (esp_log_level_get("transport_ws") != ESP_LOG_NONE ||
        esp_log_level_get("websocket_client") != ESP_LOG_NONE) {
        fail(n, NET_LOG);
        return false;
    }
    qr_link.tls = esp_transport_ssl_init();
    if (!qr_link.tls) {
        return false;
    }
    esp_transport_ssl_crt_bundle_attach(qr_link.tls, esp_crt_bundle_attach);
    qr_link.gate = esp_transport_init();
    if (!qr_link.gate || !qr_tls_bind()) {
        return false;
    }
    n->ws = esp_transport_ws_init(qr_link.gate);
    if (!n->ws || esp_transport_set_default_port(n->ws, 443) != ESP_OK) {
        return false;
    }
    const char *path = strchr(n->cfg->ws_url + strlen("wss://"), '/');
    int len = snprintf(n->buf->auth, sizeof(n->buf->auth),
                       "Authorization: Bearer %s\r\n", n->cfg->api_key);
    if (!path || len <= 0 || (size_t)len >= sizeof(n->buf->auth)) {
        return false;
    }
    const esp_transport_ws_config_t transport_cfg = {
        .ws_path = path,
        .headers = n->buf->auth,
        .propagate_control_frames = true,
    };
    esp_err_t err = esp_transport_ws_set_config(n->ws, &transport_cfg);
    memset(n->buf->auth, 0, sizeof(n->buf->auth));
    if (err != ESP_OK) {
        return false;
    }
    esp_websocket_client_config_t *wc = &n->buf->ws_cfg;
    wc->uri = n->cfg->ws_url;
    wc->ext_transport = n->ws;
    wc->disable_auto_reconnect = true;
    wc->buffer_size = IO_BYTES;
    wc->network_timeout_ms = 8000;
    wc->ping_interval_sec = 15;
    wc->pingpong_timeout_sec = 30;
    wc->task_stack = WS_STACK;
    wc->task_name = "qwen_ws";
    wc->task_prio = WS_PRIORITY;
    n->client = esp_websocket_client_init(wc);
    return n->client &&
           esp_websocket_register_events(n->client, WEBSOCKET_EVENT_ANY, ws_event, n) == ESP_OK &&
           esp_websocket_client_start(n->client) == ESP_OK;
}

static bool send_text(net_t *n, const char *text, size_t len)
{
    if (atomic_load(&n->fault) != NET_OK) {
        return false;
    }
    if (esp_websocket_client_send_text(n->client, text, (int)len, pdMS_TO_TICKS(SEND_TIMEOUT_MS)) != (int)len) {
        fail(n, NET_TX);
        return false;
    }
    return true;
}

static void uplink(void *arg)
{
    net_t *n = arg;
    static const char prefix[] = "{\"type\":\"input_audio_buffer.append\",\"audio\":\"";
    static const char suffix[] = "\"}";
    const size_t head = sizeof(prefix) - 1;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        buffers_t *b = n->buf;
        memcpy(b->append, prefix, head);
        while (atomic_load(&n->fault) == NET_OK) {
            if (!qr_audio_read(n->audio, b->mic, QR_AUDIO_FRAME_SAMPLES, POLL_MS)) {
                continue;
            }
            size_t encoded = 0;
            if (mbedtls_base64_encode((unsigned char *)b->append + head,
                                      sizeof(b->append) - head - sizeof(suffix), &encoded,
                                      (const unsigned char *)b->mic, sizeof(b->mic)) != 0) {
                fail(n, NET_TX);
                break;
            }
            memcpy(b->append + head + encoded, suffix, sizeof(suffix));
            if (!send_text(n, b->append, head + encoded + sizeof(suffix) - 1)) {
                break;
            }
        }
        xSemaphoreGive(n->tx_idle);
    }
}

static void interrupt_turn(net_t *n, bool cancel)
{
    qr_audio_interrupt(n->audio);
    n->session.active = false;
    if (cancel) {
        // Only control messages use RX. The client serializes complete sends
        // with TX. Mute before touching the network, even on a stalled socket.
        char request[96];
        int len = snprintf(request, sizeof(request),
                           "{\"type\":\"response.cancel\",\"event_id\":\"qr_cancel_%" PRIu32 "\"}",
                           ++n->cancel_id);
        if (len > 0 && (size_t)len < sizeof(request)) {
            send_text(n, request, (size_t)len);
        }
    }
}

static void audio_delta(net_t *n, const char *delta, int64_t arrival_us)
{
    size_t bytes = 0;
    if (mbedtls_base64_decode((unsigned char *)n->buf->decoded, sizeof(n->buf->decoded), &bytes,
                              (const unsigned char *)delta, strlen(delta)) != 0 ||
        bytes == 0 || bytes % sizeof(int16_t)) {
        fail(n, NET_FRAME);
        return;
    }
    if (n->last_delta_us) {
        uint32_t gap_ms = (uint32_t)((arrival_us - n->last_delta_us) / 1000);
        if (gap_ms > n->max_gap_ms) {
            n->max_gap_ms = gap_ms;
        }
    }
    ++n->delta_count;
    n->last_delta_us = arrival_us;
    if (!qr_audio_write(n->audio, n->buf->decoded, bytes / sizeof(int16_t))) {
        ESP_LOGW(TAG, "Playback buffer full, canceling response");
        interrupt_turn(n, true);
    }
}

static void handle_packet(net_t *n, const packet_t *packet)
{
    qr_event_t event;
    qr_action_t action = qr_session_receive(&n->session, packet->data, packet->length, &event);
    switch (action) {
    case QR_UPDATE:
        n->update_us = esp_timer_get_time();
        if (send_text(n, n->buf->update, strlen(n->buf->update))) {
            qr_session_update_sent(&n->session);
        }
        break;
    case QR_ENABLE:
        if (packet->arrival_us < n->update_us || atomic_load(&n->fault) != NET_OK) {
            fail(n, NET_FRAME);
            break;
        }
        n->ready_us = esp_timer_get_time();
        qr_audio_set_ready(n->audio, true);
        xTaskNotifyGive(n->tx);
        qr_status_set("ready", "Session updated. Listening");
        ESP_LOGI(TAG, "Session ready, 16 kHz input / 24 kHz output");
        break;
    case QR_BEGIN:
        n->last_delta_us = 0;
        n->delta_count = 0;
        n->max_gap_ms = 0;
        break;
    case QR_AUDIO:
        audio_delta(n, event.value, packet->arrival_us);
        break;
    case QR_FINISH:
        qr_audio_finish(n->audio);
        ESP_LOGI(TAG, "audio deltas=%" PRIu32 ", max audio delta gap=%" PRIu32 " ms",
                 n->delta_count, n->max_gap_ms);
        break;
    case QR_MUTE:
    case QR_CANCEL:
        interrupt_turn(n, action == QR_CANCEL);
        break;
    case QR_USER_TEXT:
    case QR_ASSISTANT_TEXT:
        if (!strstr(event.value, n->cfg->api_key)) {
            ESP_LOGI(TAG, "%s: %.512s", action == QR_USER_TEXT ? "user" : "assistant", event.value);
        }
        break;
    case QR_TRANSCRIPTION_ERROR:
        ESP_LOGW(TAG, "Input transcription failed");
        break;
    case QR_SERVER_ERROR:
        fail(n, NET_REPLY);
        break;
    case QR_AUTH_ERROR:
        fail(n, NET_AUTH);
        break;
    case QR_LIMIT_ERROR:
        fail(n, NET_LIMIT);
        break;
    case QR_INVALID:
        fail(n, NET_FRAME);
        break;
    case QR_IGNORE:
        break;
    }
    qr_event_free(&event);
}

static bool sta_up(void)
{
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    return sta && esp_netif_is_netif_up(sta) && esp_netif_get_ip_info(sta, &info) == ESP_OK && info.ip.addr;
}

static void run_session(net_t *n)
{
    atomic_store(&n->fault, NET_OK);
    n->session = (qr_session_t){0};
    n->fragment = (qr_fragment_t){0};
    n->incoming = NULL;
    n->ready_us = 0;
    xQueueReset(n->packets);
    xQueueReset(n->free_slots);
    for (int i = 0; i < RX_SLOTS; ++i) {
        char *slot = n->buf->slots[i];
        xQueueSend(n->free_slots, &slot, 0);
    }
    qr_status_set("connecting", "Opening a verified WSS session");
    int64_t deadline = esp_timer_get_time() + HANDSHAKE_TIMEOUT_MS * 1000;
    if (!start_client(n)) {
        fail(n, NET_ALLOC);
    }
    while (atomic_load(&n->fault) == NET_OK) {
        packet_t packet;
        if (!n->ready_us && esp_timer_get_time() >= deadline) {
            fail(n, NET_HANDSHAKE);
        } else if (xQueueReceive(n->packets, &packet, pdMS_TO_TICKS(POLL_MS)) == pdTRUE) {
            if (atomic_load(&n->fault) == NET_OK) {
                handle_packet(n, &packet);
            }
            xQueueSend(n->free_slots, &packet.data, 0);
        } else if (!sta_up()) {
            fail(n, NET_LINK);
        }
    }
    atomic_store(&qr_link.stopped, true);
    qr_audio_set_ready(n->audio, false);
    qr_status_set("error", reasons[atomic_load(&n->fault)]);
    // One TX worker lives for the entire service. Only QR_ENABLE wakes it,
    // so a failed handshake has no in-flight TX and produces no idle token.
    if (n->ready_us) {
        xSemaphoreTake(n->tx_idle, portMAX_DELAY);
    }
    if (n->client) {
        esp_websocket_client_destroy(n->client);
        n->client = NULL;
    }
    if (n->ws) {
        esp_transport_destroy(n->ws);
        n->ws = NULL;
    }
    if (qr_link.gate) {
        esp_transport_destroy(qr_link.gate);
        qr_link.gate = NULL;
    }
    if (qr_link.tls) {
        esp_transport_destroy(qr_link.tls);
        qr_link.tls = NULL;
    }
}

static void rx_worker(void *arg)
{
    net_t *n = arg;
    unsigned delay_sec = RETRY_MIN_SEC;
    for (;;) {
        bool connected = sta_up();
        if (!connected || time(NULL) < 1704067200) { // 2024-01-01 UTC
            qr_status_set("standby", connected ? "Waiting for clock synchronization" : "Waiting for Wi-Fi");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        run_session(n);
        if (n->ready_us && esp_timer_get_time() - n->ready_us >= STABLE_SEC * 1000000LL) {
            delay_sec = RETRY_MIN_SEC;
        }
        net_fault_t fault = atomic_load(&n->fault);
        if (fault == NET_AUTH || fault == NET_LIMIT || fault == NET_REDIRECT || fault == NET_REPLY) {
            delay_sec = RETRY_MAX_SEC;
        }
        ESP_LOGW(TAG, "%s. Retry in %u s", reasons[fault], delay_sec);
        vTaskDelay(pdMS_TO_TICKS(delay_sec * 1000));
        delay_sec = delay_sec < RETRY_MAX_SEC / 2 ? delay_sec * 2 : RETRY_MAX_SEC;
    }
}

esp_err_t qr_net_start(const qr_config_t *cfg, qr_audio_handle_t audio)
{
    if (!audio || !qr_config_valid(cfg) || !cfg->enabled || !cfg->api_key[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (atomic_flag_test_and_set(&started)) {
        return ESP_ERR_INVALID_STATE;
    }
    net_t *n = heap_caps_calloc(1, sizeof(*n), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!n) {
        atomic_flag_clear(&started);
        return ESP_ERR_NO_MEM;
    }
    n->cfg = cfg;
    n->audio = audio;
    atomic_init(&n->fault, NET_OK);
    n->buf = heap_caps_calloc(1, sizeof(*n->buf), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    n->packets = xQueueCreate(RX_SLOTS, sizeof(packet_t));
    n->free_slots = xQueueCreate(RX_SLOTS, sizeof(char *));
    n->tx_idle = xSemaphoreCreateBinary();
    qr_link.io = xSemaphoreCreateMutex();
    if (qr_link.io && n->buf && n->packets && n->free_slots && n->tx_idle &&
        qr_session_update(n->buf->update, sizeof(n->buf->update), cfg->model, cfg->voice, cfg->vad_mode) &&
        xTaskCreate(uplink, "qwen_tx", TX_STACK, n, TX_PRIORITY, &n->tx) == pdPASS) {
        if (xTaskCreate(rx_worker, "qwen_rx", RX_STACK, n, RX_PRIORITY, NULL) == pdPASS) {
            return ESP_OK;
        }
        // TX cannot access n until notified by the RX worker, which did not start.
        vTaskDelete(n->tx);
    }
    if (qr_link.io) {
        vSemaphoreDelete(qr_link.io);
        qr_link.io = NULL;
    }
    if (n->tx_idle) {
        vSemaphoreDelete(n->tx_idle);
    }
    if (n->packets) {
        vQueueDelete(n->packets);
    }
    if (n->free_slots) {
        vQueueDelete(n->free_slots);
    }
    free(n->buf);
    free(n);
    atomic_flag_clear(&started);
    return ESP_ERR_NO_MEM;
}

// SPDX-License-Identifier: Apache-2.0
#include "qr_net.h"
#include "qr_cache.h"
#include "qr_timer.h"
#include "qr_greeting.h"
#include "qr_wake_input.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "cJSON.h"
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
#include "lwip/dns.h"
#include "lwip/tcpip.h"
#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"
#include "qr_rx_pool.h"
#include "qr_worker.h"

#include "qr_protocol.h"
#include "qr_update.h"
#include "qr_persona.h"
#include "qr_profile_memory.h"
#include "engine.h"
#include "qr_diag.h"
#include "qr_voice_job.h"
#include "qr_latency.h"
#include "qr_retry.h"
#include "qr_transport.h"
#include "qwen_realtime.h"
#include "qr_probe.h"

#ifndef CONFIG_ESP_WS_CLIENT_SEPARATE_TX_LOCK
#error "Qwen duplex audio requires the WebSocket client separate TX lock"
#endif

static const char *TAG = "qwen_ws";
static atomic_flag started = ATOMIC_FLAG_INIT;
enum {
    IO_BYTES = 4096,
    HANDSHAKE_TIMEOUT_MS = 20000,
    PREFETCH_TOTAL_MS = 10000,
    PREFETCH_IO_MS = 3500,
    PREFETCH_SEND_MS = 300,
    WAKE_TIMEOUT_MS = 6000,
    SEND_TIMEOUT_MS = 1500,
    POLL_MS = 50,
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
static const char *const reasons[] = {
    [NET_WIFI] = "Wi-Fi unavailable",
    [NET_DNS] = "DNS lookup failed. Check the Wi-Fi network's DNS settings",
    [NET_LINK] = "WSS disconnected. Check Wi-Fi, TLS and the model address",
    [NET_AUTH] = "Authorization failed. Check the API key and workspace permissions",
    [NET_LIMIT] = "Service limit reached. Check quota or rate limits",
    [NET_REPLY] = "Qwen request failed. Check the model address, voice and VAD",
    [NET_HANDSHAKE] = "Timed out waiting for session.created or session.updated",
    [NET_FRAME] = "Invalid or oversized Qwen message",
    [NET_BACKLOG] = "WebSocket receive queue full",
    [NET_TX] = "WebSocket send failed",
    [NET_ALLOC] = "WebSocket initialization failed",
    [NET_REDIRECT] = "Endpoint redirected. Configure the final model address",
    [NET_LOG] = "Cannot suppress WebSocket transport logs",
};

// RX posts bounded commands without waiting. TX is the sole socket writer.
// After the initial update, TX can reuse its buffer for the final tool output.
// RX freezes the end call until TX joins. No mutable RX state crosses tasks.
typedef enum { WIRE_NONE, WIRE_UPDATE, WIRE_COMMIT, WIRE_CREATE,
               WIRE_FAREWELL,
} wire_stage_t;
typedef struct {
    enum { CTRL_UPDATE, CTRL_WAKE, CTRL_CREATE, CTRL_VAD, CTRL_CANCEL,
           CTRL_FAREWELL, CTRL_ALARM,
    } kind;
    unsigned generation;
    union {
        uint32_t cancel_id;
        int64_t deadline;
        qr_timer_info_t alarm;
        const char *vad_mode;
    };
} control_t;

typedef struct {
    char *data;
    size_t length;
    int64_t arrival_us;
    uint32_t epoch;
    wire_stage_t wire;
} packet_t;

typedef struct {
    int16_t mic[2 * QR_AUDIO_FRAME_SAMPLES];
    char append[IO_BYTES + 1];
    char update[QR_UPDATE_CAP];
    qr_skill_set_t skills; // One owner across all WSS attempts of a real wake.
    qr_persona_t persona;
    qr_session_t session;
    qr_action_history_t history;
    qr_exchange_t recent[QR_HISTORY_TURNS];
    int64_t history_until;
    uint8_t history_slot;
    char auto_memory[QR_MEMORY_BYTES + 1];
    bool memory_called;
    char auth[sizeof(((qr_config_t *)0)->api_key) + 32];
    esp_websocket_client_config_t ws_cfg;
} buffers_t;

typedef struct {
    const qr_config_t *cfg;
    qr_audio_handle_t audio;
    buffers_t *buf;
    qr_rx_pool_t *rx_pool;
    QueueHandle_t free_slots;
    QueueHandle_t packets;
    QueueHandle_t controls;
    bool tx_started;
    atomic_bool mic_enabled;
    atomic_uint generation;
    atomic_int wire;
    SemaphoreHandle_t tx_idle;
    TaskHandle_t tx;

    // RX owns connection setup and teardown. TX may borrow client only from
    // notification until tx_idle. Destroy joins the callback before pool reuse.
    esp_transport_handle_t ws;
    esp_websocket_client_handle_t client;
    qr_transport_t *transport;
    atomic_int fault;
    atomic_uint max_send_ms;
    atomic_uint pending_packets;
    atomic_bool hold_uplink;

    // Callback only.
    char *incoming;
    int64_t incoming_us;
    uint32_t incoming_epoch;
    wire_stage_t incoming_wire;
    qr_fragment_t fragment;

    // RX owns session state. TX reads the immutable prefetch deadline and
    // sets wake_pending on preemption. committed is published by WIRE_COMMIT.
    qr_dialog_t dialog;
    int64_t prefetch_deadline_us;
    int64_t speech_end_us;
    bool keep_error;
    qr_timer_info_t alarm_wake; // RX only, until the first proactive audio delta.
    atomic_bool wake_pending; // First attempt only, through the first greeting audio.
    bool greeting_turn; // Diagnostic only. Retained through response.done.
    int64_t wake_deadline_us;
    struct {
        int64_t taken, connect, enabled, upload, committed, confirmed;
    } wake_us;
    uint32_t cancel_id;
    int64_t update_us;
    int64_t ready_us;
    int64_t last_delta_us;
    uint32_t max_gap_ms;
    uint32_t delta_count;
    unsigned max_queue_ms;
    unsigned max_handler_ms;
    unsigned barges;
    unsigned overflows;
    bool ended_by_tool;
    bool local_sleep;
    qr_action_t pending_tool;
    int64_t clear_wait_us;
    uint32_t turn_epoch;
    qr_voice_lane_t voice;
    bool vad_interrupted;
    const char *turn_end;
} net_t;

static void fail(net_t *n, net_fault_t reason)
{
    qr_first_fault(&n->fault, reason);
}

static void fail_reply(net_t *n, const char *branch)
{
    fail(n, NET_REPLY);
    ESP_LOGW(TAG, "NET_REPLY branch=%s", branch);
}

// TX and the WebSocket callback must not read RX-owned session state.
static void fail_frame(net_t *n, const char *branch, size_t length)
{
    fail(n, NET_FRAME);
    ESP_LOGW(TAG, "NET_FRAME branch=%s prefetch=%d wire=%d len=%zu",
             branch, n->prefetch_deadline_us != 0, atomic_load(&n->wire), length);
}

static void collect_fragment(net_t *n, const esp_websocket_event_data_t *d)
{
    if (d->op_code & 0x08) {
        return;
    }
    if (!n->incoming) {
        if (xQueueReceive(n->free_slots, &n->incoming, 0) != pdTRUE) {
            fail(n, NET_BACKLOG);
            return;
        }
        // Include fragmented messages. TX cannot outrun an unparsed response.created.
        atomic_fetch_add(&n->pending_packets, 1);
        n->incoming_wire = atomic_load(&n->wire);
        n->incoming_epoch = qr_voice_epoch();
        n->incoming_us = esp_timer_get_time();
    }
    size_t used = n->fragment.used;
    qr_piece_result_t result = qr_fragment_push(&n->fragment, n->incoming, d->op_code, d->fin,
                                               d->payload_offset, d->payload_len, d->data_ptr, d->data_len);
    if (result == QR_DROP) {
        // The discarded message may have been a turn boundary. Resynchronize
        // with a fresh session instead of playing audio from the wrong turn.
        fail(n, NET_FRAME);
        ESP_LOGW(TAG, "NET_FRAME branch=%s prefetch=%d wire=%d opcode=%d fin=%d offset=%d total=%d len=%d used=%zu",
                 n->fragment.drop_reason, n->prefetch_deadline_us != 0, n->incoming_wire,
                 d->op_code, d->fin, d->payload_offset, d->payload_len, d->data_len, used);
        xQueueSend(n->free_slots, &n->incoming, 0);
        n->incoming = NULL;
        atomic_fetch_sub(&n->pending_packets, 1);
    } else if (result == QR_COMPLETE) {
        packet_t packet = {
            .data = n->incoming,
            .length = n->fragment.used,
            .arrival_us = n->incoming_us,
            .epoch = n->incoming_epoch,
            .wire = n->incoming_wire,
        };
        if (xQueueSend(n->packets, &packet, 0) != pdTRUE) {
            xQueueSend(n->free_slots, &n->incoming, 0);
            fail(n, NET_BACKLOG);
            atomic_fetch_sub(&n->pending_packets, 1);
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
    case WEBSOCKET_EVENT_CONNECTED: {
        qr_connect_stats_t stats = qr_transport_connected(n->transport);
        ESP_LOGI(TAG, "connect_ms tls=%u ws=%u ticket_attempt=%d cold_retry=%d",
                 stats.tls_ms, stats.ws_ms, stats.ticket_attempt, stats.cold_retry);
        break;
    }
    case WEBSOCKET_EVENT_DATA:
        if (d && atomic_load(&n->fault) == NET_OK) {
            qr_transport_frame_progress(n->transport, d->payload_offset, d->payload_len, d->data_len);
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
        if (qr_transport_redirected(n->transport)) {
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
    esp_transport_handle_t gate = qr_transport_open(n->transport, &n->fault, n->cfg->ws_url,
                                                     n->prefetch_deadline_us != 0);
    if (!gate) return false;
    n->ws = esp_transport_ws_init(gate);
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
    wc->network_timeout_ms = n->prefetch_deadline_us ? PREFETCH_IO_MS : 8000;
    wc->ping_interval_sec = 15;
    wc->pingpong_timeout_sec = 30;
    wc->task_stack = WS_STACK;
    wc->task_name = "qwen_ws";
    wc->task_prio = WS_PRIORITY;
    n->client = esp_websocket_client_init(wc);
    if (!n->client ||
        esp_websocket_register_events(n->client, WEBSOCKET_EVENT_ANY, ws_event, n) != ESP_OK ||
        esp_websocket_client_start(n->client) != ESP_OK) return false;
    n->tx_started = true;
    xTaskNotifyGive(n->tx);
    return true;
}

// RX and TX both preserve a consumed edge through prefetch teardown.
// The deadline is immutable from worker notification until TX joins.
static bool prefetch_stop(net_t *n)
{
    if (n->wake_pending || qr_audio_take_wake(n->audio, 0)) {
        n->wake_pending = true;
        fail(n, NET_SLEEP);
    } else if (esp_timer_get_time() >= n->prefetch_deadline_us) {
        fail_reply(n, "prefetch_deadline");
    }
    return atomic_load(&n->fault) != NET_OK;
}

static bool send_text(void *ctx, const char *text, size_t len)
{
    net_t *n = ctx;
    // Recheck for speech before each synthetic chunk, commit and create.
    if (atomic_load(&n->fault) != NET_OK || (n->prefetch_deadline_us && prefetch_stop(n))) {
        return false;
    }
    int64_t start = esp_timer_get_time();
    unsigned timeout = n->prefetch_deadline_us ? PREFETCH_SEND_MS : SEND_TIMEOUT_MS;
    int sent = esp_websocket_client_send_text(n->client, text, (int)len, pdMS_TO_TICKS(timeout));
    qr_record_peak(&n->max_send_ms, esp_timer_get_time() - start);
    if (sent != (int)len) {
        fail(n, NET_TX);
        return false;
    }
    return true;
}

static const char append_prefix[] = "{\"type\":\"input_audio_buffer.append\",\"audio\":\"";
static const char append_suffix[] = "\"}";
// Three PCM16 samples encode to eight characters. Leave the terminating
// NUL in scratch only, outside the WS payload.
enum {
    APPEND_OVERHEAD = sizeof(append_prefix) + sizeof(append_suffix) - 2,
    WAKE_BATCH_SAMPLES = (IO_BYTES - APPEND_OVERHEAD) / 8 * 3,
};
_Static_assert(QR_UPDATE_CAP >= IO_BYTES + 1 && WAKE_BATCH_SAMPLES > 0, "wake append scratch");

static size_t encode_append(net_t *n, char *dst, size_t cap, const int16_t *pcm, size_t bytes)
{
    const size_t head = sizeof(append_prefix) - 1;
    if (cap <= APPEND_OVERHEAD) {
        fail(n, NET_TX);
        return 0;
    }
    memcpy(dst, append_prefix, head);
    size_t encoded = 0;
    if (mbedtls_base64_encode((unsigned char *)dst + head, cap - APPEND_OVERHEAD, &encoded,
                              (const unsigned char *)pcm, bytes) != 0) {
        fail(n, NET_TX);
        return 0;
    }
    memcpy(dst + head + encoded, append_suffix, sizeof(append_suffix));
    return APPEND_OVERHEAD + encoded;
}

static bool enqueue(net_t *n, control_t command)
{
    command.generation = atomic_load(&n->generation);
    if (xQueueSend(n->controls, &command, 0) == pdTRUE) return true;
    fail(n, NET_BACKLOG);
    return false;
}

static void upload_wake(net_t *n, const control_t *cmd)
{
    size_t samples = 0;
    const int16_t *pcm = qr_wake_input(&samples);
    if (!pcm || !samples) {
        fail_frame(n, "wake_input", samples * sizeof(*pcm));
        return;
    }
    char *scratch = n->buf->append;
    for (;;) {
        if (esp_timer_get_time() >= cmd->deadline) {
            fail_reply(n, "wake_upload_deadline");
            return;
        }
        if (!samples) break;
        size_t chunk = samples > WAKE_BATCH_SAMPLES ? WAKE_BATCH_SAMPLES : samples;
        size_t length = encode_append(n, scratch, IO_BYTES + 1, pcm, chunk * sizeof(*pcm));
        if (!length || !send_text(n, scratch, length)) return;
        pcm += chunk;
        samples -= chunk;
    }
    static const char commit[] = "{\"type\":\"input_audio_buffer.commit\"}";
    n->wake_us.committed = esp_timer_get_time();
    atomic_store(&n->wire, WIRE_COMMIT);
    send_text(n, commit, sizeof(commit) - 1);
}

static bool send_farewell(void *ctx, const char *text, size_t len, bool create)
{
    net_t *n = ctx;
    // Published with the command and immutable until TX joins, like calls[0].
    if (esp_timer_get_time() >= n->buf->session.farewell_deadline_us) {
        fail(n, NET_SLEEP);
        return false;
    }
    if (create) atomic_store(&n->wire, WIRE_FAREWELL);
    return send_text(n, text, len);
}

static bool send_alarm(net_t *n, const qr_timer_info_t *alarm)
{
    static const char prefix[] = "{\"type\":\"conversation.item.create\",\"item\":{"
        "\"type\":\"message\",\"role\":\"user\",\"content\":[{\"type\":\"input_text\",\"text\":";
    static const char suffix[] = "}]}}";
    char message[320];
    int len = snprintf(message, sizeof(message),
        "[系统定时提醒] 你刚才帮用户设置的倒计时（%d秒%s%s）时间到了。"
        "请结合当前人设，用一句简短自然有温度的话主动提醒用户，不套模板、不调用工具。",
        alarm->seconds, alarm->label[0] ? "，" : "", alarm->label);
    char *frame = n->buf->append;
    cJSON text = {.type = cJSON_String | cJSON_IsReference, .valuestring = message};
    memcpy(frame, prefix, sizeof(prefix) - 1);
    if (len <= 0 || len >= (int)sizeof(message) ||
        !cJSON_PrintPreallocated(&text, frame + sizeof(prefix) - 1,
                                 sizeof(n->buf->append) - sizeof(prefix) - sizeof(suffix), false)) {
        fail_frame(n, "alarm_encode", len > 0 ? (size_t)len : 0);
        return false;
    }
    size_t used = strlen(frame);
    memcpy(frame + used, suffix, sizeof(suffix));
    return send_text(n, frame, used + sizeof(suffix) - 1);
}

static void transmit_control(net_t *n, const control_t *cmd)
{
    char *scratch = n->buf->append;
    switch (cmd->kind) {
    case CTRL_FAREWELL:
        if (!qr_farewell_transmit(&n->buf->session.calls[0], n->buf->update, sizeof(n->buf->update),
                                  send_farewell, n)) fail(n, NET_TX);
        break;
    case CTRL_UPDATE: {
        size_t len = strlen(n->buf->update);
        atomic_store(&n->wire, WIRE_UPDATE);
        if (send_text(n, n->buf->update, len)) {
            ESP_LOGI(TAG, "session.update sent prefetch=%d len=%zu", n->prefetch_deadline_us != 0, len);
        }
        break;
    }
    case CTRL_WAKE:
        upload_wake(n, cmd);
        break;
    case CTRL_ALARM:
        if (cmd->generation != atomic_load(&n->generation) || !send_alarm(n, &cmd->alarm)) break;
        if (cmd->generation != atomic_load(&n->generation)) break;
        // fall through
    case CTRL_CREATE: {
        static const char create[] = "{\"type\":\"response.create\"}";
        atomic_store(&n->wire, WIRE_CREATE);
        send_text(n, create, sizeof(create) - 1);
        break;
    }
    case CTRL_VAD:
        if (!qr_restore_vad(scratch, sizeof(n->buf->append), cmd->vad_mode)) {
            fail_frame(n, "vad_encode", 0);
        } else {
            send_text(n, scratch, strlen(scratch));
        }
        break;
    case CTRL_CANCEL: {
        if (cmd->generation != atomic_load(&n->generation)) break;
        int len = snprintf(scratch, sizeof(n->buf->append),
                           "{\"type\":\"response.cancel\",\"event_id\":\"qr_cancel_%" PRIu32 "\"}",
                           cmd->cancel_id);
        if (len > 0 && (size_t)len < sizeof(n->buf->append)) send_text(n, scratch, (size_t)len);
        else fail_frame(n, "cancel_encode", len > 0 ? (size_t)len : 0);
        break;
    }
    }
}

static void uplink(void *arg)
{
    net_t *n = arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        buffers_t *b = n->buf;
        while (atomic_load(&n->fault) == NET_OK) {
            control_t cmd;
            bool mic = atomic_load(&n->mic_enabled);
            if (xQueueReceive(n->controls, &cmd, mic ? 0 : pdMS_TO_TICKS(POLL_MS)) == pdTRUE) {
                transmit_control(n, &cmd);
                continue;
            }
            if (!mic) continue;
            if (!qr_voice_transmit(&n->voice, send_text, n)) {
                fail(n, NET_TX);
                break;
            }
            uint32_t first, second;
            if (!qr_audio_read(n->audio, b->mic, QR_AUDIO_FRAME_SAMPLES, POLL_MS, &first)) {
                continue;
            }
            // Two 32 ms frames still fit one WS write, halving TLS and JSON
            // overhead. Flush a lone frame on timeout instead of padding it.
            bool pair = qr_audio_read(n->audio, b->mic + QR_AUDIO_FRAME_SAMPLES,
                                      QR_AUDIO_FRAME_SAMPLES, POLL_MS, &second);
            if (pair && first != second) {
                continue;
            }
            size_t bytes = pair ? sizeof(b->mic) : sizeof(b->mic) / 2;
            size_t length = encode_append(n, b->append, sizeof(b->append), b->mic, bytes);
            if (!length) {
                break;
            }
            // Include packets in the RX handler, not just those still queued.
            // Once empty, this batch predates any subsequent response.created.
            while (atomic_load(&n->pending_packets) && atomic_load(&n->fault) == NET_OK) {
                vTaskDelay(1);
            }
            // Discard frames captured while waiting for the tool reply.
            if (atomic_load(&n->fault) != NET_OK || atomic_load(&n->hold_uplink) ||
                uxQueueMessagesWaiting(n->controls) || !qr_audio_can_send(n->audio, first)) {
                continue;
            }
            // RX can seal the session while this iteration waits on the audio lock.
            if (!atomic_load(&n->mic_enabled)) continue;
            if (!send_text(n, b->append, length)) {
                break;
            }
        }
        xSemaphoreGive(n->tx_idle);
    }
}

static void report_turn(net_t *n, const char *reason)
{
    qr_diag_turn(n->max_gap_ms, n->vad_interrupted);
    n->vad_interrupted = false;
    ESP_LOGI(TAG, "turn=%s deltas=%" PRIu32 " max audio delta gap=%" PRIu32
             " ms max_send=%u ms max_queue=%u ms max_handler=%u ms",
             reason, n->delta_count, n->max_gap_ms, atomic_exchange(&n->max_send_ms, 0),
             n->max_queue_ms, n->max_handler_ms);
    n->max_queue_ms = n->max_handler_ms = 0;
    n->delta_count = n->max_gap_ms = 0;
}

static void cancel_turn(net_t *n)
{
    n->local_sleep = false;
    qr_voice_cancel(&n->voice);
    qr_greeting_abort();
    n->pending_tool = QR_IGNORE;
    n->speech_end_us = 0;
    qr_persona_settle(&n->buf->persona, NULL, false);
    if (qr_session_interrupt(&n->buf->session)) {
        // Never wait for a stalled socket on RX.
        enqueue(n, (control_t){.kind = CTRL_CANCEL, .cancel_id = ++n->cancel_id});
    }
}

static void audio_delta(net_t *n, const char *delta, int64_t arrival_us, bool silent)
{
    size_t bytes = 0;
    if (mbedtls_base64_decode((unsigned char *)n->rx_pool->decoded, sizeof(n->rx_pool->decoded), &bytes,
                              (const unsigned char *)delta, strlen(delta)) != 0 ||
        bytes == 0 || bytes % sizeof(int16_t)) {
        qr_greeting_abort();
        if (!silent) fail_frame(n, "audio_decode", strlen(delta));
        else ESP_LOGW(TAG, "prefetch_audio_decode len=%zu", strlen(delta));
        return;
    }
    if (silent || n->greeting_turn) qr_greeting_pcm(n->rx_pool->decoded, bytes / sizeof(int16_t));
    if (silent) return;
    if (n->last_delta_us) {
        uint32_t gap_ms = (uint32_t)((arrival_us - n->last_delta_us) / 1000);
        if (gap_ms > n->max_gap_ms) {
            n->max_gap_ms = gap_ms;
        }
    }
    ++n->delta_count;
    n->last_delta_us = arrival_us;
    if (n->speech_end_us) {
        uint32_t ms = qr_reply_elapsed_ms(n->speech_end_us, arrival_us);
        n->speech_end_us = 0;
        if (ms) {
            qr_diag_timing(QR_TIMING_REPLY, ms);
            ESP_LOGI(TAG, "speech_end_to_first_delta=%" PRIu32 " ms", ms);
        }
    }
    if (!qr_audio_write(n->audio, n->rx_pool->decoded, bytes / sizeof(int16_t))) {
        ++n->overflows;
        qr_audio_interrupt(n->audio);
        cancel_turn(n);
        n->turn_end = "buffer_full";
    }
}

static void sync_followup(net_t *n, bool listening)
{
    qr_session_t *s = &n->buf->session;
    n->dialog.idle_seconds = n->cfg->idle_seconds;
    qr_dialog_settle(&n->dialog, s, listening, esp_timer_get_time());
    atomic_store(&n->hold_uplink, s->followup.hold_uplink || qr_voice_holds(&n->voice));
}

static void request_alarm(net_t *n, const qr_timer_info_t *alarm)
{
    // A reminder is a reply, never a new spoken turn authorizing tools.
    qr_session_t *s = &n->buf->session;
    atomic_store(&n->hold_uplink, true);
    s->followup = (qr_followup_t){.hold_uplink = true};
    s->wait_for_speech = false;
    s->awaiting_reply = true;
    n->speech_end_us = 0;
    qr_dialog_speech_end(&n->dialog, esp_timer_get_time());
    enqueue(n, (control_t){.kind = CTRL_ALARM, .alarm = *alarm});
}

static void commit_wake(net_t *n)
{
    n->wake_us.upload = esp_timer_get_time();
    n->wake_deadline_us = n->wake_us.upload + WAKE_TIMEOUT_MS * 1000;
    if (enqueue(n, (control_t){.kind = CTRL_WAKE, .deadline = n->wake_deadline_us})) {
        n->buf->session.phase = QR_WAIT_WAKE_COMMIT;
    }
}

static void start_uplink(net_t *n, bool greeting)
{
    // Restore only turn detection. WS ordering puts this before all mic
    // appends, even if response.created precedes the second session.updated.
    if (n->wake_pending) {
        if (!enqueue(n, (control_t){.kind = CTRL_VAD, .vad_mode = n->cfg->vad_mode})) return;
        n->wake_pending = greeting;
    }
    n->ready_us = esp_timer_get_time();
    atomic_store(&n->mic_enabled, true);
    qr_status_set("ready", "Session updated. Listening");
}

static unsigned elapsed_ms(int64_t start, int64_t end)
{
    // An entire response can already be queued when the RX task resumes.
    return end > start ? (unsigned)((end - start) / 1000) : 0;
}

static void send_update(net_t *n)
{
    n->update_us = esp_timer_get_time();
    if (enqueue(n, (control_t){.kind = CTRL_UPDATE})) {
        qr_session_update_sent(&n->buf->session);
    }
}

// Boot traffic never enters the live handler: in particular QR_ENABLE
// cannot promote a microphone, and QR_BEGIN cannot start playback or tools.
static void prefetch_packet(net_t *n, qr_action_t action, qr_event_t *event, int64_t arrival_us)
{
    qr_session_t *s = &n->buf->session;
    switch (action) {
    case QR_UPDATE:
        send_update(n);
        return;
    case QR_ENABLE:
        commit_wake(n);
        return;
    case QR_WAKE_COMMITTED: {
        if (enqueue(n, (control_t){.kind = CTRL_CREATE})) {
            s->wake_response = true;
            s->silent_wake = true;
        }
        return;
    }
    case QR_BEGIN:
        qr_greeting_begin(s);
        break;
    case QR_AUDIO:
        audio_delta(n, event->value, arrival_us, true);
        break;
    case QR_ASSISTANT_TEXT:
    case QR_FINISH:
    case QR_IGNORE:
        break;
    default:
        fail_reply(n, "prefetch_packet");
        return;
    }
    qr_greeting_event(s, action, event);
    if (event->silent && !s->silent_wake) fail(n, NET_SLEEP);
}

static bool take_word(const char **text, const char *const words[])
{
    for (unsigned i = 0; words[i]; ++i) {
        size_t len = strlen(words[i]);
        if (!strncasecmp(*text, words[i], len)) {
            *text += len;
            return true;
        }
    }
    return false;
}

// Match the entire ASR item. A question mark, quote or unknown word vetoes it.
static bool sleep_request(const char *text)
{
    static const char *const prefixes[] = {
        "Sophia", "索菲亚", "索菲娅", "请", "你", "好的", "好吧", "行了", "行吧", "没事了", NULL
    };
    static const char *const commands[] = {
        "关机", "休眠", "退下", "休息", "去休息", "去睡觉", "闭嘴", "安静", "别说了", "不用你了",
        "没事了", "晚安", "拜拜", "再见", "回见", "先去忙了", "先聊到这里", "先聊到这", NULL
    };
    static const char *const particles[] = {"吧", "了", "啊", "呀", "嘛", "哦", "呢", "哈", NULL};
    static const char *const punctuation[] = {" ", "　", "，", ",", "。", ".", "！", "!", "…", "~", "～", NULL};
    do {
        while (take_word(&text, punctuation)) {}
        // “没事了” can stand alone or introduce a second, explicit dismissal.
        const char *tail = text;
        if (take_word(&tail, commands)) {
            while (take_word(&tail, particles) || take_word(&tail, punctuation)) {}
            if (!*tail) return true;
        }
    } while (take_word(&text, prefixes));
    return false;
}

// A destructive model call needs an explicit, complete command from the
// matching user transcription. Quotes, negations and other speech fail closed.
static bool clear_request(const char *text)
{
    static const char *const filler[] = {
        "Sophia", "索菲亚", "索菲娅", "请你", "请", "帮我", "麻烦你", "给我", "我要", "我想", "现在",
        "把", "将", "我的", "我", "当前成员", "当前", "个人", "的", "一下", "吧", "掉",
        " ", "，", ",", "。", ".", "！", "!", NULL
    };
    static const char *const verbs[] = {"清除", "删除", "删掉", "忘记", "忘掉", NULL};
    static const char *const all[] = {"所有", "全部", "一切", "都", "全", NULL};
    static const char *const target[] = {"记忆库", "记忆", NULL};
    static const char *const empty[] = {"清空", NULL};
    bool verb = false, whole = false, memory = false;
    while (*text) {
        if (take_word(&text, filler)) continue;
        if (take_word(&text, empty)) verb = whole = true;
        else if (take_word(&text, verbs)) verb = true;
        else if (take_word(&text, all)) whole = true;
        else if (take_word(&text, target)) memory = true;
        else return false;
    }
    return verb && whole && memory;
}

static bool small_talk(const char *text)
{
    static const char *const words[] = {
        "Sophia", "索菲亚", "索菲娅", "你好吗", "你好", "您好", "在吗", "在不在", "你在吗", "哈喽",
        "早上好", "下午好", "晚上好", "早安", "嗨", "hello", "hi", "喂", "谢谢你", "谢谢",
        "好的", "好吧", "可以了", "不用了", "不用你了", "我没叫你", "没叫你", "叫错了", "误唤醒",
        "我先去忙了", "先去忙了", "先聊到这里", "先聊到这", "先这样", "再见", "晚安", "拜拜", "回见", "下次见",
        "我去睡觉了", "我要睡了", "我先睡了", "你先", "再聊", "你可以", "就这样", "请",
        "关机", "休眠", "去睡觉", "退下", "闭嘴", "安静", "别说了", "你休息", "休息", "去休息",
        "嗯", "哦", "好", "吧", "啊", "呀", "啦", "了", "呢", "嘛", "吗", "喵", " ", "，", "。", "！",
        "？", "、", "…", ",", ".", "!", "?", NULL
    };
    while (*text && take_word(&text, words)) {}
    return !*text;
}

// Only acknowledgements are ordered against their matching request. A queued
// notification or an error is not an early session.updated acknowledgement.
static const char *packet_error(const net_t *n, const packet_t *packet, qr_action_t action,
                                const qr_event_t *event)
{
    if (action == QR_INVALID) return event->invalid_reason;
    if (action == QR_ENABLE) {
        if (packet->arrival_us < n->update_us) return "update_order";
        if (packet->wire < WIRE_UPDATE) return "update_wire";
    }
    if (action == QR_WAKE_COMMITTED) {
        if (packet->arrival_us < n->wake_us.upload) return "commit_order";
        if (packet->wire < WIRE_COMMIT) return "commit_wire";
    }
    if (action == QR_BEGIN) {
        if (event->greeting && packet->wire < WIRE_CREATE) return "create_wire";
        if (n->prefetch_deadline_us && (!event->greeting || !event->silent)) return "prefetch_begin";
    }
    return NULL;
}

static const char *frame_type(const qr_event_t *event)
{
    static const char *const known[] = {
        "session.created", "session.updated", "error", "rate_limits.updated", "input_audio_buffer.committed",
        "response.created", "response.done", "response.audio.delta", "response.function_call_arguments.done",
    };
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(event->root, "type"));
    if (!type) return "-";
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); ++i) {
        if (!strcmp(type, known[i])) return known[i];
    }
    return "other";
}

static void handle_packet(net_t *n, const packet_t *packet)
{
    qr_event_t event;
    qr_session_t *session = &n->buf->session;
    int phase = session->phase;
    bool had_audio = session->has_audio; // QR_MUTE clears this in the parser.
    if (session->farewell_deadline_us && session->awaiting_reply) {
        session->wait_for_speech = packet->wire != WIRE_FAREWELL;
    }
    qr_action_t action = qr_session_receive(session, packet->data, packet->length, &event);
    qr_voice_observe(&n->voice, session);
    // Snapshot the outgoing handshake stage at the first fragment, not
    // after dequeue. A queued command cannot authorize an earlier packet.
    const char *reason = packet_error(n, packet, action, &event);
    if (reason) {
        fail(n, NET_FRAME);
        ESP_LOGW(TAG, "NET_FRAME branch=%s prefetch=%d len=%zu type=%s phase=%d wire=%d update_delta_us=%" PRId64,
                 reason, n->prefetch_deadline_us != 0, packet->length, frame_type(&event), phase,
                 packet->wire, n->update_us ? packet->arrival_us - n->update_us : 0);
        qr_event_free(&event);
        return;
    }
    if (phase == QR_WAIT_UPDATED && packet->arrival_us < n->update_us) {
        ESP_LOGI(TAG, "pre_update_event type=%s len=%zu wire=%d update_delta_us=%" PRId64,
                 frame_type(&event), packet->length, packet->wire, packet->arrival_us - n->update_us);
    }
    if (action == QR_ENABLE && atomic_load(&n->fault) != NET_OK) {
        qr_event_free(&event);
        return;
    }
    if (n->prefetch_deadline_us) {
        prefetch_packet(n, action, &event, packet->arrival_us);
        qr_event_free(&event);
        return;
    }
    if (session->asr != QR_ASR_ACCEPTED || event.revoke_tools || action == QR_TOOLS || action == QR_SLEEP) {
        n->local_sleep = false;
    }
    if (action == QR_MUTE || action == QR_BARGE || action == QR_BEGIN) {
        atomic_fetch_add(&n->generation, 1);
        qr_voice_cancel(&n->voice);
        n->pending_tool = QR_IGNORE;
        if (session->speaking) n->turn_epoch = packet->epoch;
    }
    n->buf->memory_called |= session->memory_called;
    if (event.revoke_tools && (session->voice_pending || n->pending_tool != QR_IGNORE ||
                               session->speaking || session->user_turn || session->tools_allowed ||
                               session->awaiting_reply)) {
        cancel_turn(n);
        qr_audio_interrupt(n->audio);
    }
    bool was_playing = false;
    if (event.server_stop != QR_STOP_NONE) {
        qr_diag_server_stop(event.server_stop == QR_STOP_INCOMPLETE);
        was_playing = qr_audio_playing(n->audio);
    }
    switch (action) {
    case QR_UPDATE:
        send_update(n);
        break;
    case QR_ENABLE:
        qr_diag_connected(session->output_hz);
        qr_audio_set_ready(n->audio, true, session->output_hz);
        n->wake_us.enabled = esp_timer_get_time();
        if (n->wake_pending && qr_audio_wake_greeting(n->audio)) {
            commit_wake(n);
        } else {
            if (n->alarm_wake.id) {
                // Release any Sophia probe that started while WSS was connecting.
                qr_audio_wake_quiet(n->audio, true);
                if (strcmp(n->cfg->vad_mode, "server_vad")) {
                    enqueue(n, (control_t){.kind = CTRL_VAD, .vad_mode = "server_vad"});
                }
                request_alarm(n, &n->alarm_wake);
            }
            start_uplink(n, false);
        }
        ESP_LOGI(TAG, "Session ready, 16000 Hz input / %u Hz output", session->output_hz);
        break;
    case QR_WAKE_COMMITTED: {
        n->wake_us.confirmed = esp_timer_get_time();
        bool greeting = qr_audio_wake_quiet(n->audio, false);
        if (!greeting || enqueue(n, (control_t){.kind = CTRL_CREATE})) {
            session->wake_response = greeting;
            start_uplink(n, greeting);
        }
        break;
    }
    case QR_BEGIN:
        n->greeting_turn = event.greeting && n->wake_pending;
        if (n->greeting_turn) qr_greeting_begin(session);
        // Keep capturing a possible continuation until greeting audio arrives.
        if (!n->wake_pending && !qr_audio_begin(n->audio)) {
            // A stop for the previous reply raced the parser. Never issue an
            // untargeted cancel for the new ID.
            qr_session_interrupt(session);
            break;
        }
        // A superseding response may arrive without a preceding done event.
        qr_persona_begin(&n->buf->persona, session);
        if (!session->tools_allowed && !session->followup.tool_reply) {
            n->speech_end_us = 0;
        }
        if (n->max_gap_ms) {
            qr_diag_turn(n->max_gap_ms, false);
        }
        n->last_delta_us = 0;
        n->delta_count = 0;
        n->max_gap_ms = 0;
        break;
    case QR_AUDIO:
        if (n->wake_pending) {
            if (!qr_audio_wake_quiet(n->audio, true)) {
                n->wake_pending = false;
                cancel_turn(n);
                ESP_LOGI(TAG, "wake_retract=first_delta_gate");
                break;
            }
            if (!qr_audio_begin_greeting(n->audio)) {
                fail_reply(n, "begin_greeting");
                break;
            }
        }
        audio_delta(n, event.value, packet->arrival_us, false);
        if (atomic_load(&n->fault) == NET_OK && session->active) {
            if (n->wake_pending) {
                ESP_LOGI(TAG, "wake_ms prep=%u created=%u updated=%u quiet=%u send=%u ack=%u first=%u",
                         elapsed_ms(n->wake_us.taken, n->wake_us.connect),
                         elapsed_ms(n->wake_us.connect, n->update_us),
                         elapsed_ms(n->update_us, n->wake_us.enabled),
                         elapsed_ms(n->wake_us.enabled, n->wake_us.upload),
                         elapsed_ms(n->wake_us.upload, n->wake_us.committed),
                         elapsed_ms(n->wake_us.committed, n->wake_us.confirmed),
                         elapsed_ms(n->wake_us.confirmed, packet->arrival_us));
            }
            n->wake_pending = false;
            n->alarm_wake.id = 0;
        }
        break;
    case QR_SPEECH_END:
        // Playback can extend the dialogue, never a mutation's authority.
        session->action_deadline_us = packet->arrival_us + 30000000LL;
        n->speech_end_us = packet->arrival_us;
        qr_dialog_speech_end(&n->dialog, esp_timer_get_time());
        break;
    case QR_SLEEP:
    case QR_TOOLS:
        if (action == QR_SLEEP && qr_farewell_start(session, esp_timer_get_time())) {
            atomic_store(&n->mic_enabled, false);
            atomic_store(&n->hold_uplink, true);
        }
        qr_persona_discard_turn(&n->buf->persona);
        // A response.done may precede seconds of queued sound. A local stop
        // during that tail must still be able to revoke the command.
        qr_audio_finish(n->audio, true);
        if (!session->audio_finished) {
            n->turn_end = "tool";
        }
        // A final transcription can trail response.done. Only a destructive
        // clear needs its actual words before the batch takes the grant.
        n->clear_wait_us = 0;
        if (action == QR_TOOLS && session->asr == QR_ASR_COMMITTED) {
            for (unsigned i = 0; i < session->call_count; ++i) {
                const qr_tool_action_t *a = &session->calls[i].action;
                if (a->type == QR_ACTION_MEMORY && a->memory.op == QR_MEMORY_CLEAR_ALL) {
                    n->clear_wait_us = packet->arrival_us + 1500000LL;
                    break;
                }
            }
        }
        n->pending_tool = action;
        break;
    case QR_FINISH:
        if (n->wake_pending) {
            fail_reply(n, "greeting_finished_without_audio");
            break;
        }
        qr_audio_finish(n->audio, false);
        n->turn_end = event.server_stop == QR_STOP_INCOMPLETE ? "length_limit" : "complete";
        break;
    case QR_MUTE:
        n->wake_pending = false;
        n->speech_end_us = 0;
        qr_persona_discard_turn(&n->buf->persona);
        if (!session->speaking) {
            qr_audio_interrupt(n->audio);
            n->turn_end = "server_cancel";
        }
        break;
    case QR_BARGE:
        n->wake_pending = false;
        n->speech_end_us = 0;
        qr_persona_discard_turn(&n->buf->persona);
        // Playback already drained. The server was only missing response.done.
        ++n->barges;
        n->vad_interrupted = true;
        n->turn_end = "vad_interrupt";
        break;
    case QR_USER_TEXT: {
        buffers_t *b = n->buf;
        n->local_sleep = session->grant.authorized && !session->call_count && sleep_request(event.value);
        session->grant.clear_requested = clear_request(event.value);
        qr_persona_stage(&b->persona, event.value);
        // Keep the last substantive utterance, never the final "goodbye".
        char excerpt[QR_MEMORY_BYTES + 1];
        if (b->persona.loaded && b->persona.profile.active && !session->speech_only && !b->memory_called &&
            !n->local_sleep && !session->grant.clear_requested && !small_talk(event.value) &&
            qr_profile_auto_text(event.value, excerpt)) strcpy(b->auto_memory, excerpt);
        break;
    }
    case QR_ASSISTANT_TEXT:
        // Transcripts may contain private data. Never echo them to UART.
        qr_persona_reply(&n->buf->persona, event.value);
        break;
    case QR_TRANSCRIPTION_ERROR:
        ESP_LOGW(TAG, "Input transcription failed");
        break;
    case QR_SERVER_ERROR:
        fail_reply(n, "server_error");
        break;
    case QR_AUTH_ERROR:
        fail(n, NET_AUTH);
        break;
    case QR_LIMIT_ERROR:
        fail(n, NET_LIMIT);
        break;
    case QR_INVALID: // Rejected by packet_error before either dispatch path.
    case QR_IGNORE:
        break;
    }
    // Log only after servicing any urgent mute.
    if (event.server_stop != QR_STOP_NONE) {
        ESP_LOGI(TAG, "server_stop=%s reason=%s greeting=%d audio=%d audio_done=%d playing=%d",
                 event.server_stop == QR_STOP_INCOMPLETE ? "incomplete" : "cancelled",
                 event.stop_reason, n->greeting_turn, had_audio, session->audio_finished, was_playing);
    }
    // Retract on server cancel, supersession or a new utterance. A successful
    // response still has to survive the locally interruptible playback tail.
    qr_greeting_event(session, action, &event);
    qr_persona_settle(&n->buf->persona, session, false);
    sync_followup(n, false);
    // Empty, aborted or cancelled responses do not need another RX poll.
    if (session->farewell_deadline_us && qr_farewell_finished(session, esp_timer_get_time(), false)) {
        fail(n, NET_SLEEP);
    }
    qr_event_free(&event);
}

static void poll_playback(net_t *n, int64_t arrival_us)
{
    qr_session_t *s = &n->buf->session;
    bool tool_ready;
    if (qr_audio_poll(n->audio, arrival_us ? arrival_us : esp_timer_get_time(), &s->input_blocked, &tool_ready)) {
        if (s->farewell_deadline_us) {
            fail(n, NET_SLEEP);
            return;
        }
        cancel_turn(n);
        qr_dialog_wake(&n->dialog, esp_timer_get_time());
        atomic_store(&n->hold_uplink, false);
        report_turn(n, "local_interrupt");
        if (atomic_load(&n->fault) == NET_OK) {
            qr_audio_resume(n->audio);
        }
        return;
    }
    // Keep the utterance local until response.created has supplied the
    // greeting ID. Otherwise a late create can consume the next user turn.
    if (n->wake_pending && s->active && qr_audio_wake_continuing(n->audio)) {
        cancel_turn(n);
        n->wake_pending = false;
        qr_audio_wake_quiet(n->audio, true);
        ESP_LOGI(TAG, "wake_retract=continuation");
    }
    bool listening = qr_audio_listening(n->audio);
    if (s->farewell_deadline_us) {
        if (qr_farewell_finished(s, esp_timer_get_time(), listening)) {
            fail(n, NET_SLEEP);
        } else if (tool_ready && n->pending_tool == QR_SLEEP) {
            n->pending_tool = QR_IGNORE;
            // Keep capture gated until qr_audio_begin switches to the farewell.
            enqueue(n, (control_t){.kind = CTRL_FAREWELL});
        }
        return;
    }
    qr_persona_settle(&n->buf->persona, s, listening || tool_ready);
    if (listening && !arrival_us && !n->wake_pending && !s->speaking && !s->active &&
        !s->voice_pending && !s->awaiting_reply && !s->user_turn && !s->tools_allowed &&
        n->pending_tool == QR_IGNORE && !atomic_load(&n->pending_packets)) {
        // audio.done may precede response.done and its final tool list.
        if (n->local_sleep && s->turn_completed && s->grant.authorized && !s->call_count) {
            n->ended_by_tool = true;
            n->dialog.awake = false;
            fail(n, NET_SLEEP);
            return;
        }
        qr_timer_info_t fired;
        if (qr_timer_poll(n->audio, &fired)) request_alarm(n, &fired);
    }
    if (tool_ready && n->pending_tool != QR_IGNORE && !atomic_load(&n->pending_packets)) {
        if (s->asr == QR_ASR_COMMITTED && esp_timer_get_time() < n->clear_wait_us) return;
        qr_action_t action = n->pending_tool;
        n->pending_tool = QR_IGNORE;
        if (action == QR_SLEEP) {
            n->ended_by_tool = true;
            n->dialog.awake = false;
            fail(n, NET_SLEEP);
        } else {
            int64_t expiry = n->dialog.last_activity_us + 30000000LL;
            if (n->dialog.followup_deadline_us && expiry > n->dialog.followup_deadline_us) {
                expiry = n->dialog.followup_deadline_us;
            }
            qr_voice_state_t state = qr_voice_submit(&n->voice, s, n->turn_epoch, expiry);
            if (state == QR_VOICE_ALLOC) fail(n, NET_ALLOC);
            else if (state == QR_VOICE_STALE) cancel_turn(n);
            // Release capture while the VM works. Fresh VAD owns the next turn.
            qr_audio_tool_done(n->audio);
        }
    }
    // Close the mic handoff before TX can observe a queued result. A still
    // running VM leaves it open again in sync_followup below.
    if (s->voice_pending) atomic_store(&n->hold_uplink, true);
    qr_voice_state_t state = qr_voice_poll(&n->voice, s, arrival_us);
    if (state == QR_VOICE_STALE) cancel_turn(n);
    else if (state == QR_VOICE_RESUMED) n->dialog.last_activity_us = esp_timer_get_time();
    sync_followup(n, listening);
}

static bool sta_up(void)
{
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    return sta && esp_netif_is_netif_up(sta) && esp_netif_get_ip_info(sta, &info) == ESP_OK && info.ip.addr;
}

static void wake_failed(net_t *n)
{
    if (n->wake_pending) {
        n->wake_pending = false;
        qr_audio_set_ready(n->audio, false, 0);
        qr_audio_wake_failed(n->audio);
    }
}

static void reset_session(net_t *n)
{
    qr_voice_cancel(&n->voice);
    n->turn_epoch = 0;
    atomic_store(&n->wire, WIRE_NONE);
    atomic_store(&n->mic_enabled, false);
    atomic_store(&n->fault, NET_OK);
    qr_session_reset(&n->buf->session);
    if (!n->prefetch_deadline_us) {
        qr_voice_bind(&n->voice, &n->buf->session, &n->buf->history, &n->buf->persona);
        n->voice.default_city = n->cfg->default_city;
        n->voice.amap_key = n->cfg->amap_key;
    }
    n->buf->session.skills = n->buf->skills;
    n->greeting_turn = false;
    n->fragment = (qr_fragment_t){0};
    n->incoming = NULL;
    n->update_us = 0;
    n->ready_us = 0;
    n->speech_end_us = 0;
    atomic_store(&n->hold_uplink, false);
    n->ended_by_tool = false;
    n->local_sleep = false;
    n->vad_interrupted = false;
    n->turn_end = NULL;
    n->barges = n->overflows = 0;
    n->max_queue_ms = n->max_handler_ms = 0;
    n->delta_count = n->max_gap_ms = 0;
    atomic_store(&n->max_send_ms, 0);
    atomic_store(&n->pending_packets, 0);
    n->pending_tool = QR_IGNORE;
    qr_transport_reset(n->transport); // also covers failures before the TLS bind
    xQueueReset(n->packets);
    xQueueReset(n->free_slots);
    for (int i = 0; i < QR_RX_SLOTS; ++i) {
        char *slot = n->rx_pool->slots[i];
        xQueueSend(n->free_slots, &slot, 0);
    }
}

static void close_client(net_t *n, qr_wifi_lease_t *lease)
{
    // Join TX before replacing its immutable update, deadline or socket.
    // No command in this bounded queue owns memory outside the service.
    if (n->tx_started) {
        xSemaphoreTake(n->tx_idle, portMAX_DELAY);
        n->tx_started = false;
    }
    xQueueReset(n->controls);
    if (n->client) {
        esp_websocket_client_destroy(n->client);
        n->client = NULL;
    }
    if (!qr_wifi_end(lease)) {
        vTaskDelay(1);
        if (!qr_wifi_end(lease)) {
            ESP_LOGW(TAG, "Wi-Fi power policy restore failed");
        }
    }
}

static void close_transports(net_t *n, bool first_attempt, net_fault_t fault)
{
    if (n->ws) {
        esp_transport_destroy(n->ws);
        n->ws = NULL;
    }
    bool save = first_attempt && fault == NET_SLEEP && n->ready_us;
    qr_transport_close(n->transport, save ? n->cfg->ws_url : NULL);
}

static bool run_session(net_t *n)
{
    bool idle_timeout = false;
    bool first_attempt = n->wake_pending;
    bool tool_cued = false;
    reset_session(n);
    qr_status_set("connecting", "Opening a verified WSS session");
    qr_wifi_lease_t lease = {0};
    bool no_sleep = qr_wifi_begin(&lease);
    int64_t deadline = esp_timer_get_time() + HANDSHAKE_TIMEOUT_MS * 1000;
    n->wake_us.connect = esp_timer_get_time();
    if (!start_client(n)) {
        fail(n, NET_ALLOC);
    }
    while (atomic_load(&n->fault) == NET_OK) {
        packet_t packet;
        TickType_t wait = pdMS_TO_TICKS(POLL_MS);
        if (n->buf->session.farewell_deadline_us) {
            int64_t left = n->buf->session.farewell_deadline_us - esp_timer_get_time();
            if (left <= 0) {
                fail(n, NET_SLEEP);
                break;
            }
            if (left < POLL_MS * 1000) wait = pdMS_TO_TICKS((left + 999) / 1000);
        }
        bool received = xQueueReceive(n->packets, &packet, wait ? wait : 1) == pdTRUE;
        int64_t start = esp_timer_get_time();
        bool playing = qr_audio_playing(n->audio);
        qr_session_t *s = &n->buf->session;
        qr_indicator_voice_t indicator = qr_voice_indicator(&n->voice, s, n->ready_us != 0,
                                                            false, playing, start);
        // The cue itself briefly reports SPEAKING. Latch until this tool batch ends.
        if (!s->voice_pending) tool_cued = false;
        if (indicator == QR_IND_PROCESSING && !s->speaking && !tool_cued) {
            tool_cued = true;
            qr_audio_tool_cue(n->audio);
        }
        qr_indicator_voice(indicator);
        net_fault_t expired =
            n->buf->session.farewell_deadline_us ? NET_OK :
            qr_receive_deadline(&n->dialog, start, n->buf->session.speaking,
                                playing, n->ready_us ? 0 : deadline,
                                received ? packet.arrival_us : 0);
        if (n->wake_pending && n->wake_deadline_us && start >= n->wake_deadline_us) {
            fail_reply(n, "wake_response_deadline");
        }
        if (expired != NET_OK) {
            idle_timeout = expired == NET_SLEEP && n->ready_us && !n->wake_pending;
            fail(n, expired);
        }
        if (atomic_load(&n->fault) == NET_OK) {
            poll_playback(n, received ? packet.arrival_us : 0);
        }
        if (received) {
            if (atomic_load(&n->fault) == NET_OK) {
                unsigned queued = (unsigned)((start - packet.arrival_us + 999) / 1000);
                if (queued > n->max_queue_ms) {
                    n->max_queue_ms = queued;
                }
                handle_packet(n, &packet);
                unsigned cost = (unsigned)((esp_timer_get_time() - start + 999) / 1000);
                if (cost > n->max_handler_ms) {
                    n->max_handler_ms = cost;
                }
                if (n->turn_end) {
                    report_turn(n, n->turn_end);
                    n->turn_end = NULL;
                }
            }
            atomic_fetch_sub(&n->pending_packets, 1);
            xQueueSend(n->free_slots, &packet.data, 0);
        } else if (!sta_up()) {
            fail(n, NET_WIFI);
        }
    }
    // Link loss, timeout, decoder errors and server cancellation are all final.
    if (n->buf->session.farewell_deadline_us) {
        n->ended_by_tool = true;
        n->dialog.awake = false;
    }
    qr_voice_cancel(&n->voice);
    qr_transport_stop(n->transport);
    qr_greeting_abort();
    if (n->wake_pending) {
        wake_failed(n);
    } else {
        qr_audio_set_ready(n->audio, false, 0);
    }
    // Only RX publishes lifecycle changes. Callback and TX failures compete
    // for the first fault, but cannot update a completed or subsequent wake.
    net_fault_t fault = atomic_load(&n->fault);
    qr_diag_issue(qr_session_issue(fault, n->ready_us != 0, n->ended_by_tool));
    // The local chime already delivered the alarm. Don't retry or hold a red fault.
    if (n->alarm_wake.id) n->dialog.awake = false;
    if (n->dialog.awake && fault != NET_REPLY) {
        qr_status_set("error", reasons[fault]);
    }
    close_client(n, &lease);
    const char *reason = reasons[fault];
    if (n->ended_by_tool) {
        reason = n->local_sleep ? "local_sleep_fallback" : "end_tool";
    } else if (fault == NET_SLEEP) {
        reason = n->ready_us ? "idle_timeout" : "handshake_expired";
    }
    qr_io_stats_t stats = qr_transport_stats(n->transport);
    ESP_LOGI(TAG, "session closed: %s; vad_interrupts=%u buffer_full=%u tx_timeout=%d rx_timeout=%d"
             " ps_none=%d nodelay=%d", reason, n->barges, n->overflows,
             stats.tx_timeout, stats.rx_timeout, no_sleep, stats.nodelay);
    report_turn(n, "close");
    close_transports(n, first_attempt, fault);
    return idle_timeout && fault == NET_SLEEP && !n->ended_by_tool;
}

static void *allocate_rx(size_t bytes)
{
    return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void dispose_rx(void *pool)
{
    // The pool may contain transcripts or decoded speech.
    mbedtls_platform_zeroize(pool, sizeof(qr_rx_pool_t));
    heap_caps_free(pool);
}

// Client destruction has joined the callback. No fragment can arrive
// after this point, so all borrowed slot references can now be retired.
static void release_rx(net_t *n)
{
    n->incoming = NULL;
    n->fragment = (qr_fragment_t){0};
    xQueueReset(n->packets);
    xQueueReset(n->free_slots);
    qr_rx_pool_release(&n->rx_pool, dispose_rx);
    mbedtls_platform_zeroize(n->buf->update, sizeof(n->buf->update));
    // The sealed calls may contain text even after the worker has retired.
    mbedtls_platform_zeroize(n->buf->session.calls, sizeof(n->buf->session.calls));
}

// ESP-TLS resolves synchronously, outside its connect timeout. Prime the
// resolver on the TCP/IP thread before entering it. A late callback only
// updates this boot-only result. TLS still authenticates the original host.
static atomic_int boot_dns;

static void dns_complete(const char *name, const ip_addr_t *addr, void *arg)
{
    (void)name;
    (void)arg;
    atomic_store(&boot_dns, addr ? 1 : -1);
}

static void resolve_boot_host(void *arg)
{
    const net_t *n = arg; // Immutable configuration lives until reboot.
    const char *host = n->cfg->ws_url + strlen("wss://");
    const char *end = strchr(host, '/');
    char name[128];
    if (!end || end == host || (size_t)(end - host) >= sizeof(name)) {
        atomic_store(&boot_dns, -1);
        return;
    }
    memcpy(name, host, end - host);
    name[end - host] = 0;
    ip_addr_t addr;
    err_t result = dns_gethostbyname(name, &addr, dns_complete, NULL);
    if (result != ERR_INPROGRESS) atomic_store(&boot_dns, result == ERR_OK ? 1 : -1);
}

static void prefetch(net_t *n)
{
    int64_t start = esp_timer_get_time();
    n->prefetch_deadline_us = start + PREFETCH_TOTAL_MS * 1000;
    if (prefetch_stop(n)) goto done;
    // Prefetch uses shared character/growth and the selected voice mask.
    // Keep people, memories, history, skills and microphone input local.
    qr_persona_t *p = &n->buf->persona;
    qr_persona_open(p, n->cfg);
    bool prepared = p->loaded && qr_cache_prepare(&p->profile);
    prepared = prepared && !prefetch_stop(n) &&
               qr_prefetch_update(n->buf->update, sizeof(n->buf->update), n->cfg, &p->profile);
    qr_persona_close(p);
    if (!prepared || prefetch_stop(n) ||
        tcpip_try_callback(resolve_boot_host, n) != ERR_OK) goto done;
    while (!atomic_load(&boot_dns) && !prefetch_stop(n)) vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    if (atomic_load(&boot_dns) != 1 || prefetch_stop(n) || !sta_up() ||
        !qr_rx_pool_acquire(&n->rx_pool, allocate_rx)) goto done;

    reset_session(n);
    n->buf->session.input_blocked = true;
    qr_wifi_lease_t lease = {0};
    qr_wifi_begin(&lease);
    if (!prefetch_stop(n) && !start_client(n)) fail(n, NET_ALLOC);
    while (!prefetch_stop(n)) {
        packet_t packet;
        if (xQueueReceive(n->packets, &packet, pdMS_TO_TICKS(POLL_MS)) == pdTRUE) {
            if (!prefetch_stop(n)) handle_packet(n, &packet);
            atomic_fetch_sub(&n->pending_packets, 1);
            xQueueSend(n->free_slots, &packet.data, 0);
        } else if (!sta_up()) {
            fail(n, NET_WIFI);
        }
    }
    qr_transport_stop(n->transport);
    close_client(n, &lease);
    close_transports(n, false, atomic_load(&n->fault));
done:
    n->prefetch_deadline_us = 0;
    bool published = qr_greeting_publish();
    release_rx(n);
    ESP_LOGI(TAG, "boot_prefetch=%s elapsed_ms=%u",
             published ? "published" : n->wake_pending ? "preempted" : "failed",
             elapsed_ms(start, esp_timer_get_time()));
}

typedef struct {
    uint8_t slot;
    qr_profile_revision_t revision;
    qr_memory_request_t req;
} auto_save_t;

static bool save_current(void *ctx)
{
    return engine_epoch_valid(*(const uint32_t *)ctx);
}

static void save_memory(void *ctx, uint32_t epoch)
{
    auto_save_t *job = ctx;
    if (save_current(&epoch) &&
        qr_memory_mutate(job->slot, job->revision, &job->req, save_current, &epoch,
                         NULL, NULL) != QR_PROFILE_OK) {
        ESP_LOGW(TAG, "Session memory not saved");
    }
    mbedtls_platform_zeroize(job, sizeof(*job));
    free(job);
}

static void remember_session(buffers_t *b)
{
    if (!b->memory_called && b->auto_memory[0] && b->persona.loaded && b->persona.profile.active) {
        // Independent copy: RX can re-arm immediately. A changed slot or
        // revision (especially a later clear) invalidates this write.
        auto_save_t *job = heap_caps_calloc(1, sizeof(*job), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (job) {
            job->slot = b->persona.profile.active;
            job->revision = b->persona.profile.revision;
            job->req.op = QR_MEMORY_AUTO;
            strcpy(job->req.text, b->auto_memory);
            if (!engine_voice_submit(save_memory, job)) {
                mbedtls_platform_zeroize(job, sizeof(*job));
                free(job);
                ESP_LOGW(TAG, "Session memory worker busy");
            }
        }
    }
    mbedtls_platform_zeroize(b->auto_memory, sizeof(b->auto_memory));
}

static void clear_history(buffers_t *b)
{
    memset(&b->history, 0, sizeof(b->history));
    memset(b->recent, 0, sizeof(b->recent));
    b->history_until = 0;
}

static void rx_worker(void *arg)
{
    net_t *n = arg;
    qr_wifi_ps_init();
    buffers_t *b = n->buf;
    qr_cache_bind(n->cfg);
    bool boot = true;
    for (;;) {
        qr_audio_set_ready(n->audio, false, 0);
        qr_audio_arm_wake(n->audio);
        if (!n->keep_error) {
            qr_status_set("sleeping", "Say Sophia to start");
        }
        n->alarm_wake.id = 0;
        while (!qr_audio_take_wake(n->audio, 125)) {
            if (qr_timer_poll(n->audio, &n->alarm_wake)) {
                if (sta_up() && time(NULL) >= 1704067200) break;
                n->alarm_wake.id = 0;
            }
            if (qr_profile_take_history_reset() ||
                (b->history_until && esp_timer_get_time() >= b->history_until)) clear_history(b);
            if (boot && sta_up() && time(NULL) >= 1704067200) {
                boot = false;
                qr_probe_voice_active(true);
                prefetch(n);
                if (n->wake_pending) break;
                qr_probe_voice_active(false);
            }
            qr_transport_expire(n->transport, n->cfg->ws_url);
        }
        boot = false;
        n->wake_us.taken = esp_timer_get_time();
        qr_probe_voice_active(true);
        qr_indicator_voice(QR_IND_CONNECTING);
        bool idle_timeout = false;
        n->voice.reload_profile = false;
        n->wake_pending = !n->alarm_wake.id;
        if (n->wake_pending) qr_audio_connecting(n->audio);
        n->wake_deadline_us = 0;
        qr_diag_wake();
        n->ended_by_tool = false;
        n->keep_error = false;
        qr_dialog_wake(&n->dialog, esp_timer_get_time());
        n->buf->skills = (qr_skill_set_t){.snapshot = skill_registry_acquire()};
        b->memory_called = false;
        qr_profile_session_active(true);
        // The previous TX and audio borrowers have retired. Only a real wake
        // may change this snapshot, never a WSS retry.
        qr_service_apply_wake();
        const char *effective = qr_effective_voice(n->cfg);
        // Custom IDs have no QRA2 slot, so the handoff uses its 80 ms cue.
        bool changed = qr_cache_bind(n->cfg);
        if (changed) qr_audio_set_voice(n->audio, effective);
        qr_persona_open(&b->persona, n->cfg);
        if (!qr_profile_take_history_reset() && !changed && b->history_until > n->wake_us.taken &&
            b->persona.loaded &&
            b->history_slot == b->persona.profile.active) {
            memcpy(b->persona.prior, b->recent, sizeof(b->recent));
            b->history_until = 0;
        } else {
            clear_history(b);
        }
        if (n->buf->persona.loaded) qr_service_profile_applied(n->buf->persona.profile.revision);
        qr_cache_prepare(n->buf->persona.loaded ? &n->buf->persona.profile : NULL);
        if (n->wake_pending) qr_audio_cache_ready(n->audio);
        qr_retry_t retry = {0};
        int64_t retry_at = 0;
        while (qr_dialog_poll(&n->dialog, esp_timer_get_time(), false, false)) {
            if (esp_timer_get_time() < retry_at) {
                vTaskDelay(pdMS_TO_TICKS(POLL_MS));
                continue;
            }
            bool connected = sta_up();
            if (!connected || time(NULL) < 1704067200) { // 2024-01-01 UTC
                qr_transport_expire(n->transport, NULL);
                wake_failed(n);
                qr_diag_issue(connected ? QR_ISSUE_CLOCK : QR_ISSUE_WIFI);
                if (n->alarm_wake.id) break;
                qr_status_set("standby", connected ? "Waiting for clock synchronization" : "Waiting for Wi-Fi");
                retry_at = esp_timer_get_time() + 1000000;
                continue;
            }
            if (!qr_rx_pool_acquire(&n->rx_pool, allocate_rx)) {
                n->keep_error = !n->alarm_wake.id;
                n->dialog.awake = false;
                qr_diag_issue(QR_ISSUE_LOCAL);
                if (n->keep_error) qr_status_set("error", "Insufficient contiguous PSRAM for audio reception. Wake again to retry");
                ESP_LOGE(TAG, "RX pool needs %zuB PSRAM, largest block=%zuB", sizeof(qr_rx_pool_t),
                         heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                break;
            }
            qr_voice_reload(&n->voice, n->cfg);
            if (!qr_persona_prepare(&n->buf->persona,
                                    &n->buf->skills,
                                    n->cfg, n->buf->update,
                                    sizeof(n->buf->update), n->wake_pending)) {
                n->keep_error = !n->alarm_wake.id;
                n->dialog.awake = false;
                qr_diag_issue(QR_ISSUE_LOCAL);
                if (n->keep_error) qr_status_set("error", "Cannot prepare session. Check the model and voice");
                break;
            }
            idle_timeout = run_session(n);
            if (!qr_dialog_poll(&n->dialog, esp_timer_get_time(), false, false)) {
                break;
            }
            bool stable = n->ready_us && esp_timer_get_time() - n->ready_us >= STABLE_SEC * 1000000LL;
            net_fault_t fault = atomic_load(&n->fault);
            unsigned delay_sec = qr_retry_delay(&retry, fault, stable);
            // A minute-long retry outlasts the entire wake window. Re-arm now.
            if (delay_sec >= 60) {
                n->dialog.awake = false;
                break;
            }
            qr_indicator_voice(QR_IND_CONNECTING);
            ESP_LOGW(TAG, "%s. Retry in %u s if awake", reasons[fault], delay_sec);
            retry_at = esp_timer_get_time() + delay_sec * 1000000LL;
        }
        wake_failed(n);
        if (idle_timeout) qr_audio_idle_timeout(n->audio);
        else if (!n->ended_by_tool) qr_audio_wake_failed(n->audio);
        // history guards tool replays. Only confirmed persona excerpts carry
        // conversation context, and qr_persona_close wipes that snapshot.
        if (!qr_profile_take_history_reset() && idle_timeout && b->persona.loaded && !n->voice.reload_profile) {
            memcpy(b->recent, b->persona.prior, sizeof(b->recent));
            b->history_slot = b->persona.profile.active;
            b->history_until = esp_timer_get_time() + 300000000LL;
        } else {
            clear_history(b);
        }
        qr_indicator_voice(QR_IND_IDLE);
        if (n->keep_error) qr_transport_expire(n->transport, NULL);
        if (qr_greeting_publish()) ESP_LOGI(TAG, "wake cache refreshed");
        // Audio has released the cached clip. Drop a greeting captured
        // under the old persona, including an unacknowledged durable edit.
        qr_cache_prepare(n->buf->persona.loaded && !n->voice.reload_profile ?
                         &n->buf->persona.profile : NULL);
        release_rx(n);
        qr_session_reset(&n->buf->session);
        skill_registry_release(n->buf->skills.snapshot);
        n->buf->skills = (qr_skill_set_t){0};
        remember_session(b);
        if (qr_persona_close(&n->buf->persona) != QR_PROFILE_OK) {
            ESP_LOGW(TAG, "Local profile edit not saved");
        }
        qr_profile_session_active(false);
        qr_diag_end(n->ended_by_tool);
        qr_probe_voice_active(false);
    }
}

esp_err_t qr_net_start(const qr_config_t *cfg, qr_audio_handle_t audio)
{
    if (!audio || !qr_config_valid(cfg) || qr_config_needs_workspace(cfg) || !cfg->enabled || !cfg->api_key[0]) {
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
    atomic_init(&n->wire, WIRE_NONE);
    atomic_init(&n->mic_enabled, false);
    atomic_init(&n->wake_pending, false);
    atomic_init(&n->generation, 0);
    atomic_init(&n->max_send_ms, 0);
    atomic_init(&n->pending_packets, 0);
    atomic_init(&n->hold_uplink, false);
    qr_voice_init(&n->voice, &n->fault, &n->pending_packets, esp_timer_get_time);
    n->buf = heap_caps_calloc(1, sizeof(*n->buf), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    n->controls = xQueueCreate(6, sizeof(control_t));
    n->packets = xQueueCreate(QR_RX_SLOTS, sizeof(packet_t));
    n->free_slots = xQueueCreate(QR_RX_SLOTS, sizeof(char *));
    n->tx_idle = xSemaphoreCreateBinary();
    n->transport = qr_transport_create();
    if (n->transport && n->buf && n->controls && n->packets && n->free_slots && n->tx_idle &&
        qr_worker_start(uplink, "qwen_tx", TX_STACK, n, TX_PRIORITY, &n->tx)) {
        // RX also configures Wi-Fi and TLS. Keep that control path on internal RAM.
        if (xTaskCreate(rx_worker, "qwen_rx", RX_STACK, n, RX_PRIORITY, NULL) == pdPASS) {
            return ESP_OK;
        }
        // TX cannot access n until notified by the RX worker, which did not start.
        qr_worker_delete(n->tx);
    }
    qr_transport_destroy(n->transport);
    if (n->tx_idle) {
        vSemaphoreDelete(n->tx_idle);
    }
    if (n->controls) vQueueDelete(n->controls);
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

// SPDX-License-Identifier: Apache-2.0
#include "qr_net.h"
#include "qr_cache.h"
#include "qr_greeting.h"
#include "qr_wake_input.h"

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
#include "lwip/dns.h"
#include "lwip/tcpip.h"
#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"
#include "qr_rx_pool.h"
#include "qr_worker.h"

#include "qr_protocol.h"
#include "qr_update.h"
#include "qr_persona.h"
#include "qr_diag.h"
#include "qr_light.h"
#include "qr_latency.h"
#include "qr_retry.h"
#include "qr_transport.h"
#include "qwen_realtime.h"

#ifndef CONFIG_ESP_WS_CLIENT_SEPARATE_TX_LOCK
#error "Qwen duplex audio requires the WebSocket client separate TX lock"
#endif

static const char *TAG = "qwen_ws";
static atomic_flag started = ATOMIC_FLAG_INIT;
enum {
    IO_BYTES = 4096,
    HANDSHAKE_TIMEOUT_MS = 20000,
    PREFETCH_TOTAL_MS = 6000,
    PREFETCH_IO_MS = 1200,
    PREFETCH_SEND_MS = 300,
    WAKE_TIMEOUT_MS = 6000,
    REFRESH_BIND_MS = 800, // Includes upload and commit. Normal mic FIFO is 1280 ms.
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

typedef struct {
    char *data;
    size_t length;
    int64_t arrival_us;
} packet_t;

typedef struct {
    int16_t mic[2 * QR_AUDIO_FRAME_SAMPLES];
    char append[3072];
    char update[QR_UPDATE_CAP];
    qr_persona_t persona;
    qr_session_t session;
    char auth[sizeof(((qr_config_t *)0)->api_key) + 32];
    esp_websocket_client_config_t ws_cfg;
#if QR_TLS_CACHE
    char ticket_url[sizeof(((qr_config_t *)0)->ws_url)];
#endif
} buffers_t;

typedef struct {
    const qr_config_t *cfg;
    qr_audio_handle_t audio;
    buffers_t *buf;
    qr_rx_pool_t *rx_pool;
    QueueHandle_t free_slots;
    QueueHandle_t packets;
    SemaphoreHandle_t tx_idle;
    TaskHandle_t tx;

    // RX owns connection setup and teardown. TX may borrow client only from
    // notification until tx_idle. Destroy joins the callback before pool reuse.
    esp_transport_handle_t ws;
    esp_websocket_client_handle_t client;
#if QR_TLS_CACHE
    esp_transport_handle_t cached_tls; // RX only, closed socket, one use.
    int64_t expires_us;
#endif
    atomic_int fault;
    atomic_uint max_send_ms;
    atomic_uint pending_packets;
    atomic_bool hold_uplink;

    // Callback only.
    char *incoming;
    int64_t incoming_us;
    qr_fragment_t fragment;

    // RX only.
    qr_dialog_t dialog;
    int64_t prefetch_deadline_us;
    int64_t speech_end_us;
    bool keep_error;
    bool wake_pending; // First attempt only, through the first greeting audio.
    bool refresh_wait; // Hot hit: no mic append before create attribution or fallback.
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
    qr_action_t pending_tool;
    bool vad_interrupted;
    const char *turn_end;
} net_t;

static void fail(net_t *n, net_fault_t reason)
{
    qr_first_fault(&n->fault, reason);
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
        n->incoming_us = esp_timer_get_time();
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
            .arrival_us = n->incoming_us,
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
        ESP_LOGI(TAG, "connect_ms tls=%u ws=%u ticket_attempt=%d cold_retry=%d",
                 (unsigned)((qr_link.tls_us - qr_link.connect_us) / 1000),
                 (unsigned)((esp_timer_get_time() - qr_link.tls_us) / 1000),
                 qr_link.ticket_attempt, qr_link.cold_retry);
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

#if QR_TLS_CACHE
static void expire_ticket(net_t *n, bool discard)
{
    if (n->cached_tls && (discard || !qr_ticket_valid(n->buf->ticket_url, n->cfg->ws_url,
                                                     n->expires_us, esp_timer_get_time()))) {
        esp_transport_destroy(n->cached_tls);
        n->cached_tls = NULL;
        n->expires_us = 0;
    }
}
#endif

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
#if QR_TLS_CACHE
    expire_ticket(n, false);
    qr_link.tls = n->cached_tls;
    int64_t ticket_expires = n->cached_tls ? n->expires_us : 0;
    n->cached_tls = NULL;
    n->expires_us = 0;
#endif
    if (!qr_link.tls) {
        qr_link.tls = qr_new_tls();
    }
    if (!qr_link.tls) {
        return false;
    }
    qr_link.gate = esp_transport_init();
    if (!qr_link.gate || !qr_tls_bind(&n->fault)) {
        return false;
    }
    qr_link.prefetch = n->prefetch_deadline_us != 0;
#if QR_TLS_CACHE
    qr_link.ticket_expires = ticket_expires;
#endif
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
    wc->network_timeout_ms = qr_link.prefetch ? PREFETCH_IO_MS : 8000;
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

// RX only. Preserve a consumed edge until rx_worker enters the normal wake
// path. Never re-arm the detector or clear preroll during prefetch teardown.
static bool prefetch_stop(net_t *n)
{
    if (n->wake_pending || qr_audio_take_wake(n->audio, 0)) {
        n->wake_pending = true;
        fail(n, NET_SLEEP);
    } else if (esp_timer_get_time() >= n->prefetch_deadline_us) {
        fail(n, NET_REPLY);
    }
    return atomic_load(&n->fault) != NET_OK;
}

static bool send_text(void *ctx, const char *text, size_t len)
{
    net_t *n = ctx;
    // TX is never started for a boot prefetch. Check for speech before
    // each synthetic chunk, commit and create, not just between packets.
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

static void uplink(void *arg)
{
    net_t *n = arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        buffers_t *b = n->buf;
        while (atomic_load(&n->fault) == NET_OK) {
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
                !qr_audio_can_send(n->audio, first)) {
                continue;
            }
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

static void send_cancel(net_t *n)
{
    char request[96];
    int len = snprintf(request, sizeof(request),
                       "{\"type\":\"response.cancel\",\"event_id\":\"qr_cancel_%" PRIu32 "\"}",
                       ++n->cancel_id);
    if (len > 0 && (size_t)len < sizeof(request)) {
        send_text(n, request, (size_t)len);
    }
}

static void cancel_turn(net_t *n)
{
    qr_greeting_abort();
    n->pending_tool = QR_IGNORE;
    n->speech_end_us = 0;
    qr_persona_settle(&n->buf->persona, NULL, false);
    if (qr_session_interrupt(&n->buf->session)) {
        // Only control messages use RX. The client serializes complete sends
        // with TX. Mute before touching the network, even on a stalled socket.
        send_cancel(n);
    }
}

static void audio_delta(net_t *n, const char *delta, int64_t arrival_us, bool silent)
{
    size_t bytes = 0;
    if (mbedtls_base64_decode((unsigned char *)n->rx_pool->decoded, sizeof(n->rx_pool->decoded), &bytes,
                              (const unsigned char *)delta, strlen(delta)) != 0 ||
        bytes == 0 || bytes % sizeof(int16_t)) {
        qr_greeting_abort();
        if (!silent) fail(n, NET_FRAME);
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
    qr_dialog_settle(&n->dialog, s, listening, esp_timer_get_time());
    atomic_store(&n->hold_uplink, s->followup.hold_uplink);
}

static void start_uplink(net_t *n, bool greeting);

static void commit_wake(net_t *n)
{
    size_t samples = 0;
    const int16_t *pcm = qr_wake_input(&samples);
    if (!pcm || !samples) {
        fail(n, NET_FRAME);
        return;
    }
    n->wake_us.upload = esp_timer_get_time();
    n->wake_deadline_us = n->wake_us.upload + (n->refresh_wait ? REFRESH_BIND_MS : WAKE_TIMEOUT_MS) * 1000;
    // session.updated consumed the initial payload. RX rebuilds the VAD
    // update only after the commit acknowledgement.
    char *scratch = n->buf->update;
    while (samples) {
        if (n->refresh_wait && (qr_audio_wake_following(n->audio) || esp_timer_get_time() >= n->wake_deadline_us)) {
            // No commit yet. Clear any synthetic prefix before enabling real audio.
            static const char clear[] = "{\"type\":\"input_audio_buffer.clear\"}";
            if (send_text(n, clear, sizeof(clear) - 1)) start_uplink(n, false);
            return;
        }
        if (!n->refresh_wait && esp_timer_get_time() >= n->wake_deadline_us) {
            fail(n, NET_REPLY);
            return;
        }
        size_t chunk = samples > WAKE_BATCH_SAMPLES ? WAKE_BATCH_SAMPLES : samples;
        size_t length = encode_append(n, scratch, IO_BYTES + 1, pcm, chunk * sizeof(*pcm));
        if (!length || !send_text(n, scratch, length)) {
            return;
        }
        pcm += chunk;
        samples -= chunk;
    }
    static const char commit[] = "{\"type\":\"input_audio_buffer.commit\"}";
    if (send_text(n, commit, sizeof(commit) - 1)) {
        n->wake_us.committed = esp_timer_get_time();
        n->buf->session.phase = QR_WAIT_WAKE_COMMIT;
    }
}

static void start_uplink(net_t *n, bool greeting)
{
    n->refresh_wait = false;
    // Restore only turn detection. WS ordering puts this before all mic
    // appends, even if response.created precedes the second session.updated.
    if (n->wake_pending) {
        char *update = n->buf->update;
        if (!qr_restore_vad(update, sizeof(n->buf->update), n->cfg->vad_mode)) {
            fail(n, NET_FRAME);
            return;
        }
        if (!send_text(n, update, strlen(update))) {
            return;
        }
        n->wake_pending = greeting;
    }
    n->ready_us = esp_timer_get_time();
    xTaskNotifyGive(n->tx);
    qr_status_set("ready", "Session updated. Listening");
}

static unsigned elapsed_ms(int64_t start, int64_t end)
{
    // An entire response can already be queued when the RX task resumes.
    return end > start ? (unsigned)((end - start) / 1000) : 0;
}

static void abandon_refresh(net_t *n)
{
    qr_session_t *s = &n->buf->session;
    bool requested = s->wake_response || s->active;
    qr_greeting_abort();
    qr_session_interrupt(s);
    if (n->refresh_wait) {
        // TX has never run on this socket. Only here can an unscoped cancel
        // be sent without racing the user's next VAD response.
        if (requested) send_cancel(n);
        s->phase = QR_READY;
        start_uplink(n, false);
    }
}

static void silent_packet(net_t *n, qr_action_t action, qr_event_t *event, int64_t arrival_us)
{
    qr_session_t *s = &n->buf->session;
    if (qr_audio_wake_following(n->audio) || esp_timer_get_time() >= n->wake_deadline_us ||
        action == QR_INVALID || action == QR_SERVER_ERROR) {
        abandon_refresh(n);
        return;
    }
    if (action == QR_BEGIN && event->greeting && n->refresh_wait) {
        qr_greeting_begin(s);
        n->wake_deadline_us = n->wake_us.upload + WAKE_TIMEOUT_MS * 1000;
        start_uplink(n, false);
    } else if (action == QR_AUDIO) {
        audio_delta(n, event->value, arrival_us, true);
    }
}

static void send_update(net_t *n)
{
    n->update_us = esp_timer_get_time();
    if (send_text(n, n->buf->update, strlen(n->buf->update))) {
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
        if (arrival_us < n->update_us) fail(n, NET_FRAME);
        else commit_wake(n);
        return;
    case QR_WAKE_COMMITTED: {
        static const char create[] = "{\"type\":\"response.create\"}";
        if (arrival_us < n->wake_us.upload) fail(n, NET_FRAME);
        else if (send_text(n, create, sizeof(create) - 1)) {
            s->wake_response = true;
            s->silent_wake = true;
        }
        return;
    }
    case QR_BEGIN:
        if (!event->greeting || !event->silent) {
            fail(n, NET_FRAME);
            return;
        }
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
        fail(n, NET_REPLY);
        return;
    }
    qr_greeting_event(s, action, event);
    if (event->silent && !s->silent_wake) fail(n, NET_SLEEP);
}

static void handle_packet(net_t *n, const packet_t *packet)
{
    qr_event_t event;
    qr_session_t *session = &n->buf->session;
    if (session->phase == QR_WAIT_UPDATED && packet->arrival_us < n->update_us) {
        fail(n, NET_FRAME);
        return;
    }
    bool had_audio = session->has_audio; // QR_MUTE clears this in the parser.
    qr_action_t action = qr_session_receive(session, packet->data, packet->length, &event);
    if (n->prefetch_deadline_us) {
        prefetch_packet(n, action, &event, packet->arrival_us);
        qr_event_free(&event);
        return;
    }
    if (event.silent || ((n->refresh_wait || session->silent_wake) && action == QR_SERVER_ERROR)) {
        silent_packet(n, action, &event, packet->arrival_us);
        qr_greeting_event(session, action, &event);
        qr_event_free(&event);
        return;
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
        if (packet->arrival_us < n->update_us || atomic_load(&n->fault) != NET_OK) {
            fail(n, NET_FRAME);
            break;
        }
        qr_diag_connected(session->output_hz);
        qr_audio_set_ready(n->audio, true, session->output_hz);
        n->wake_us.enabled = esp_timer_get_time();
        if (n->wake_pending && qr_audio_wake_greeting(n->audio)) {
            commit_wake(n);
        } else if (n->wake_pending && qr_audio_wake_cached(n->audio) && !qr_audio_wake_following(n->audio)) {
            n->refresh_wait = true;
            commit_wake(n);
        } else {
            start_uplink(n, false);
        }
        ESP_LOGI(TAG, "Session ready, 16000 Hz input / %u Hz output", session->output_hz);
        break;
    case QR_WAKE_COMMITTED: {
        n->wake_us.confirmed = esp_timer_get_time();
        bool greeting = n->refresh_wait ? !qr_audio_wake_following(n->audio) &&
                                          esp_timer_get_time() < n->wake_deadline_us :
                                        qr_audio_wake_quiet(n->audio, false);
        static const char create[] = "{\"type\":\"response.create\"}";
        if (!greeting || send_text(n, create, sizeof(create) - 1)) {
            session->wake_response = greeting;
            session->silent_wake = greeting && n->refresh_wait;
            if (!session->silent_wake) start_uplink(n, greeting);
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
                fail(n, NET_REPLY);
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
        }
        break;
    case QR_SPEECH_END:
        n->speech_end_us = packet->arrival_us;
        qr_dialog_speech_end(&n->dialog, esp_timer_get_time());
        break;
    case QR_SLEEP:
    case QR_TOOLS:
        qr_persona_discard_turn(&n->buf->persona);
        // A response.done may precede seconds of queued sound. A local stop
        // during that tail must still be able to revoke the command.
        qr_audio_finish(n->audio, true);
        if (!session->audio_finished) {
            n->turn_end = "tool";
        }
        n->pending_tool = action;
        break;
    case QR_FINISH:
        if (n->wake_pending) {
            fail(n, NET_REPLY);
            break;
        }
        qr_audio_finish(n->audio, false);
        n->turn_end = event.server_stop == QR_STOP_INCOMPLETE ? "length_limit" : "complete";
        break;
    case QR_MUTE:
        if (n->wake_pending) {
            fail(n, NET_REPLY);
            break;
        }
        n->speech_end_us = 0;
        qr_persona_discard_turn(&n->buf->persona);
        if (!session->speaking) {
            qr_audio_interrupt(n->audio);
            n->turn_end = "server_cancel";
        }
        break;
    case QR_BARGE:
        n->speech_end_us = 0;
        qr_persona_discard_turn(&n->buf->persona);
        // Playback already drained. The server was only missing response.done.
        ++n->barges;
        n->vad_interrupted = true;
        n->turn_end = "vad_interrupt";
        break;
    case QR_USER_TEXT:
        qr_persona_stage(&n->buf->persona, event.value);
        break;
    case QR_ASSISTANT_TEXT:
        // Transcripts may contain private data. Never echo them to UART.
        qr_persona_reply(&n->buf->persona, event.value);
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
    qr_event_free(&event);
}

static void poll_playback(net_t *n, int64_t arrival_us)
{
    qr_session_t *s = &n->buf->session;
    bool tool_ready;
    if ((n->refresh_wait || s->silent_wake) &&
        (esp_timer_get_time() >= n->wake_deadline_us ||
         (!s->wake_response && qr_audio_wake_following(n->audio)))) {
        abandon_refresh(n);
    }
    if (qr_audio_poll(n->audio, arrival_us, &s->input_blocked, &tool_ready)) {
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
    if (n->wake_pending && !n->refresh_wait && s->active && qr_audio_wake_continuing(n->audio)) {
        cancel_turn(n);
        n->wake_pending = false;
        qr_audio_wake_quiet(n->audio, true);
        ESP_LOGI(TAG, "wake_retract=continuation");
    }
    bool listening = qr_audio_listening(n->audio);
    qr_persona_settle(&n->buf->persona, s, listening || tool_ready);
    if (tool_ready && n->pending_tool != QR_IGNORE) {
        qr_action_t action = n->pending_tool;
        n->pending_tool = QR_IGNORE;
        if (action == QR_SLEEP) {
            n->ended_by_tool = true;
            n->dialog.awake = false;
            fail(n, NET_SLEEP);
        } else if (!qr_dispatch_tools(s, qr_light_set, send_text, n)) {
            fail(n, NET_TX);
        } else {
            n->dialog.last_activity_us = esp_timer_get_time();
            qr_audio_tool_done(n->audio);
        }
    }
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
    atomic_store(&n->fault, NET_OK);
    qr_session_reset(&n->buf->session);
    n->refresh_wait = false;
    n->greeting_turn = false;
#ifdef QR_SCRIPT_SKILLS
    n->buf->session.tool_scratch = n->buf->update;
#endif
    n->fragment = (qr_fragment_t){0};
    n->incoming = NULL;
    n->ready_us = 0;
    n->speech_end_us = 0;
    atomic_store(&n->hold_uplink, false);
    n->ended_by_tool = false;
    n->vad_interrupted = false;
    n->turn_end = NULL;
    n->barges = n->overflows = 0;
    n->max_queue_ms = n->max_handler_ms = 0;
    n->delta_count = n->max_gap_ms = 0;
    atomic_store(&n->max_send_ms, 0);
    atomic_store(&n->pending_packets, 0);
    n->pending_tool = QR_IGNORE;
    qr_tls_reset_observations(); // also covers failures before the TLS bind
    xQueueReset(n->packets);
    xQueueReset(n->free_slots);
    for (int i = 0; i < QR_RX_SLOTS; ++i) {
        char *slot = n->rx_pool->slots[i];
        xQueueSend(n->free_slots, &slot, 0);
    }
}

static void close_client(net_t *n, qr_wifi_lease_t *lease)
{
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
    if (qr_link.gate) {
        esp_transport_destroy(qr_link.gate);
        qr_link.gate = NULL;
    }
#if QR_TLS_CACHE
    // WS and TX have exited. The custom gate left the TLS socket open.
    // SAVE may succeed with NULL. USE checks it and arms cfg.client_session;
    // never SAVE again on that object, as doing so would invalidate cfg.
    expire_ticket(n, true);
    if (first_attempt && qr_link.tls && fault == NET_SLEEP && n->ready_us && !qr_link.redirected &&
        !qr_link.ticket_expires && !atomic_load(&qr_link.tx_timeout) && !atomic_load(&qr_link.rx_timeout) &&
        esp_transport_ssl_session_ticket_operation(qr_link.tls, ESP_TRANSPORT_SESSION_TICKET_SAVE) == ESP_OK &&
        esp_transport_ssl_session_ticket_operation(qr_link.tls, ESP_TRANSPORT_SESSION_TICKET_USE) == ESP_OK &&
        esp_transport_close(qr_link.tls) == 0) {
        strcpy(n->buf->ticket_url, n->cfg->ws_url);
        n->expires_us = esp_timer_get_time() + 5 * 60 * 1000000LL;
        n->cached_tls = qr_link.tls;
        qr_link.tls = NULL;
    }
#endif
    if (qr_link.tls) {
        esp_transport_destroy(qr_link.tls);
        qr_link.tls = NULL;
    }
}

static void run_session(net_t *n)
{
    bool first_attempt = n->wake_pending;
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
        bool received = xQueueReceive(n->packets, &packet, pdMS_TO_TICKS(POLL_MS)) == pdTRUE;
        int64_t start = esp_timer_get_time();
        if (atomic_load(&n->fault) == NET_OK) {
            poll_playback(n, received ? packet.arrival_us : start);
        }
        net_fault_t expired = qr_receive_deadline(&n->dialog, start, n->buf->session.speaking,
                                                  qr_audio_playing(n->audio), n->ready_us ? 0 : deadline,
                                                  received ? packet.arrival_us : 0);
        if (n->wake_pending && !n->refresh_wait && n->wake_deadline_us && start >= n->wake_deadline_us) {
            fail(n, NET_REPLY);
        }
        if (expired != NET_OK) {
            fail(n, expired);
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
    atomic_store(&qr_link.stopped, true);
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
    if (n->dialog.awake) {
        qr_status_set("error", reasons[fault]);
    }
    // Only start_uplink publishes ready_us. A failed manual commit never
    // notifies TX and therefore produces no idle token.
    if (n->ready_us) {
        xSemaphoreTake(n->tx_idle, portMAX_DELAY);
    }
    close_client(n, &lease);
    const char *reason = reasons[fault];
    if (n->ended_by_tool) {
        reason = "end_tool";
    } else if (fault == NET_SLEEP) {
        reason = n->ready_us ? "idle_timeout" : "handshake_expired";
    }
    ESP_LOGI(TAG, "session closed: %s; vad_interrupts=%u buffer_full=%u tx_timeout=%d rx_timeout=%d"
             " ps_none=%d nodelay=%d", reason, n->barges, n->overflows,
             atomic_load(&qr_link.tx_timeout), atomic_load(&qr_link.rx_timeout), no_sleep, qr_link.nodelay);
    report_turn(n, "close");
    close_transports(n, first_attempt, fault);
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
    // The profile is only a local cache key. The wire format has no
    // profile, memory, previous conversation, skills or microphone input.
    qr_persona_t *p = &n->buf->persona;
    qr_persona_open(p, n->cfg);
    bool prepared = p->loaded && qr_cache_prepare(&p->profile);
    qr_persona_close(p);
    if (!prepared || prefetch_stop(n) ||
        !qr_prefetch_update(n->buf->update, sizeof(n->buf->update), n->cfg->model, n->cfg->voice) ||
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
    atomic_store(&qr_link.stopped, true);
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

static void rx_worker(void *arg)
{
    net_t *n = arg;
    qr_cache_init(n->cfg->voice);
    bool boot = true;
    for (;;) {
        qr_audio_set_ready(n->audio, false, 0);
        qr_audio_arm_wake(n->audio);
        if (!n->keep_error) {
            qr_status_set("sleeping", "Say 大小姐 to start");
        }
        while (!qr_audio_take_wake(n->audio, boot ? 250 : 1000)) {
            if (boot && sta_up() && time(NULL) >= 1704067200) {
                boot = false;
                prefetch(n);
                if (n->wake_pending) break;
            }
#if QR_TLS_CACHE
            expire_ticket(n, false);
#endif
        }
        boot = false;
        n->wake_us.taken = esp_timer_get_time();
        qr_audio_connecting(n->audio);
        n->wake_pending = true;
        n->wake_deadline_us = 0;
        qr_diag_wake();
        n->ended_by_tool = false;
        n->keep_error = false;
        qr_dialog_wake(&n->dialog, esp_timer_get_time());
        qr_profile_session_active(true);
        qr_persona_open(&n->buf->persona, n->cfg);
        qr_cache_prepare(n->buf->persona.loaded ? &n->buf->persona.profile : NULL);
        qr_audio_cache_ready(n->audio);
        qr_retry_t retry = {0};
        int64_t retry_at = 0;
        while (qr_dialog_poll(&n->dialog, esp_timer_get_time(), false, false)) {
            if (esp_timer_get_time() < retry_at) {
                vTaskDelay(pdMS_TO_TICKS(POLL_MS));
                continue;
            }
            bool connected = sta_up();
            if (!connected || time(NULL) < 1704067200) { // 2024-01-01 UTC
#if QR_TLS_CACHE
                expire_ticket(n, true);
#endif
                wake_failed(n);
                qr_diag_issue(connected ? QR_ISSUE_CLOCK : QR_ISSUE_WIFI);
                qr_status_set("standby", connected ? "Waiting for clock synchronization" : "Waiting for Wi-Fi");
                retry_at = esp_timer_get_time() + 1000000;
                continue;
            }
            if (!qr_rx_pool_acquire(&n->rx_pool, allocate_rx)) {
                n->keep_error = true;
                n->dialog.awake = false;
                qr_diag_issue(QR_ISSUE_LOCAL);
                qr_status_set("error", "Insufficient contiguous PSRAM for audio reception. Wake again to retry");
                ESP_LOGE(TAG, "RX pool needs %zuB PSRAM, largest block=%zuB", sizeof(qr_rx_pool_t),
                         heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                break;
            }
            if (!qr_persona_prepare(&n->buf->persona, n->cfg, n->buf->update,
                                    sizeof(n->buf->update), n->wake_pending)) {
                n->keep_error = true;
                n->dialog.awake = false;
                qr_diag_issue(QR_ISSUE_LOCAL);
                qr_status_set("error", "Cannot prepare session. Check the model and voice");
                break;
            }
            run_session(n);
            if (!qr_dialog_poll(&n->dialog, esp_timer_get_time(), false, false)) {
                break;
            }
            bool stable = n->ready_us && esp_timer_get_time() - n->ready_us >= STABLE_SEC * 1000000LL;
            net_fault_t fault = atomic_load(&n->fault);
            unsigned delay_sec = qr_retry_delay(&retry, fault, stable);
            ESP_LOGW(TAG, "%s. Retry in %u s if awake", reasons[fault], delay_sec);
            retry_at = esp_timer_get_time() + delay_sec * 1000000LL;
        }
        wake_failed(n);
#if QR_TLS_CACHE
        if (n->keep_error) expire_ticket(n, true);
#endif
        if (qr_greeting_publish()) ESP_LOGI(TAG, "wake cache refreshed");
        release_rx(n);
        // One optimistic save at most, after audio shutdown and TX teardown.
        // A concurrent web edit wins. Never retry against another revision.
        if (qr_persona_close(&n->buf->persona) != QR_PROFILE_OK) {
            ESP_LOGW(TAG, "Local profile edit not saved");
        }
        qr_profile_session_active(false);
        qr_diag_end(n->ended_by_tool);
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
    atomic_init(&n->max_send_ms, 0);
    atomic_init(&n->pending_packets, 0);
    atomic_init(&n->hold_uplink, false);
    n->buf = heap_caps_calloc(1, sizeof(*n->buf), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    n->packets = xQueueCreate(QR_RX_SLOTS, sizeof(packet_t));
    n->free_slots = xQueueCreate(QR_RX_SLOTS, sizeof(char *));
    n->tx_idle = xSemaphoreCreateBinary();
    qr_link.io = xSemaphoreCreateMutex();
    if (qr_link.io && n->buf && n->packets && n->free_slots && n->tx_idle &&
        qr_worker_start(uplink, "qwen_tx", TX_STACK, n, TX_PRIORITY, &n->tx)) {
        // RX also configures Wi-Fi and TLS. Keep that control path on internal RAM.
        if (xTaskCreate(rx_worker, "qwen_rx", RX_STACK, n, RX_PRIORITY, NULL) == pdPASS) {
            return ESP_OK;
        }
        // TX cannot access n until notified by the RX worker, which did not start.
        qr_worker_delete(n->tx);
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

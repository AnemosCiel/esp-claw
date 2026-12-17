// SPDX-License-Identifier: Apache-2.0
#include "sdkconfig.h"
#if CONFIG_QWEN_REALTIME_ONLY
#include "qr_synth.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_transport_ws.h"
#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"
#include "qr_cache.h"
#include "qr_synth_protocol.h"
#include "qr_wake_input.h"
// This header owns a translation-unit-local qr_link. Do not move this worker
// into qr_net.c: no socket, ticket, callback, mutex or fault slot is shared.
#include "qr_transport.h"

enum { IO_BYTES = 4096, PCM_MAX = 48000, IO_MS = 1500, TASK_STACK = 8192 };
static const char *TAG = "qwen_synth";

typedef struct {
    qr_synth_reply_t reply;
    char message[QR_MESSAGE_MAX + 1];
    char io[IO_BYTES];
    int16_t pcm[PCM_MAX];
    size_t count;
} render_t;

// RX writes inputs before task creation. After publishing done the worker
// touches no shared memory. RX alone commits a result to the current cache.
static struct {
    const qr_config_t *cfg;
    unsigned slot;
    int64_t deadline;
    bool busy;
    atomic_bool cancelled, done;
    render_t *result;
} job;
static int64_t next_attempt;
static unsigned failures;

static bool running(void)
{
    return !atomic_load(&job.cancelled) && esp_timer_get_time() < job.deadline;
}

static bool connect_ws(esp_transport_handle_t ws)
{
    // A successful foreground handshake has already silenced this tag.
    // transport_ws can log the full Upgrade request on failure.
    if (esp_log_level_get("transport_ws") != ESP_LOG_NONE) return false;
    const char *host = job.cfg->ws_url + strlen("wss://");
    const char *path = strchr(host, '/');
    if (!path) return false;
    char hostname[sizeof(job.cfg->ws_url)];
    size_t length = (size_t)(path - host);
    memcpy(hostname, host, length);
    hostname[length] = '\0';
    char auth[sizeof(job.cfg->api_key) + 32];
    int n = snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", job.cfg->api_key);
    esp_transport_ws_config_t config = {.ws_path = path, .headers = auth};
    bool ok = n > 0 && (size_t)n < sizeof(auth) && esp_transport_ws_set_config(ws, &config) == ESP_OK;
    mbedtls_platform_zeroize(auth, sizeof(auth));
    // Connect directly once, never follow a redirect. No separate WS task.
    if (!ok || !running() || esp_transport_connect(ws, hostname, 443, 4000) != 0 ||
        esp_transport_ws_get_upgrade_request_status(ws) != 101) return false;
    qr_link.deadline_us = 0;
    return true;
}

static bool send_json(esp_transport_handle_t ws, char *data)
{
    // IDF temporarily masks the caller's buffer in place.
    int len = (int)strlen(data);
    return running() && esp_transport_ws_send_raw(ws, WS_TRANSPORT_OPCODES_TEXT | WS_TRANSPORT_OPCODES_FIN,
                                                   data, len, IO_MS) == len;
}

static bool synthetic_input(esp_transport_handle_t ws, char *buf)
{
    // Only the bundled offline synthetic wake clip, never live microphone data.
    size_t samples = 0;
    const int16_t *pcm = qr_wake_input(&samples);
    if (!pcm || !samples) return false;
    static const char prefix[] = "{\"type\":\"input_audio_buffer.append\",\"audio\":\"";
    size_t head = sizeof(prefix) - 1;
    while (samples) {
        size_t batch = samples > 1500 ? 1500 : samples;
        size_t encoded;
        memcpy(buf, prefix, head);
        if (mbedtls_base64_encode((unsigned char *)buf + head, IO_BYTES - head - 2, &encoded,
                                  (const unsigned char *)pcm, batch * sizeof(*pcm))) return false;
        memcpy(buf + head + encoded, "\"}", 3);
        if (!send_json(ws, buf)) return false;
        pcm += batch;
        samples -= batch;
    }
    strcpy(buf, "{\"type\":\"input_audio_buffer.commit\"}");
    return send_json(ws, buf);
}

static bool append_pcm(render_t *r, const char *delta)
{
    size_t bytes = 0;
    if (mbedtls_base64_decode((unsigned char *)(r->pcm + r->count), sizeof(r->pcm) - r->count * 2,
                              &bytes, (const unsigned char *)delta, strlen(delta)) != 0 ||
        !bytes || bytes % 2) return false;
    r->count += bytes / 2;
    return true;
}

static bool exchange(esp_transport_handle_t ws, render_t *r)
{
    qr_fragment_t frag = {0};
    int offset = 0;
    for (unsigned events = 0; running() && events < 512;) {
        int ready = esp_transport_poll_read(ws, 50);
        if (ready < 0) return false;
        if (!ready) continue;
        int count = esp_transport_read(ws, r->io, sizeof(r->io), IO_MS);
        if (count < 0 || !running()) return false;
        int total = esp_transport_ws_get_read_payload_len(ws);
        int opcode = esp_transport_ws_get_read_opcode(ws);
        if (!count) {
            // Control frames are consumed by transport_ws.
            qr_link.deadline_us = 0;
            continue;
        }
        qr_tls_frame_progress(offset, total, count);
        qr_piece_result_t piece = qr_fragment_push(&frag, r->message, opcode, esp_transport_ws_get_fin_flag(ws),
                                                  offset, total, r->io, count);
        if (piece == QR_DROP) return false;
        offset += count;
        if (offset == total) offset = 0;
        if (piece != QR_COMPLETE) continue;
        ++events;
        qr_event_t event;
        qr_synth_action_t action = qr_synth_accept(&r->reply, job.slot, job.cfg->voice,
                                                   r->message, frag.used, &event);
        frag = (qr_fragment_t){0};
        bool ok = action != QR_SYNTH_AUDIO || append_pcm(r, event.value);
        qr_event_free(&event);
        if (!ok || action == QR_SYNTH_ERROR) return false;
        if (action == QR_SYNTH_DONE) return running() && r->count >= 1920;
        if (action == QR_SYNTH_UPDATE &&
            (!qr_synth_update(r->io, sizeof(r->io), job.slot, job.cfg->voice) || !send_json(ws, r->io))) return false;
        if (action == QR_SYNTH_INPUT && !synthetic_input(ws, r->io)) return false;
        if (action == QR_SYNTH_CREATE) {
            strcpy(r->io, "{\"type\":\"response.create\"}");
            if (!send_json(ws, r->io)) return false;
        }
    }
    return false;
}

static void render_once(void *arg)
{
    (void)arg;
    atomic_int fault = NET_OK;
    render_t *r = heap_caps_calloc(1, sizeof(*r), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    qr_link.io = xSemaphoreCreateMutex();
    qr_link.tls = qr_new_tls();
    qr_link.gate = esp_transport_init();
    esp_transport_handle_t ws = NULL;
    if (r && qr_link.io && qr_link.tls && qr_link.gate && qr_tls_bind(&fault) && running()) {
        ws = esp_transport_ws_init(qr_link.gate);
    }
    bool ok = ws && connect_ws(ws) && exchange(ws, r);
    atomic_store(&qr_link.stopped, true);
    if (ws) esp_transport_destroy(ws);
    if (qr_link.gate) esp_transport_destroy(qr_link.gate);
    if (qr_link.tls) esp_transport_destroy(qr_link.tls);
    if (qr_link.io) vSemaphoreDelete(qr_link.io);
    if (!ok || !running()) {
        heap_caps_free(r);
        r = NULL;
    }
    job.result = r;
    atomic_store(&job.done, true);
    vTaskDelete(NULL);
}

static void backoff(void)
{
    unsigned seconds = 300u << failures;
    if (failures < 4) ++failures;
    next_attempt = esp_timer_get_time() + seconds * 1000000LL;
    ESP_LOGW(TAG, "slot=%u unavailable, cooldown=%us", job.slot, seconds);
}

void qr_synth_collect(qr_audio_handle_t audio)
{
    if (!job.busy || !atomic_load(&job.done)) return;
    render_t *r = job.result;
    if (!atomic_load(&job.cancelled) && !qr_audio_wake_pending(audio)) {
        if (r && qr_cache_put(job.slot, r->pcm, r->count)) {
            failures = 0;
        } else {
            backoff();
        }
    }
    heap_caps_free(r);
    job.result = NULL;
    job.busy = false;
}

void qr_synth_cancel(void)
{
    if (job.busy) {
        atomic_store(&job.cancelled, true);
        atomic_store(&qr_link.stopped, true);
    }
}

void qr_synth_start(const qr_config_t *cfg, qr_audio_handle_t audio)
{
    qr_synth_collect(audio);
    int64_t now = esp_timer_get_time();
    if (job.busy || now < next_attempt || qr_audio_wake_pending(audio)) return;
    int slot = qr_cache_missing();
    if (slot < 0 || slot >= QR_CACHE_SLOTS) return;
    job.cfg = cfg;
    job.slot = (unsigned)slot;
    job.deadline = now + 15000000LL;
    next_attempt = now + 60000000LL;
    atomic_store(&job.cancelled, false);
    atomic_store(&job.done, false);
    // RX is the sole scheduler and collector. Publish a complete job even
    // when the worker can finish before xTaskCreate returns on the other core.
    job.busy = true;
    // Leave room for a cold foreground handshake and its RX pool even if a
    // wake races this worker in DNS or TLS. Never wait for these resources.
    if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < sizeof(render_t) + 1024 * 1024 ||
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < TASK_STACK + 32768 ||
        xTaskCreate(render_once, "qwen_synth", TASK_STACK, NULL, 2, NULL) != pdPASS) {
        job.busy = false;
        backoff();
    }
}
#endif

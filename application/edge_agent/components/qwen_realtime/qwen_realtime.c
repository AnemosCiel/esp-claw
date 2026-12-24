/* SPDX-License-Identifier: Apache-2.0 */
#include "qwen_realtime.h"

#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "qr_audio.h"
#include "qr_config.h"
#include "qr_diag.h"
#include "qr_net.h"
#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include "data_store.h"
#include "engine.h"
#include "qr_indicator.h"
#endif

static const char *TAG = "qwen_realtime";

/* Boot service. Only app_main starts it. Workers borrow the immutable
 * credentials until reset. HTTP updates replace the NVS record only. */
static struct {
    portMUX_TYPE lock;
    char state[20];
    char reason[112];
    qr_config_t *config;
    qr_audio_handle_t audio;
    qr_diag_t diag;
    qr_interrupt_totals_t totals;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    bool health_fault, indicator_fault, publishing;
    uint64_t saved_revision, applied_revision;
    qr_config_t *worker_config;
#endif
} s_service = {
    .lock = portMUX_INITIALIZER_UNLOCKED,
    .state = "standby",
    .reason = "Starting",
};

static uint32_t sat_add(uint32_t total, uint32_t delta)
{
    return delta > UINT32_MAX - total ? UINT32_MAX : total + delta;
}

void qr_diag_get(qr_diag_t *out)
{
    qr_diag_snapshot(out, NULL);
}

void qr_diag_snapshot(qr_diag_t *out, qr_interrupt_totals_t *totals)
{
    portENTER_CRITICAL(&s_service.lock);
    if (out) *out = s_service.diag;
    if (totals) *totals = s_service.totals;
    portEXIT_CRITICAL(&s_service.lock);
}

void qr_diag_server_stop(bool incomplete)
{
    portENTER_CRITICAL(&s_service.lock);
    if (s_service.diag.wake_state == QR_WAKE_READY) {
        uint32_t *count = incomplete ? &s_service.totals.server_incomplete : &s_service.totals.server_cancelled;
        *count = sat_add(*count, 1);
    }
    portEXIT_CRITICAL(&s_service.lock);
}

void qr_diag_wake(void)
{
    portENTER_CRITICAL(&s_service.lock);
    s_service.diag = (qr_diag_t){.wake_state = QR_WAKE_PENDING};
    portEXIT_CRITICAL(&s_service.lock);
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    // RX calls this once per accepted local wake, outside its retry loop.
    qr_indicator_wake();
#endif
}

static bool wake_active(const qr_diag_t *d)
{
    return d->wake_state == QR_WAKE_PENDING || d->wake_state == QR_WAKE_READY;
}

void qr_diag_issue(qr_issue_t issue)
{
    qr_diag_t *d = &s_service.diag;
    portENTER_CRITICAL(&s_service.lock);
    if (wake_active(d) && issue > QR_ISSUE_NONE && issue != QR_ISSUE_RESERVED && issue <= QR_ISSUE_ENDPOINT) {
        if (d->wake_state == QR_WAKE_READY &&
            (issue == QR_ISSUE_WIFI || issue == QR_ISSUE_DNS || issue == QR_ISSUE_LINK ||
             issue == QR_ISSUE_REPLY || issue == QR_ISSUE_TX || issue == QR_ISSUE_RX)) {
            s_service.totals.link_errors = sat_add(s_service.totals.link_errors, 1);
        }
        d->wake_state = QR_WAKE_PENDING;
        d->last_issue = issue;
    }
    portEXIT_CRITICAL(&s_service.lock);
}

void qr_diag_end(bool by_tool)
{
    qr_diag_t *d = &s_service.diag;
    portENTER_CRITICAL(&s_service.lock);
    if (wake_active(d)) {
        // A prior successful connection does not imply the retry succeeded.
        if (by_tool && d->connections) {
            d->wake_state = QR_WAKE_TOOL;
        } else {
            d->wake_state = d->wake_state == QR_WAKE_READY ? QR_WAKE_IDLE : QR_WAKE_FAILED;
        }
    }
    portEXIT_CRITICAL(&s_service.lock);
}

void qr_diag_connected(uint32_t output_hz)
{
    if (output_hz != 16000 && output_hz != 24000) {
        return;
    }
    portENTER_CRITICAL(&s_service.lock);
    if (wake_active(&s_service.diag)) {
        s_service.diag.wake_state = QR_WAKE_READY;
        s_service.diag.output_hz = output_hz;
        s_service.diag.connections = sat_add(s_service.diag.connections, 1);
    }
    portEXIT_CRITICAL(&s_service.lock);
}

void qr_diag_timing(qr_timing_t kind, uint32_t elapsed_ms)
{
    qr_diag_t *d = &s_service.diag;
    uint32_t ms = elapsed_ms ? elapsed_ms : 1; // Zero means unobserved on the wire.
    portENTER_CRITICAL(&s_service.lock);
    if (kind == QR_TIMING_CUE && wake_active(d) && !d->wake_cue_ms) {
        // Preserve the first cloud playback latency across reconnects.
        d->wake_cue_ms = ms;
    } else if (d->wake_state == QR_WAKE_READY) {
        uint32_t *peak = NULL;
        switch (kind) {
        case QR_TIMING_REPLY:
            peak = &d->max_reply_ms;
            break;
        case QR_TIMING_BUFFER:
            peak = &d->max_buffer_ms;
            break;
        case QR_TIMING_STOP:
            d->local_interrupts = sat_add(d->local_interrupts, 1);
            s_service.totals.local_interrupts = sat_add(s_service.totals.local_interrupts, 1);
            peak = &d->max_stop_ms;
            break;
        default:
            break;
        }
        if (peak && ms > *peak) {
            *peak = ms;
        }
    }
    portEXIT_CRITICAL(&s_service.lock);
}

void qr_diag_turn(uint32_t max_gap_ms, bool vad_interrupted)
{
    qr_diag_t *d = &s_service.diag;
    portENTER_CRITICAL(&s_service.lock);
    if (d->output_hz) {
        if (max_gap_ms > d->max_gap_ms) {
            d->max_gap_ms = max_gap_ms;
        }
        d->vad_interrupts = sat_add(d->vad_interrupts, vad_interrupted);
        s_service.totals.vad_interrupts = sat_add(s_service.totals.vad_interrupts, vad_interrupted);
    }
    portEXIT_CRITICAL(&s_service.lock);
}

void qr_diag_audio(uint32_t dropped_frames, uint32_t stalls, uint32_t stall_ms,
                   uint32_t worst_stall_ms, uint32_t overflows)
{
    qr_diag_t *d = &s_service.diag;
    portENTER_CRITICAL(&s_service.lock);
    if (d->output_hz) {
        d->dropped_frames = sat_add(d->dropped_frames, dropped_frames);
        d->stalls = sat_add(d->stalls, stalls);
        d->stall_ms = sat_add(d->stall_ms, stall_ms);
        if (worst_stall_ms > d->worst_stall_ms) {
            d->worst_stall_ms = worst_stall_ms;
        }
        d->overflows = sat_add(d->overflows, overflows);
        s_service.totals.stalls = sat_add(s_service.totals.stalls, stalls);
        s_service.totals.overflows = sat_add(s_service.totals.overflows, overflows);
    }
    portEXIT_CRITICAL(&s_service.lock);
}

const char *qr_status_get(char *state, size_t state_len, char *reason, size_t reason_len)
{
    portENTER_CRITICAL(&s_service.lock);
    const char *model = s_service.config ? s_service.config->model : "";
    bool sleeping = strcmp(s_service.state, "sleeping") == 0;
    qr_audio_handle_t audio = (sleeping || strcmp(s_service.state, "ready") == 0) ? s_service.audio : NULL;
    if (state && state_len) {
        strlcpy(state, s_service.state, state_len);
    }
    if (reason && reason_len) {
        strlcpy(reason, s_service.reason, reason_len);
    }
    portEXIT_CRITICAL(&s_service.lock);

    // Only publish the handle after successful startup. It then lives until
    // reset, so querying the audio workers never requires nesting their locks.
    if (audio && qr_audio_faulted(audio)) {
        if (state && state_len) {
            strlcpy(state, "error", state_len);
        }
        if (reason && reason_len) {
            strlcpy(reason, sleeping ? "Offline wake audio failure. Check microphone, ES8311 and I2S"
                                     : "Audio I/O or AEC failure. Check ES8311 and I2S. Restart if it persists",
                    reason_len);
        }
    }
    return model;
}

#if defined(S31_WAVE4) && S31_WAVE4 == 1
// Changes can race between RX and maintenance. One publisher drains the
// latest aggregate without nesting the service and indicator locks.
static void publish_fault(void)
{
    portENTER_CRITICAL(&s_service.lock);
    bool next = s_service.health_fault || !strcmp(s_service.state, "error");
    if (s_service.publishing || next == s_service.indicator_fault) {
        portEXIT_CRITICAL(&s_service.lock);
        return;
    }
    s_service.publishing = true;
    do {
        s_service.indicator_fault = next;
        portEXIT_CRITICAL(&s_service.lock);
        qr_indicator_fault(next);
        portENTER_CRITICAL(&s_service.lock);
        next = s_service.health_fault || !strcmp(s_service.state, "error");
    } while (next != s_service.indicator_fault);
    s_service.publishing = false;
    portEXIT_CRITICAL(&s_service.lock);
}

void qr_service_poll_fault(void)
{
    portENTER_CRITICAL(&s_service.lock);
    qr_audio_handle_t audio = s_service.audio;
    portEXIT_CRITICAL(&s_service.lock);
    // Only the successful boot path publishes a handle, valid until reset.
    // Phase 1 means worker startup failed. Later odd epochs are user stops.
    bool fault = engine_epoch() <= 1 || !data_store_ready() || (audio && qr_audio_faulted(audio));
    portENTER_CRITICAL(&s_service.lock);
    s_service.health_fault = fault;
    portEXIT_CRITICAL(&s_service.lock);
    publish_fault();
}
#endif

void qr_status_set(const char *state, const char *reason)
{
    portENTER_CRITICAL(&s_service.lock);
    strlcpy(s_service.state, state ? state : "error", sizeof(s_service.state));
    strlcpy(s_service.reason, reason ? reason : "", sizeof(s_service.reason));
    portEXIT_CRITICAL(&s_service.lock);
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    publish_fault();
#endif
}

static void free_config(qr_config_t *cfg)
{
    // Do not leave the API key in released heap storage.
    volatile unsigned char *bytes = (volatile unsigned char *)cfg;
    for (size_t i = 0; i < sizeof(*cfg); ++i) {
        bytes[i] = 0;
    }
    free(cfg);
}

#if defined(S31_WAVE4) && S31_WAVE4 == 1
void qr_service_profile_saved(uint64_t revision)
{
    portENTER_CRITICAL(&s_service.lock);
    s_service.saved_revision = revision;
    portEXIT_CRITICAL(&s_service.lock);
}

void qr_service_profile_applied(uint64_t revision)
{
    portENTER_CRITICAL(&s_service.lock);
    s_service.applied_revision = revision;
    portEXIT_CRITICAL(&s_service.lock);
}

void qr_service_settings(const qr_config_t *saved, qr_settings_status_t *out)
{
    *out = (qr_settings_status_t){0};
    portENTER_CRITICAL(&s_service.lock);
    const qr_config_t *running = s_service.config;
    if (running) {
        strlcpy(out->voice, running->voice, sizeof(out->voice));
        strlcpy(out->default_city, running->default_city, sizeof(out->default_city));
        strlcpy(out->custom_voice, running->custom_voice, sizeof(out->custom_voice));
        strlcpy(out->vad_mode, running->vad_mode, sizeof(out->vad_mode));
        out->idle_seconds = running->idle_seconds;
        out->persona_pending = s_service.saved_revision > s_service.applied_revision;
    }
    portEXIT_CRITICAL(&s_service.lock);
    if (!saved) return;
    out->wake_pending = running && (out->persona_pending || strcmp(saved->voice, out->voice) ||
                                   strcmp(saved->default_city, out->default_city) ||
                                   strcmp(saved->custom_voice, out->custom_voice) ||
                                   strcmp(saved->vad_mode, out->vad_mode) ||
                                   saved->idle_seconds != out->idle_seconds);
    // Credential fields and the service lifetime never change after boot.
    out->restart_required = running ? !saved->enabled || strcmp(saved->api_key, running->api_key) ||
                                      strcmp(saved->ws_url, running->ws_url) : saved->enabled;
}

// RX owns the mutable subset. No NVS I/O under the status lock and no
// endpoint or key adoption, even if an HTTPS save changed both at once.
void qr_service_apply_wake(void)
{
    qr_config_t *saved = malloc(sizeof(*saved));
    if (!saved) return;
    if (qr_config_load(saved) == ESP_OK) {
        portENTER_CRITICAL(&s_service.lock);
        qr_config_t *running = s_service.worker_config;
        if (running) {
            strcpy(running->voice, saved->voice);
            memcpy(running->default_city, saved->default_city, sizeof(running->default_city));
            strcpy(running->custom_voice, saved->custom_voice);
            strcpy(running->vad_mode, saved->vad_mode);
            running->idle_seconds = saved->idle_seconds;
        }
        portEXIT_CRITICAL(&s_service.lock);
    }
    free_config(saved);
}
#endif

esp_err_t qwen_realtime_start(void)
{
    if (s_service.config) {
        return ESP_ERR_INVALID_STATE;
    }
    qr_config_t *cfg = calloc(1, sizeof(*cfg));
    if (!cfg) {
        qr_status_set("error", "Insufficient memory for settings");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = qr_config_load(cfg);
    if (err != ESP_OK) {
        qr_status_set("error", "Cannot read Qwen settings from NVS");
    } else if (!cfg->api_key[0]) {
        qr_status_set("unconfigured", "Missing API key");
    } else if (!cfg->enabled) {
        qr_status_set("disabled", "");
    } else if (qr_config_needs_workspace(cfg)) {
        qr_status_set("error", "Use the Beijing workspace-specific MaaS WSS endpoint for Qwen 3.8");
    } else {
        qr_status_set("standby", "Starting offline wake model, ES8311 and AEC");
        qr_audio_handle_t audio = NULL;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        err = qr_audio_start(&audio, qr_effective_voice(cfg));
#else
        err = qr_audio_start(&audio, cfg->voice);
#endif
        if (err != ESP_OK) {
            const char *reason = "Offline wake model, ES8311 or AEC initialization failed. Check the device log";
            if (err == ESP_ERR_NO_MEM) {
                reason = "Insufficient memory for offline wake model, ES8311 or AEC. Check PSRAM";
            } else if (err == ESP_ERR_INVALID_CRC) {
                reason = "Offline wake model decompression failed. Check the firmware image";
            }
            qr_status_set("error", reason);
        } else {
#if defined(S31_WAVE4) && S31_WAVE4 == 1
            // A newly scheduled RX task may handle a wake before qr_net_start
            // returns. Publish to that task now, to HTTP only after success.
            s_service.worker_config = cfg;
#endif
            err = qr_net_start(cfg, audio);
            if (err == ESP_OK) {
                portENTER_CRITICAL(&s_service.lock);
                s_service.audio = audio;
                s_service.config = cfg;
                portEXIT_CRITICAL(&s_service.lock);
                ESP_LOGI(TAG, "Voice workers started, free internal RAM %u B, free PSRAM %u B",
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
                return ESP_OK;
            }
#if defined(S31_WAVE4) && S31_WAVE4 == 1
            s_service.worker_config = NULL; // No RX task exists on failure.
#endif
            qr_audio_stop(audio);
            qr_status_set("error", "Cannot start the WebSocket service");
        }
    }
    free_config(cfg);
    return err;
}

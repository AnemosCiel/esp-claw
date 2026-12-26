// SPDX-License-Identifier: Apache-2.0
#include "qr_audio.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include "esp_afe_aec.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "qr_ack.h"
#include "qr_audio_board.h"
#include "qr_audio_dsp.h"
#include "qr_cache.h"
#include "qr_diag.h"
#include "qr_wake.h"
#include "qr_pcm_layout.h"
#include "qr_tone.h"
#include "qr_turn.h"
#include "qr_worker.h"
#include "sdkconfig.h"
#include "qr_render.h"
#include "qr_volume.h"

static const char *TAG = "qr_audio";

enum {
    PLAYBACK_CAPACITY = QR_CLOUD_RATE * QR_PLAYBACK_SECONDS,
    PLAYBACK_FALLBACK = QR_CLOUD_RATE * 12,
    NET_HEADROOM = 1024 * 1024,
    REFERENCE_DELAY = QR_CODEC_RATE * CONFIG_QR_AEC_DELAY_MS / 1000,
    UPLINK_CAPACITY = QR_AUDIO_FRAME_SAMPLES * QR_UPLINK_FRAMES,
    AFE_MAX_CHUNK = 1024,
    DRAIN_BLOCKS = QR_DMA_DESCRIPTORS + 1,
    MIC_PRIORITY = 15,
    PLAY_PRIORITY = 16,
    WAKE_PRIORITY = 5,
    WAKE_CAPACITY = QR_CODEC_RATE / 2,
};

_Static_assert((unsigned)QR_DMA_FRAMES == QR_NATIVE_BLOCK && (unsigned)QR_CODEC_RATE == QR_NATIVE_RATE,
               "DSP tick must equal one native I2S block");
_Static_assert(QR_PREBUFFER_SAMPLES % QR_CLOUD_BLOCK == 0 && QR_REBUFFER_SAMPLES % QR_CLOUD_BLOCK == 0 &&
               (size_t)QR_REBUFFER_SAMPLES <= PLAYBACK_FALLBACK,
               "Playback prebuffer must fit the ring and contain whole DMA blocks");
_Static_assert(QR_AUDIO_FRAME_SAMPLES * 1000000 == QR_CODEC_RATE * QR_WAKE_FRAME_US, "Wake frame duration");

typedef struct {
    uint32_t rendered[QR_RENDER_SOURCES];
    uint32_t read_frames;
    uint32_t dropped;
    uint32_t deltas;
    qr_jitter_stats_t playback;
    uint32_t overflows;
    size_t uplink_peak;
    size_t playback_peak_ms;
    int64_t last_read_us;
    int64_t max_read_gap_us;
} turn_stats_t;

// Written by the audio workers under the queue mutex. Only RX publishes
// snapshots, so a delayed worker cannot update diagnostics for a later wake.
typedef struct {
    int64_t cue_us;
    int64_t pcm_us;
    int64_t stop_us;
    int64_t wake_us;
    bool wake_cached;
    bool interrupt_cached;
    bool stopped;
    bool natural;
    qr_handoff_t handoff;
    int64_t handoff_us;
} audio_timing_t;

struct qr_audio {
    qr_audio_board_t board;
    afe_aec_handle_t *aec;
    size_t feed_frames;
    int16_t *scratch;  // Owns the aligned worker slices, separate from I2S DMA.
    int16_t *mr;       // Only the capture worker touches interleaved microphone/reference PCM.
    int16_t *turn_ref; // Snapshot before AEC may overwrite the input slots.
    int16_t *clean;    // One aligned AEC output block.
    int16_t *capture;  // The capture worker assembles 32 ms frames.
    int16_t *cloud;    // The playback worker owns these three staging buffers.
    int16_t *mono;
    int16_t *stereo;

    // This mutex protects all queues, PA control, epochs, readiness and counters.
    // Never hold it over I2S, AFE, network I/O or waits for another task.
    SemaphoreHandle_t lock;
    SemaphoreHandle_t available;
    SemaphoreHandle_t wake_available;
    SemaphoreHandle_t wake_detected; // Offline keyword -> RX, independent of PCM availability.
    qr_wake_handle_t wake;
    qr_turn_t turn;
    qr_wake_queue_t standby;
    size_t wake_chunk;
    int16_t *wake_pcm;
    bool wake_pending;
    bool failure_armed;
    qr_wake_probe_t probe;
    bool cache_ready;
    qr_wake_probe_t following; // Active iff this wake claimed the local clip.
    qr_cache_clip_t clip;
    size_t clip_samples; // Padded length, including a selected but not yet started wake.
    size_t cue_remaining;
    qr_ack_kind_t cue_kind;
    qr_tone_kind_t tone_kind;
    const char *voice; // Immutable name, paired with interrupt_samples under lock.
    size_t interrupt_samples;
    size_t discard_samples;
    bool output_in_flight;
    bool alarm;
    qr_pcm_ring_t uplink;
    qr_pcm_ring_t ref;
    qr_jitter_t jitter;
    bool ready;
    qr_mic_gate_t gate;
    uint32_t playback_epoch;
    turn_stats_t stats;
    unsigned mute_blocks;
    unsigned pa_tail;
    int64_t far_until;
    int64_t last_cue_us;
    int64_t cue_hit_us;
    int64_t wake_hit_us;
    audio_timing_t timing;

    qr_audio_health_t health;
    atomic_bool stopping;
    atomic_uint workers;
    TaskHandle_t tasks[3];
    unsigned launched;
};

bool qr_audio_faulted(qr_audio_handle_t a)
{
    return !a || atomic_load(&a->health.faults) != 0;
}

static void record_health(qr_audio_handle_t a, qr_health_path_t path, esp_err_t result)
{
    static const char *const paths[QR_HEALTH_PATHS] = {"I2S read", "AEC output", "I2S write"};
    if (qr_health_update(&a->health, path, result == ESP_OK)) {
        if (result == ESP_OK) {
            ESP_LOGI(TAG, "%s recovered", paths[path]);
        } else {
            ESP_LOGE(TAG, "%s failed repeatedly: %s", paths[path], esp_err_to_name(result));
        }
    }
}

static void reset_reference(qr_audio_handle_t a)
{
    qr_pcm_clear(&a->ref);
    memset(a->ref.pcm, 0, REFERENCE_DELAY * sizeof(int16_t));
    a->ref.count = REFERENCE_DELAY;
    a->far_until = 0;
}

static void clear_clip_locked(qr_audio_handle_t a)
{
    a->clip = (qr_cache_clip_t){0};
    a->clip_samples = 0;
}

// Muting the physical output is immediate. A silenced DMA revolution also prevents
// a late write, already in flight at interruption, from leaking into the next turn.
static void mute_output_locked(qr_audio_handle_t a, int64_t hit_us)
{
    a->probe.local_hit_us = 0;
    ++a->playback_epoch;
    a->mute_blocks = DRAIN_BLOCKS;
    a->pa_tail = 0;
    a->alarm = false;
    a->cue_remaining = 0;
    clear_clip_locked(a);
    a->output_in_flight = false;
    a->last_cue_us = 0;
    a->cue_hit_us = 0;
    esp_err_t muted = qr_audio_board_amp(&a->board, false);
    if (hit_us > 0 && muted == ESP_OK) {
        int64_t now = esp_timer_get_time();
        if (now >= hit_us) {
            a->timing.stop_us = now - hit_us;
            a->timing.stopped = true;
        }
    }
    qr_jitter_reset(&a->jitter);
    reset_reference(a);
    a->far_until = qr_mic_echo_until(esp_timer_get_time(), 0, CONFIG_QR_AEC_DELAY_MS);
}

static void interrupt_locked(qr_audio_handle_t a, int64_t hit_us)
{
    qr_mic_abort_preroll(&a->gate, &a->uplink);
    mute_output_locked(a, hit_us);
}

// No sample from the previous mode is ever replayed. Also flush a complete RX
// DMA revolution before release, even if capture stalled while the DAC drained.
static void switch_mic_locked(qr_audio_handle_t a, qr_mic_mode_t mode)
{
    a->probe.local_hit_us = 0;
    qr_mic_switch(&a->gate, mode, &a->uplink);
    a->uplink.capacity = QR_AUDIO_FRAME_SAMPLES * (mode == QR_MIC_WAKING ? QR_WAKE_FRAMES : QR_UPLINK_FRAMES);
    a->discard_samples = DRAIN_BLOCKS * QR_DMA_FRAMES;
    qr_wake_reset(&a->standby, mode == QR_MIC_ANSWER);
}

static void select_clip_locked(qr_audio_handle_t a)
{
    a->clip_samples = qr_cache_pick(&a->clip);
    if (!a->clip_samples || a->clip_samples % QR_DMA_FRAMES) clear_clip_locked(a);
}

static bool local_wake_locked(qr_audio_handle_t a, int64_t captured_us)
{
    if (!a->clip_samples || qr_audio_faulted(a) || atomic_load(&a->stopping) ||
        (a->gate.mode != QR_MIC_PREROLL && a->gate.mode != QR_MIC_LISTEN) ||
        !qr_wake_probe_claim_local(&a->probe, captured_us)) return false;
    // Throw away only the observed silence. A new epoch protects the cue and
    // echo tail. Promotion during playback preserves this drain; promotion after
    // it preserves the new preroll containing the user's next words.
    switch_mic_locked(a, a->ready ? QR_MIC_HOLD : QR_MIC_WAKING);
    a->gate.local_cue = true;
    a->following = (qr_wake_probe_t){.active = true};
    a->uplink.capacity = QR_AUDIO_FRAME_SAMPLES * QR_WAKE_FRAMES;
    a->cue_kind = QR_ACK_WAKE;
    a->cue_remaining = a->clip_samples;
    xSemaphoreGive(a->available);
    return true;
}

static void handoff_locked(qr_audio_handle_t a)
{
    int64_t now = esp_timer_get_time();
    bool natural = a->gate.natural;
    qr_handoff_t result = qr_mic_handoff(&a->gate, &a->uplink, now);
    if (result == QR_HANDOFF_WAIT) return;
    qr_wake_reset(&a->standby, false);
    a->timing.natural = natural;
    a->timing.handoff = result;
    a->timing.handoff_us = a->cue_hit_us ? now - a->cue_hit_us : 0;
    if (result == QR_HANDOFF_SPEECH) {
        a->cue_hit_us = 0;
        xSemaphoreGive(a->available);
    } else {
        clear_clip_locked(a);
        a->cue_kind = QR_ACK_INTERRUPT;
        a->cue_remaining = a->interrupt_samples;
        if (!a->cue_remaining) {
            a->tone_kind = QR_TONE_ACK;
            a->cue_remaining = qr_tone_samples(a->tone_kind);
        }
    }
}

static bool begin_answer(qr_audio_handle_t a, bool greeting)
{
    xSemaphoreTake(a->lock, portMAX_DELAY);
    bool begin = a->ready && !qr_mic_interrupting(&a->gate);
    if (begin) {
        switch_mic_locked(a, QR_MIC_ANSWER);
        a->jitter.greeting = greeting && !a->jitter.ring.count && !a->jitter.finished &&
                             !a->jitter.playing && !a->jitter.stalls && !a->jitter.draining;
    }
    xSemaphoreGive(a->lock);
    return begin;
}

bool qr_audio_begin(qr_audio_handle_t a)
{
    return begin_answer(a, false);
}

bool qr_audio_begin_greeting(qr_audio_handle_t a)
{
    return begin_answer(a, true);
}

static uint32_t rounded_ms(int64_t us)
{
    return us >= UINT32_MAX * INT64_C(1000) ? UINT32_MAX : (uint32_t)((us + 999) / 1000);
}

static void publish_timing(audio_timing_t timing)
{
    if (timing.handoff != QR_HANDOFF_WAIT) {
        const char *reason = timing.natural && timing.handoff == QR_HANDOFF_SPEECH ? "natural" :
                             timing.handoff == QR_HANDOFF_SPEECH ? "speech" :
                             timing.handoff == QR_HANDOFF_CUE ? "cue" : "discard";
        ESP_LOGI(TAG, "interrupt handoff=%s elapsed_ms=%" PRIu32, reason, rounded_ms(timing.handoff_us));
    }
    if (timing.wake_us) {
        qr_diag_timing(QR_TIMING_CUE, rounded_ms(timing.wake_us));
        ESP_LOGI(TAG, "latency wake_to_%s_i2s_ms=%" PRIu32,
                 timing.wake_cached ? "cache" : "cloud", rounded_ms(timing.wake_us));
    }
    if (timing.cue_us) {
        ESP_LOGI(TAG, "latency interrupt_to_cue_i2s_ms=%" PRIu32 " cached=%d",
                 rounded_ms(timing.cue_us), timing.interrupt_cached);
    }
    if (timing.pcm_us) {
        qr_diag_timing(QR_TIMING_BUFFER, rounded_ms(timing.pcm_us));
        ESP_LOGI(TAG, "latency pcm_to_i2s_ms=%" PRIu32, rounded_ms(timing.pcm_us));
    }
    if (timing.stopped) {
        qr_diag_timing(QR_TIMING_STOP, rounded_ms(timing.stop_us));
        ESP_LOGI(TAG, "latency interrupt_to_pa_off_us=%" PRId64, timing.stop_us);
    }
}

bool qr_audio_poll(qr_audio_handle_t a, int64_t arrival_us, bool *blocked, bool *tool_ready)
{
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (a->gate.mode == QR_MIC_PREROLL) {
        // Expire even if the capture worker is blocked in the driver.
        qr_mic_preroll(&a->gate, &a->uplink, 0, esp_timer_get_time());
    }
    bool stop = a->gate.mode == QR_MIC_STOPPED;
    if (stop) {
        a->gate.mode = QR_MIC_CANCELLING;
    }
    if (qr_mic_interrupting(&a->gate)) {
        handoff_locked(a); // Also handles capture stalled in the driver.
    }
    *tool_ready = a->gate.mode == QR_MIC_LISTEN && a->gate.tool_pending;
    *blocked = a->probe.active || !qr_mic_accept_vad(&a->gate, arrival_us);
    audio_timing_t timing = a->timing;
    a->timing = (audio_timing_t){0};
    xSemaphoreGive(a->lock);
    publish_timing(timing);
    return stop;
}

bool qr_audio_can_send(qr_audio_handle_t a, uint32_t epoch)
{
    xSemaphoreTake(a->lock, portMAX_DELAY);
    bool allowed = a->ready && !a->probe.active && qr_mic_can_send(&a->gate, epoch);
    xSemaphoreGive(a->lock);
    return allowed;
}

// Snapshot under the same lock as queue operations. A finished stream can
// only drain, so no subsequent underrun can be charged to its successor.
static turn_stats_t take_stats_locked(qr_audio_handle_t a)
{
    turn_stats_t stats = a->stats;
    stats.playback = qr_jitter_take_stats(&a->jitter);
    a->stats = (turn_stats_t){0};
    return stats;
}

static void publish_stats(const char *reason, turn_stats_t stats)
{
    const uint32_t *frames = stats.rendered;
    if (frames[QR_RENDER_WAKE_CACHE] || frames[QR_RENDER_INTERRUPT_ADPCM] ||
        frames[QR_RENDER_FALLBACK_TONE] || frames[QR_RENDER_CLOUD]) {
        ESP_LOGI(TAG, "render_frames wake_cache=%" PRIu32 " interrupt_adpcm=%" PRIu32
                 " fallback_tone=%" PRIu32 " cloud=%" PRIu32,
                 frames[QR_RENDER_WAKE_CACHE], frames[QR_RENDER_INTERRUPT_ADPCM],
                 frames[QR_RENDER_FALLBACK_TONE], frames[QR_RENDER_CLOUD]);
    }
    if (stats.read_frames || stats.dropped || stats.deltas || stats.overflows || stats.playback.underflows) {
        qr_diag_audio(stats.dropped, stats.playback.underflows, stats.playback.stall_ms,
                      stats.playback.worst_stall_ms, stats.overflows);
        ESP_LOGI(TAG, "turn=%s up_frames=%" PRIu32 " up_dropped=%" PRIu32
                 " up_peak=%zums up_read_gap=%" PRId64 "ms down_deltas=%" PRIu32
                 " down_peak=%zums underflow=%" PRIu32 " stall_ms=%" PRIu32
                 " worst_stall_ms=%" PRIu32 " overflow=%" PRIu32,
                 reason, stats.read_frames, stats.dropped, stats.uplink_peak / (QR_CODEC_RATE / 1000),
                 stats.max_read_gap_us / 1000, stats.deltas, stats.playback_peak_ms,
                 stats.playback.underflows, stats.playback.stall_ms, stats.playback.worst_stall_ms,
                 stats.overflows);
    }
}

void qr_audio_resume(qr_audio_handle_t a)
{
    xSemaphoreTake(a->lock, portMAX_DELAY);
    turn_stats_t stats = take_stats_locked(a);
    if (a->gate.mode == QR_MIC_CANCELLING) {
        a->gate.mode = a->gate.cue_sent ? QR_MIC_HOLD : QR_MIC_HANDOFF;
        handoff_locked(a);
    }
    xSemaphoreGive(a->lock);
    publish_stats("local_interrupt", stats);
}

void qr_audio_interrupt(qr_audio_handle_t a)
{
    if (!a) {
        return;
    }
    xSemaphoreTake(a->lock, portMAX_DELAY);
    // Speech-start notifications before the first reply must not erase uplink losses.
    turn_stats_t stats = {0};
    if (a->stats.deltas || a->stats.overflows) {
        stats = take_stats_locked(a);
    }
    if (qr_mic_connecting(&a->gate)) {
        interrupt_locked(a, 0);
    } else if (a->ready && !qr_mic_interrupting(&a->gate)) {
        interrupt_locked(a, 0);
        switch_mic_locked(a, QR_MIC_HOLD);
    }
    xSemaphoreGive(a->lock);
    publish_stats("interrupt", stats);
}

bool qr_audio_playing(qr_audio_handle_t a)
{
    if (!a) {
        return false;
    }
    xSemaphoreTake(a->lock, portMAX_DELAY);
    bool playing = a->ready && !qr_audio_faulted(a) &&
                   (a->cue_remaining || a->output_in_flight || a->pa_tail || esp_timer_get_time() < a->far_until);
    xSemaphoreGive(a->lock);
    return playing;
}

bool qr_audio_listening(qr_audio_handle_t a)
{
    if (!a) {
        return false;
    }
    xSemaphoreTake(a->lock, portMAX_DELAY);
    bool listening = a->ready && !a->probe.active && !atomic_load(&a->stopping) && !qr_audio_faulted(a) &&
                     qr_mic_can_send(&a->gate, a->gate.epoch);
    xSemaphoreGive(a->lock);
    return listening;
}

bool qr_audio_take_wake(qr_audio_handle_t a, unsigned timeout_ms)
{
    if (timeout_ms > 1000) timeout_ms = 1000;
    if (!a || xSemaphoreTake(a->wake_detected, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return false;
    }
    xSemaphoreTake(a->lock, portMAX_DELAY);
    bool hit = !a->ready && a->wake_pending && !atomic_load(&a->stopping);
    a->wake_pending = false;
    xSemaphoreGive(a->lock);
    return hit;
}

void qr_audio_arm_wake(qr_audio_handle_t a)
{
    if (a) {
        xSemaphoreTake(a->lock, portMAX_DELAY);
        if (!a->ready) {
            if (qr_mic_connecting(&a->gate)) {
                interrupt_locked(a, 0);
            }
            qr_mic_switch(&a->gate, QR_MIC_OFFLINE, &a->uplink);
            a->wake_pending = false;
            xSemaphoreTake(a->wake_detected, 0); // Clear stale notification before rearming.
            a->failure_armed = false;
            a->cache_ready = false;
            a->following = (qr_wake_probe_t){0};
            clear_clip_locked(a);
            a->wake_hit_us = 0;
            a->probe.active = false;
            a->cue_hit_us = 0;
            qr_wake_reset(&a->standby, true);
        }
        xSemaphoreGive(a->lock);
    }
}

static const char *ack_voice(const char *voice)
{
    qr_voice_id_t id = qr_voice_id(voice);
    return id < QR_VOICE_COUNT ? qr_style_voices[id] : NULL;
}

void qr_audio_set_voice(qr_audio_handle_t a, const char *voice)
{
    const char *name = ack_voice(voice);
    size_t samples = qr_ack_samples(name);
    xSemaphoreTake(a->lock, portMAX_DELAY);
    a->voice = name;
    a->interrupt_samples = samples % QR_DMA_FRAMES ? 0 : samples;
    xSemaphoreGive(a->lock);
}

void qr_audio_connecting(qr_audio_handle_t a)
{
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (!a->wake_pending && a->probe.active && !a->ready && !atomic_load(&a->stopping)) {
        a->failure_armed = true;
    }
    xSemaphoreGive(a->lock);
}

void qr_audio_cache_ready(qr_audio_handle_t a)
{
    if (!a) return;
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (a->failure_armed && a->probe.active && !a->cache_ready && !atomic_load(&a->stopping)) {
        a->cache_ready = true;
        select_clip_locked(a);
        local_wake_locked(a, 0); // Preparation may have overlapped all eight frames.
    }
    xSemaphoreGive(a->lock);
}

static bool wake_quiet_locked(qr_audio_handle_t a, bool final_check)
{
    if (!a->ready || !a->probe.active || atomic_load(&a->stopping)) return false;
    // A possible onset on the final frame also takes precedence over a greeting.
    bool quiet = !a->probe.continuing && !a->probe.voiced;
    if (quiet) qr_pcm_clear(&a->uplink);
    if (!quiet || final_check) {
        a->probe.active = false;
        if (!a->uplink.count) a->uplink.capacity = UPLINK_CAPACITY;
        xSemaphoreGive(a->available);
    }
    return quiet;
}

bool qr_audio_wake_cached(qr_audio_handle_t a)
{
    if (!a) return false;
    xSemaphoreTake(a->lock, portMAX_DELAY);
    bool cached = a->following.active;
    xSemaphoreGive(a->lock);
    return cached;
}

bool qr_audio_wake_following(qr_audio_handle_t a)
{
    if (!a) return false;
    xSemaphoreTake(a->lock, portMAX_DELAY);
    bool following = a->following.continuing;
    xSemaphoreGive(a->lock);
    return following;
}

bool qr_audio_wake_continuing(qr_audio_handle_t a)
{
    if (!a) return false;
    xSemaphoreTake(a->lock, portMAX_DELAY);
    bool continuing = a->probe.active && a->probe.continuing;
    xSemaphoreGive(a->lock);
    return continuing;
}

bool qr_audio_wake_quiet(qr_audio_handle_t a, bool final_check)
{
    if (!a) return false;
    xSemaphoreTake(a->lock, portMAX_DELAY);
    bool quiet = wake_quiet_locked(a, final_check);
    xSemaphoreGive(a->lock);
    return quiet;
}

bool qr_audio_wake_greeting(qr_audio_handle_t a)
{
    if (!a) return false;
    TickType_t start = xTaskGetTickCount();
    const TickType_t window = pdMS_TO_TICKS(QR_WAKE_WINDOW_US / 1000);
    for (;;) {
        xSemaphoreTake(a->lock, portMAX_DELAY);
        if (!a->ready || !a->probe.active || atomic_load(&a->stopping)) {
            xSemaphoreGive(a->lock);
            return false;
        }
        TickType_t elapsed = xTaskGetTickCount() - start;
        // A fast handshake may finish before the initial RX DMA drain. Allow
        // one more window only for a hit, waking immediately on each frame.
        TickType_t limit = a->clip_samples ? 2 * window : window;
        if (a->probe.continuing || a->probe.quiet_frames >= QR_WAKE_QUIET_FRAMES || elapsed >= limit) {
            // A local selection still pending here never obtained eight clean
            // frames. Preserve uncertain speech and do not request a second cue.
            if (a->clip_samples) {
                clear_clip_locked(a);
                a->probe.active = false;
                xSemaphoreGive(a->lock);
                return false;
            }
            bool greet = wake_quiet_locked(a, false);
            xSemaphoreGive(a->lock);
            return greet;
        }
        xSemaphoreGive(a->lock);
        xSemaphoreTake(a->available, limit - elapsed);
    }
}

static void tone_locked(qr_audio_handle_t a, qr_tone_kind_t kind)
{
    a->cue_hit_us = 0;
    clear_clip_locked(a);
    a->cue_kind = QR_ACK_WAKE;
    a->alarm = kind == QR_TONE_ALARM;
    a->tone_kind = kind;
    a->cue_remaining = qr_tone_samples(kind);
}

void qr_audio_wake_failed(qr_audio_handle_t a)
{
    if (!a) return;
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (!a->ready && a->failure_armed && !atomic_load(&a->stopping)) {
        a->failure_armed = false;
        tone_locked(a, QR_TONE_FAULT);
    }
    xSemaphoreGive(a->lock);
}

void qr_audio_idle_timeout(qr_audio_handle_t a)
{
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (!a->ready && !a->cue_remaining && !atomic_load(&a->stopping)) tone_locked(a, QR_TONE_SLEEP);
    xSemaphoreGive(a->lock);
}

static bool play_tone(qr_audio_handle_t a, qr_tone_kind_t kind, bool timer)
{
    if (!a) return false;
    xSemaphoreTake(a->lock, portMAX_DELAY);
    bool idle = a->ready ? (a->gate.mode == QR_MIC_LISTEN && (!timer || !a->gate.tool_pending)) ||
                           (!timer && a->gate.mode == QR_MIC_HOLD) :
                           a->gate.mode == QR_MIC_OFFLINE && a->standby.armed;
    bool play = idle && !a->probe.active && !a->wake_pending && !a->cue_remaining &&
                !a->output_in_flight && !a->mute_blocks && !a->pa_tail && !a->jitter.ring.count &&
                esp_timer_get_time() >= a->far_until && !qr_audio_faulted(a) && !atomic_load(&a->stopping);
    if (play) {
        if (a->ready) switch_mic_locked(a, QR_MIC_HOLD);
        else reset_reference(a);
        qr_wake_reset(&a->standby, true);
        tone_locked(a, kind);
    }
    xSemaphoreGive(a->lock);
    return play;
}

bool qr_audio_alarm(qr_audio_handle_t a)
{
    return play_tone(a, QR_TONE_ALARM, true);
}

bool qr_audio_beep(qr_audio_handle_t a, qr_tone_kind_t kind)
{
    return play_tone(a, kind, false);
}

void qr_audio_set_ready(qr_audio_handle_t a, bool ready, unsigned output_hz)
{
    if (!a) {
        return;
    }
    turn_stats_t stats = {0};
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (atomic_load(&a->stopping) || (ready && output_hz != QR_NATIVE_RATE && output_hz != QR_CLOUD_RATE)) {
        ready = false;
    }
    bool connecting = qr_mic_connecting(&a->gate);
    if (!ready) {
        a->probe.active = false;
        a->following = (qr_wake_probe_t){0};
    }
    a->wake_pending = false;
    if (connecting || a->ready != ready || (ready && a->jitter.block != output_hz * QR_BLOCK_MS / 1000)) {
        if (a->ready && ready) {
            interrupt_locked(a, 0);
        }
        // Authenticate only this first attempt. An expired / failed attempt
        // takes the usual fresh epoch, including the RX DMA drain.
        bool keep = ready && connecting && !qr_audio_faulted(a) &&
                    qr_mic_promote(&a->gate, &a->uplink, esp_timer_get_time());
        if (!keep) {
            if (ready) qr_wake_probe_restart(&a->probe);
            switch_mic_locked(a, ready ? QR_MIC_HOLD : QR_MIC_OFFLINE);
            stats = take_stats_locked(a);
        }
        a->ready = ready;
        if (ready) {
            qr_jitter_configure(&a->jitter, output_hz);
        } else {
            interrupt_locked(a, 0);
        }
    }
    audio_timing_t timing = a->timing;
    a->timing = (audio_timing_t){0};
    xSemaphoreGive(a->lock);
    if (!ready) {
        xSemaphoreGive(a->available);
    }
    publish_timing(timing);
    publish_stats(ready ? "reconfigure" : "disconnect", stats);
}

bool qr_audio_read(qr_audio_handle_t a, int16_t *pcm, size_t samples, uint32_t timeout_ms,
                   uint32_t *epoch)
{
    if (!a || !pcm || !epoch || samples != QR_AUDIO_FRAME_SAMPLES) {
        return false;
    }
    TickType_t start = xTaskGetTickCount();
    TickType_t limit = pdMS_TO_TICKS(timeout_ms);
    bool waiting = false;
    uint32_t session = 0;
    for (;;) {
        xSemaphoreTake(a->lock, portMAX_DELAY);
        // A disconnect may be followed by a new session before a waiting TX task runs.
        bool ready = a->ready && (!waiting || session == a->gate.epoch);
        session = a->gate.epoch;
        waiting = true;
        bool got = ready && !a->probe.active && qr_mic_can_send(&a->gate, session) && a->uplink.count >= samples &&
                   qr_pcm_read(&a->uplink, pcm, samples) == samples;
        if (got) {
            if (!a->uplink.count) {
                qr_pcm_clear(&a->uplink);
                a->uplink.capacity = UPLINK_CAPACITY;
            }
            *epoch = session;
            int64_t now = esp_timer_get_time();
            ++a->stats.read_frames;
            if (a->stats.last_read_us && now - a->stats.last_read_us > a->stats.max_read_gap_us) {
                a->stats.max_read_gap_us = now - a->stats.last_read_us;
            }
            a->stats.last_read_us = now;
        }
        xSemaphoreGive(a->lock);
        if (got || !ready) {
            return got;
        }
        TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= limit || xSemaphoreTake(a->available, limit - elapsed) != pdTRUE) {
            return false;
        }
    }
}

bool qr_audio_write(qr_audio_handle_t a, const int16_t *pcm, size_t samples)
{
    if (!a || !pcm || !samples) {
        return false;
    }
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (qr_mic_interrupting(&a->gate)) {
        // A delta decoded concurrently with a local stop belongs to the discarded turn.
        xSemaphoreGive(a->lock);
        return true;
    }
    bool accepted = a->gate.mode == QR_MIC_ANSWER && qr_jitter_push(&a->jitter, pcm, samples, esp_timer_get_time());
    if (accepted) {
        ++a->stats.deltas;
        size_t queued_ms = a->jitter.ring.count * QR_BLOCK_MS / a->jitter.block;
        if (queued_ms > a->stats.playback_peak_ms) {
            a->stats.playback_peak_ms = queued_ms;
        }
    } else if (a->ready && a->stats.overflows < UINT32_MAX) {
        ++a->stats.overflows;
    }
    xSemaphoreGive(a->lock);
    return accepted;
}

void qr_audio_finish(qr_audio_handle_t a, bool tool_pending)
{
    if (!a) {
        return;
    }
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (a->gate.mode == QR_MIC_ANSWER) {
        // Keep inference alive through the tail. Do not reset its partial syllable.
        a->gate.mode = QR_MIC_DRAIN;
        a->jitter.finished = true;
    }
    if (a->ready && tool_pending && !qr_mic_interrupting(&a->gate)) {
        if (a->gate.mode == QR_MIC_LISTEN) {
            // A late response.done can carry a tool after audio.done drained.
            switch_mic_locked(a, QR_MIC_LISTEN);
        }
        a->gate.tool_pending = true;
    }
    turn_stats_t stats = take_stats_locked(a);
    xSemaphoreGive(a->lock);
    publish_stats("finish", stats);
}

void qr_audio_tool_done(qr_audio_handle_t a)
{
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (a->gate.mode == QR_MIC_LISTEN && a->gate.tool_pending) {
        switch_mic_locked(a, QR_MIC_HOLD);
    }
    xSemaphoreGive(a->lock);
}

void qr_audio_tool_cue(qr_audio_handle_t a)
{
    if (!a) return;
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (a->ready && (a->gate.mode == QR_MIC_LISTEN || a->gate.mode == QR_MIC_HOLD) &&
        !a->cue_remaining && !a->output_in_flight && !qr_audio_faulted(a)) {
        // Dispatch usually released capture already. Let qr_mic_release drain the tone.
        if (a->gate.mode == QR_MIC_LISTEN) switch_mic_locked(a, QR_MIC_HOLD);
        tone_locked(a, QR_TONE_TOOL);
    }
    xSemaphoreGive(a->lock);
}

static void worker_exit(qr_audio_handle_t a)
{
    // No more accesses to a. The owner joins and deletes the parked task.
    atomic_fetch_sub(&a->workers, 1);
    for (;;) {
        vTaskSuspend(NULL);
    }
}

static void wake_task(void *arg)
{
    qr_audio_handle_t a = arg;
    uint32_t last_epoch = 0;
    unsigned consecutive = 0;
    while (!atomic_load(&a->stopping)) {
        xSemaphoreTake(a->lock, portMAX_DELAY);
        uint32_t epoch = a->standby.epoch;
        bool interrupt = a->ready;
        bool alarm = a->alarm;
        qr_pcm_ring_t *r = &a->standby.ring;
        bool got = a->standby.armed && r->count >= a->wake_chunk &&
                   qr_pcm_read(r, a->wake_pcm, a->wake_chunk) == a->wake_chunk;
        xSemaphoreGive(a->lock);
        if (!got) {
            consecutive = 0;
            xSemaphoreTake(a->wake_available, pdMS_TO_TICKS(100));
            continue;
        }
        qr_mn_result_t result = qr_wake_detect(a->wake, a->wake_pcm, epoch != last_epoch, interrupt, alarm);
        last_epoch = epoch;
        if (result == QR_MN_MATCH) {
            int64_t hit_us = esp_timer_get_time();
            xSemaphoreTake(a->lock, portMAX_DELAY);
            bool latched = interrupt == a->ready && qr_wake_latch(&a->standby, epoch);
            if (latched && alarm) {
                // No cloud turn to cancel. A live session resumes listening
                // after the muted DMA tail, standby takes the normal wake path.
                mute_output_locked(a, hit_us);
                if (interrupt) switch_mic_locked(a, QR_MIC_HOLD);
            } else if (latched && interrupt && a->gate.natural) {
                // Already muted. Retract the entire tentative phrase, without
                // requiring RX to cancel the same response a second time.
                qr_mic_switch(&a->gate, a->gate.mode, &a->uplink);
                a->gate.stop_us = esp_timer_get_time();
                a->discard_samples = 0;
            } else if (latched && interrupt) {
                // Silence locally even if RX is blocked on a network operation.
                interrupt_locked(a, hit_us);
                switch_mic_locked(a, QR_MIC_STOPPED);
                if (a->board.pa_configured && !qr_audio_faulted(a)) {
                    a->gate.stop_us = esp_timer_get_time();
                }
            }
            if (latched && !interrupt) {
                // Drain RX immediately, without waiting for the network polling tick.
                switch_mic_locked(a, QR_MIC_WAKING);
                a->probe = (qr_wake_probe_t){.active = true, .local_hit_us = hit_us};
                a->wake_pending = true;
                a->wake_hit_us = hit_us;
                a->failure_armed = false;
                if (qr_audio_faulted(a)) qr_mic_abort_preroll(&a->gate, &a->uplink);
                xSemaphoreGive(a->wake_detected);
            } else if (latched && !alarm) {
                a->cue_hit_us = hit_us;
            }
            xSemaphoreGive(a->lock);
            if (latched) {
                ESP_LOGI(TAG, "offline %s detected", interrupt ? "interrupt" : "wake");
            }
        }
        if (++consecutive >= 8) {
            // Yield even if a long scheduling stall left a continuous backlog.
            consecutive = 0;
            vTaskDelay(1);
        }
    }
    worker_exit(a);
}

static bool answering(qr_audio_handle_t a)
{
    return a->gate.mode == QR_MIC_ANSWER || a->gate.mode == QR_MIC_DRAIN;
}

// Called with the lock held. Only the capture task uses the detector.
static bool stage_turn_locked(qr_audio_handle_t a, unsigned ref_mean, int64_t now)
{
    uint32_t epoch = a->gate.epoch;
    bool local = a->gate.local_cue;
    bool active = a->output_in_flight || a->pa_tail || (local && a->cue_remaining);
    xSemaphoreGive(a->lock);
    qr_turn_result_t result = qr_turn_step(&a->turn, a->capture, ref_mean, active, now);
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (epoch != a->gate.epoch || (!answering(a) && !a->gate.local_cue) || atomic_load(&a->stopping)) return false;
    if (a->gate.tool_pending || qr_audio_faulted(a) || (!local && a->cue_remaining) || a->mute_blocks ||
        (result != QR_TURN_DROP &&
         !qr_pcm_write(&a->uplink, a->capture, QR_AUDIO_FRAME_SAMPLES))) {
        qr_turn_reset(&a->turn);
        qr_pcm_clear(&a->uplink);
    } else if (result == QR_TURN_DROP) {
        qr_pcm_clear(&a->uplink);
    } else if (result == QR_TURN_TAKE) {
        int64_t hit = esp_timer_get_time();
        if (local) {
            // No cloud audio to cancel. Preserve the AEC candidate even when
            // the first WSS handshake has not promoted WAKING to HOLD yet.
            mute_output_locked(a, hit);
            a->following.continuing = true;
            a->gate.continuing = true;
            a->discard_samples = 0;
            return true;
        }
        interrupt_locked(a, hit);
        if (!a->board.pa_configured) {
            switch_mic_locked(a, QR_MIC_STOPPED);
            return false;
        }
        qr_mic_take_turn(&a->gate, esp_timer_get_time(), a->far_until);
        a->discard_samples = 0;
        a->cue_hit_us = hit;
    }
    return true;
}

static void mic_task(void *arg)
{
    qr_audio_handle_t a = arg;
    size_t pending = 0;
    uint32_t session = 0;
    uint32_t ref_sum = 0;
    int64_t last_probe_us = 0;
    while (!atomic_load(&a->stopping)) {
        xSemaphoreTake(a->lock, portMAX_DELAY);
        bool reset_turn = session != a->gate.epoch;
        if (reset_turn) {
            qr_turn_reset(&a->turn);
            if (a->gate.local_cue) {
                qr_turn_seed_wake(&a->turn, a->probe.quiet_frames, last_probe_us);
            }
            last_probe_us = 0;
            session = a->gate.epoch;
            pending = 0;
            ref_sum = 0;
        }
        xSemaphoreGive(a->lock);

        esp_err_t err = qr_audio_board_read(&a->board, a->mr, a->feed_frames);
        if (err != ESP_OK) {
            pending = 0;
            ref_sum = 0;
            qr_turn_reset(&a->turn);
            xSemaphoreTake(a->lock, portMAX_DELAY);
            a->probe.local_hit_us = 0;
            if (session == a->gate.epoch) {
                if (answering(a) || a->gate.local_cue) qr_pcm_clear(&a->uplink);
                qr_mic_abort_preroll(&a->gate, &a->uplink);
            }
            if (a->standby.armed) {
                qr_wake_reset(&a->standby, true);
            }
            xSemaphoreGive(a->lock);
            record_health(a, QR_HEALTH_MIC, err);
            vTaskDelay(pdMS_TO_TICKS(20) + 1);
            continue;
        }
        record_health(a, QR_HEALTH_MIC, err);
        xSemaphoreTake(a->lock, portMAX_DELAY);
        if ((!a->ready && !a->alarm && !qr_mic_connecting(&a->gate)) || session != a->gate.epoch) {
            if (session == a->gate.epoch && a->standby.armed && !a->mute_blocks &&
                !a->cue_remaining && !a->output_in_flight && !a->pa_tail &&
                esp_timer_get_time() >= a->far_until) {
                qr_wake_push(&a->standby, a->mr, a->feed_frames);
                xSemaphoreGive(a->wake_available);
            }
            xSemaphoreGive(a->lock);
            continue;
        }
        // Keep the physical mic in the left slot. Replace only the unused right slot.
        qr_ref_read(&a->ref, a->mr, a->feed_frames);
        xSemaphoreGive(a->lock);

        // The standalone FD AEC processes exactly one frame, without model loading
        // or a second asynchronous feed/fetch queue.
        for (size_t i = 0; i < a->feed_frames; ++i) {
            a->turn_ref[i] = a->mr[2 * i + 1];
        }
        size_t bytes = afe_aec_process(a->aec, a->mr, a->clean);
        bool valid = bytes == a->feed_frames * sizeof(*a->clean);
        if (!valid) {
            pending = 0;
            ref_sum = 0;
            qr_turn_reset(&a->turn);
            xSemaphoreTake(a->lock, portMAX_DELAY);
            a->probe.local_hit_us = 0;
            if (session == a->gate.epoch) {
                if (answering(a) || a->gate.local_cue) qr_pcm_clear(&a->uplink);
                qr_mic_abort_preroll(&a->gate, &a->uplink);
            }
            if (session == a->gate.epoch && a->standby.armed) {
                qr_wake_reset(&a->standby, true);
            }
            xSemaphoreGive(a->lock);
            record_health(a, QR_HEALTH_AEC, ESP_ERR_INVALID_SIZE);
            vTaskDelay(1);
            continue;
        }
        record_health(a, QR_HEALTH_AEC, ESP_OK);
        const int64_t captured_us = esp_timer_get_time();
        xSemaphoreTake(a->lock, portMAX_DELAY);
        if (session != a->gate.epoch || atomic_load(&a->stopping)) {
            xSemaphoreGive(a->lock);
            continue;
        }
        size_t src = 0;
        bool retaining = a->gate.local_cue && a->gate.continuing;
        bool candidate = ((answering(a) && !a->cue_remaining) || (a->gate.local_cue && !retaining)) &&
                         !a->gate.tool_pending && !a->mute_blocks && !qr_audio_faulted(a);
        bool probing = qr_mic_interrupting(&a->gate) && !a->gate.cue_sent;
        if (probing && a->gate.natural) {
            qr_wake_push_mono(&a->standby, a->clean, a->feed_frames);
            xSemaphoreGive(a->wake_available);
        } else if (probing) {
            // Drain RX concurrently with the muted DAC and network cancellation.
            // No pre-hit frame or partial capture can cross the epoch boundary.
            src = a->discard_samples < a->feed_frames ? a->discard_samples : a->feed_frames;
            a->discard_samples -= src;
            if (a->mute_blocks || a->output_in_flight || qr_audio_faulted(a)) {
                src = a->feed_frames;
            }
        } else if (a->gate.mode == QR_MIC_PREROLL) {
            if (!qr_mic_preroll(&a->gate, &a->uplink, pending + a->feed_frames, esp_timer_get_time())) {
                pending = 0;
                xSemaphoreGive(a->lock);
                continue;
            }
        } else if (!qr_mic_can_send(&a->gate, session)) {
            // The AEC keeps adapting. Protected PCM stays local until a confirmed turn.
            if (a->standby.armed && (!a->cue_remaining || a->alarm) && !a->mute_blocks) {
                qr_wake_push_mono(&a->standby, a->clean, a->feed_frames);
                xSemaphoreGive(a->wake_available);
            }
            bool queued = a->cue_remaining || a->jitter.ring.count;
            bool tail = a->mute_blocks || a->pa_tail;
            if (queued || tail || a->output_in_flight || a->gate.mode == QR_MIC_ANSWER) {
                a->discard_samples = DRAIN_BLOCKS * QR_DMA_FRAMES;
            } else if (a->discard_samples) {
                a->discard_samples = a->discard_samples > a->feed_frames ?
                                     a->discard_samples - a->feed_frames : 0;
            }
            // Let an in-progress candidate straddle the playback tail briefly.
            bool deciding = candidate && a->uplink.count &&
                             captured_us - a->far_until < (a->gate.local_cue ? 750000 : 500000);
            if (qr_mic_release(&a->gate, queued || a->discard_samples || deciding, a->output_in_flight,
                               tail, a->far_until, captured_us)) {
                qr_wake_reset(&a->standby, false);
                candidate = false;
            }
            if (!candidate && !retaining) {
                pending = ref_sum = 0;
                qr_turn_reset(&a->turn);
                qr_pcm_clear(&a->uplink);
                xSemaphoreGive(a->lock);
                continue;
            }
        }
        size_t count = a->feed_frames;
        while (src < count) {
            size_t part = QR_AUDIO_FRAME_SAMPLES - pending;
            if (part > count - src) {
                part = count - src;
            }
            memcpy(a->capture + pending, a->clean + src, part * sizeof(int16_t));
            if (candidate) {
                for (size_t i = src; i < src + part; ++i) {
                    int32_t ref = a->turn_ref[i];
                    ref_sum += ref < 0 ? -ref : ref;
                }
            }
            pending += part;
            src += part;
            if (pending == QR_AUDIO_FRAME_SAMPLES) {
                if (candidate) {
                    if (!stage_turn_locked(a, ref_sum / pending, captured_us)) break;
                    ref_sum = 0;
                    if (a->gate.local_cue && a->gate.continuing) {
                        candidate = false;
                    } else if (a->gate.natural) {
                        session = a->gate.epoch;
                        candidate = false;
                        probing = true;
                    }
                } else if (probing) {
                    if (!qr_mic_stage_interrupt(&a->gate, &a->uplink, a->capture, pending,
                                                captured_us, a->far_until)) {
                        pending = 0;
                        break;
                    }
                } else if (qr_frame_push(&a->uplink, a->capture, pending, &a->stats.dropped)) {
                    qr_wake_probe_frame(&a->probe, a->capture, pending);
                    if (a->probe.active) {
                        qr_wake_probe_timing(&a->probe, last_probe_us, captured_us);
                        last_probe_us = captured_us;
                    }
                    qr_wake_probe_frame(&a->following, a->capture, pending);
                    if (a->probe.active && local_wake_locked(a, captured_us)) {
                        pending = 0;
                        break;
                    }
                    if (a->uplink.count > a->stats.uplink_peak) {
                        a->stats.uplink_peak = a->uplink.count;
                    }
                    if (a->ready) {
                        xSemaphoreGive(a->available);
                    }
                } else {
                    a->probe.local_hit_us = 0;
                }
                pending = 0;
            }
        }
        if (probing) {
            handoff_locked(a); // Local cue remains responsive even during a slow WS send.
        }
        xSemaphoreGive(a->lock);
    }
    worker_exit(a);
}

typedef struct {
    qr_render_t render;
    qr_render_source_t source;
    int64_t silent_origin_us;
    bool last_source_block;
    qr_playback_dsp_t dsp;
    uint32_t epoch;
    int64_t origin_us;
    bool cue;
    bool cached;
    bool cloud_pcm;
} playback_t;

static bool prepare_playback(qr_audio_handle_t a, playback_t *p)
{
    size_t count = 0;
    size_t cue = 0;
    qr_ack_kind_t kind = QR_ACK_WAKE;
    bool end = false;
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (p->epoch != a->playback_epoch) {
        memset(p, 0, sizeof(*p));
        p->epoch = a->playback_epoch;
    }
    const size_t block = a->jitter.block;
    p->origin_us = 0;
    p->cached = false;
    if (!a->mute_blocks && !p->dsp.flush) {
        if (a->cue_remaining) {
            cue = a->cue_remaining;
            kind = a->cue_kind;
            a->cue_remaining -= QR_DMA_FRAMES;
            // Copy one bounded block before releasing the lock. Once RX
            // returns from set_ready(false) it may replace the cache storage.
            if (a->clip_samples) {
                qr_cache_render(&a->clip, a->mono, QR_DMA_FRAMES, a->clip_samples - cue);
                p->cached = true;
                if (!a->cue_remaining) clear_clip_locked(a);
            }
            p->origin_us = a->cue_hit_us;
            a->cue_hit_us = 0;
        } else if (a->ready) {
            // Read before pull: it can reset a short completed reply. Never
            // attribute an older draining prefix or a recovery to a new turn.
            int64_t first = qr_jitter_origin(&a->jitter);
            count = qr_jitter_pull(&a->jitter, a->cloud, block, &end, esp_timer_get_time());
            p->origin_us = count ? first : 0;
        }
    }
    p->cue = cue != 0;
    p->cloud_pcm = count != 0;
    // Finish the resampler tail on a completed cloud block.
    bool sound = cue || count || p->dsp.flush ||
                 (p->dsp.active && end && block == QR_CLOUD_BLOCK);
    // Leading zeros do not open PA. Preserve a first-block timestamp only
    // across contiguous blocks of the same cue/response.
    if (!p->origin_us && (cue || count)) p->origin_us = p->silent_origin_us;
    p->silent_origin_us = 0;
    p->last_source_block = cue ? !a->cue_remaining : end;
    // RX can switch voices after release. Retain a consistent pair for
    // this frame without extending the mutex over the ADPCM decode.
    const char *voice = a->voice;
    size_t interrupt_samples = a->interrupt_samples;
    qr_tone_kind_t tone = a->tone_kind;
    a->output_in_flight = sound;
    xSemaphoreGive(a->lock);

    if (cue) {
        if (p->cached || (kind == QR_ACK_INTERRUPT && interrupt_samples)) {
            if (!p->cached) {
                qr_ack_render(voice, a->mono, QR_DMA_FRAMES, interrupt_samples - cue);
            }
            p->source = p->cached ? QR_RENDER_WAKE_CACHE : QR_RENDER_INTERRUPT_ADPCM;
        } else {
            p->source = QR_RENDER_FALLBACK_TONE;
            qr_tone_render(tone, a->mono, QR_DMA_FRAMES, qr_tone_samples(tone) - cue);
        }
    } else if (sound) {
        p->source = QR_RENDER_CLOUD;
        qr_render_block(&p->dsp, a->cloud, block, count, end, a->mono, 100);
    } else {
        memset(a->mono, 0, QR_DMA_FRAMES * sizeof(int16_t));
    }
    return sound;
}

static unsigned playback_volume(void)
{
    qr_volume_state_t v = qr_volume_get();
    return v.muted ? 0 : v.level;
}

// A normal mute may enqueue at most one more audible block (the 16 ms
// fade). Already submitted DMA cannot be rewritten. Feed only zeros for
// the existing PA tail, even on a quick unmute. The frame count is not a
// wall-clock deadline. Interrupts and write failures bypass this path and
// drop PA immediately via interrupt_locked(), invalidating the epoch.
static bool volume_commit_locked(qr_audio_handle_t a, qr_render_t *r, bool muting, bool sound)
{
    if (r->drain) --r->drain;  // Only successful zero writes reach here while draining.
    r->pending_mute = false;
    if (!muting && playback_volume()) return sound;
    if (!a->pa_tail) {
        // The first frame may have been submitted before a mute arrived.
        // Never enable PA for it. Flush that frame before any later enable.
        if (sound) r->drain = DRAIN_BLOCKS;
        r->level = 0;
        return false;
    }
    if (sound && !muting) {
        // Mute arrived inside I2S write. Latch it through the next render.
        r->pending_mute = true;
    } else {
        // PA bookkeeping below resets the tail for the fade or consumes
        // this zero block. Reopening is safe only once both counts expire.
        r->drain = sound ? DRAIN_BLOCKS : a->pa_tail - 1;
    }
    return sound;
}

static void playback_task(void *arg)
{
    qr_audio_handle_t a = arg;
    playback_t state = {0};
    while (!atomic_load(&a->stopping)) {
        qr_render_source_t previous = state.source;
        bool ended = state.last_source_block;
        bool sound = prepare_playback(a, &state);
        unsigned volume = playback_volume();
        bool muting = !volume || state.render.pending_mute;
        // level survives only a nonzero frame accepted with PA active. Never
        // borrow the next cue or reply as the previous source's fade.
        if (muting && (ended || previous != state.source)) state.render.level = 0;
        sound = qr_render_final(&state.render, sound && !muting ? volume : 0, a->mono, a->stereo);
        // I2S, including continuous silence, is the only playback clock.
        esp_err_t err = qr_audio_board_write(&a->board, a->stereo);
        int64_t written_us = sound ? esp_timer_get_time() : 0;
        xSemaphoreTake(a->lock, portMAX_DELAY);
        if (err != ESP_OK && state.epoch == a->playback_epoch) {
            interrupt_locked(a, 0);
        } else if (state.epoch == a->playback_epoch) {
            if (a->mute_blocks) {
                --a->mute_blocks;
            }
            sound = volume_commit_locked(a, &state.render, muting, sound);
            if (!sound && (state.cue || state.cloud_pcm)) {
                if (!state.last_source_block) {
                    state.silent_origin_us = state.origin_us;
                } else if (state.cached || state.cloud_pcm) {
                    // A completely muted greeting cannot time a later reply.
                    a->wake_hit_us = 0;
                }
            }
            // Success and matching epoch are mandatory. Even a frame muted
            // during I2S must retain its exact PCM in the delayed reference.
            if (a->ready || a->alarm || qr_mic_connecting(&a->gate)) {
                qr_ref_write(&a->ref, a->mono, QR_DMA_FRAMES, a->ref.capacity);
            }
            if (sound && !a->pa_tail && qr_audio_board_amp(&a->board, true) != ESP_OK) {
                interrupt_locked(a, 0);
            } else {
                if (sound) {
                    a->pa_tail = DRAIN_BLOCKS;
                    uint32_t *frames = &a->stats.rendered[state.source];
                    if (*frames != UINT32_MAX) ++*frames;
                    if ((state.cloud_pcm || (state.cached && a->cue_kind == QR_ACK_WAKE)) &&
                        a->wake_hit_us && written_us > a->wake_hit_us) {
                        a->timing.wake_us = written_us - a->wake_hit_us;
                        a->timing.wake_cached = state.cached;
                        a->wake_hit_us = 0;
                    }
                    if (state.origin_us > 0 && written_us > state.origin_us) {
                        if (state.cue) {
                            a->timing.cue_us = written_us - state.origin_us;
                            a->timing.interrupt_cached = state.source == QR_RENDER_INTERRUPT_ADPCM;
                        } else {
                            a->timing.pcm_us = written_us - state.origin_us;
                        }
                    }
                } else if (a->pa_tail && !--a->pa_tail) {
                    esp_err_t muted = qr_audio_board_amp(&a->board, false);
                    if (muted != ESP_OK) {
                        qr_mic_abort_preroll(&a->gate, &a->uplink);
                    }
                    a->far_until = qr_mic_echo_until(esp_timer_get_time(), muted == ESP_OK ? a->last_cue_us : 0,
                                                     CONFIG_QR_AEC_DELAY_MS);
                    a->last_cue_us = 0;
                }
                if (!a->cue_remaining && !a->pa_tail) a->alarm = false;
                if (a->ready || a->alarm || qr_mic_connecting(&a->gate)) {
                    if (sound) {
                        a->last_cue_us = state.cue ? esp_timer_get_time() : 0;
                    }
                }
            }
        }
        xSemaphoreGive(a->lock);
        record_health(a, QR_HEALTH_PLAYBACK, err);
        if (err != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(20) + 1);
        }
    }
    worker_exit(a);
}

static esp_err_t create_afe(qr_audio_handle_t a)
{
    a->aec = afe_aec_create("MR", 4, AFE_TYPE_FD, AFE_MODE_LOW_COST);
    ESP_RETURN_ON_FALSE(a->aec && a->aec->handle && a->aec->data, ESP_ERR_NO_MEM, TAG, "AFE AEC");
    int feed = afe_aec_get_chunksize(a->aec);
    ESP_RETURN_ON_FALSE(a->aec->mode == AEC_MODE_FD_LOW_COST && feed > 0 && feed <= AFE_MAX_CHUNK,
                        ESP_ERR_INVALID_SIZE, TAG, "AFE AEC format");
    a->feed_frames = feed;
    ESP_LOGI(TAG, "MR FD AEC frame=%d delay=%dms", feed, CONFIG_QR_AEC_DELAY_MS);
    return ESP_OK;
}

static bool allocate_scratch(qr_audio_handle_t a)
{
    // Both chunk sizes were validated against the 1024-sample model limits.
    const size_t samples[] = {a->wake_chunk, a->feed_frames * 2, a->feed_frames,
                              QR_AUDIO_FRAME_SAMPLES, QR_CLOUD_BLOCK, QR_DMA_FRAMES, QR_DMA_FRAMES * 2,
                              a->feed_frames};
    size_t offsets[sizeof(samples) / sizeof(samples[0])];
    size_t bytes;
    if (!qr_pcm_layout(samples, sizeof(samples) / sizeof(samples[0]), offsets, &bytes)) {
        return false;
    }
    a->scratch = heap_caps_aligned_alloc(QR_PCM_ALIGN, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!a->scratch) {
        return false;
    }
    a->wake_pcm = a->scratch + offsets[0];
    a->mr = a->scratch + offsets[1];
    a->clean = a->scratch + offsets[2];
    a->capture = a->scratch + offsets[3];
    a->cloud = a->scratch + offsets[4];
    a->mono = a->scratch + offsets[5];
    a->stereo = a->scratch + offsets[6];
    a->turn_ref = a->scratch + offsets[7];
    ESP_LOGI(TAG, "PCM scratch=%zuB PSRAM", bytes);
    return true;
}

static bool allocate_ring(qr_pcm_ring_t *ring, size_t samples)
{
    ring->capacity = samples;
    ring->pcm = heap_caps_malloc(samples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return ring->pcm != NULL;
}

static bool allocate_playback(qr_pcm_ring_t *ring)
{
    // Audio starts before the large, contiguous WebSocket packet pool.
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (heap_caps_get_largest_free_block(caps) >= PLAYBACK_CAPACITY * sizeof(int16_t) + NET_HEADROOM &&
        allocate_ring(ring, PLAYBACK_CAPACITY)) {
        if (heap_caps_get_largest_free_block(caps) < NET_HEADROOM) {
            heap_caps_free(ring->pcm);
            ring->pcm = NULL;
        }
    }
    if (!ring->pcm && !allocate_ring(ring, PLAYBACK_FALLBACK)) {
        return false;
    }
    ESP_LOGI(TAG, "playback=%zu samples PSRAM largest free block=%zuB",
             ring->capacity, heap_caps_get_largest_free_block(caps));
    return true;
}

static bool launch(qr_audio_handle_t a, TaskFunction_t fn, const char *name, uint32_t stack, unsigned priority)
{
    if (a->launched >= sizeof(a->tasks) / sizeof(a->tasks[0])) {
        return false;
    }
    atomic_fetch_add(&a->workers, 1);
    if (!qr_worker_start(fn, name, stack, a, priority, &a->tasks[a->launched])) {
        atomic_fetch_sub(&a->workers, 1);
        return false;
    }
    ++a->launched;
    return true;
}

static esp_err_t initialize(qr_audio_handle_t a)
{
    a->lock = xSemaphoreCreateMutex();
    a->available = xSemaphoreCreateBinary();
    a->wake_available = xSemaphoreCreateBinary();
    a->wake_detected = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(a->lock && a->available && a->wake_available && a->wake_detected,
                        ESP_ERR_NO_MEM, TAG, "audio semaphores");
    ESP_RETURN_ON_ERROR(qr_wake_open(&a->wake, &a->wake_chunk), TAG, "offline wake");
    ESP_RETURN_ON_FALSE(allocate_ring(&a->standby.ring, WAKE_CAPACITY),
                        ESP_ERR_NO_MEM, TAG, "wake buffers");
    qr_wake_reset(&a->standby, true);
    ESP_RETURN_ON_ERROR(create_afe(a), TAG, "AFE");
    ESP_RETURN_ON_FALSE(allocate_scratch(a) &&
                        allocate_ring(&a->uplink, QR_AUDIO_FRAME_SAMPLES * QR_WAKE_FRAMES) &&
                        allocate_ring(&a->ref, REFERENCE_DELAY + a->feed_frames + QR_DMA_FRAMES) &&
                        allocate_playback(&a->jitter.ring), ESP_ERR_NO_MEM, TAG, "PCM buffers");
    reset_reference(a);
    ESP_RETURN_ON_ERROR(qr_audio_board_open(&a->board, a->stereo), TAG, "board");
    if (!qr_turn_init(&a->turn)) ESP_LOGW(TAG, "Natural interruption unavailable; keywords only");
    a->mute_blocks = DRAIN_BLOCKS;
    ESP_RETURN_ON_FALSE(launch(a, playback_task, "qr_play", 4096, PLAY_PRIORITY) &&
                        launch(a, mic_task, "qr_mic", 6144, MIC_PRIORITY) &&
                        launch(a, wake_task, "qr_wake", 12288, WAKE_PRIORITY), ESP_ERR_NO_MEM, TAG, "audio tasks");
    return ESP_OK;
}

esp_err_t qr_audio_start(qr_audio_handle_t *out, const char *voice)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    qr_audio_handle_t a = heap_caps_calloc(1, sizeof(*a), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!a) {
        return ESP_ERR_NO_MEM;
    }
    atomic_init(&a->health.faults, 0);
    atomic_init(&a->workers, 0);
    atomic_init(&a->stopping, false);
    voice = ack_voice(voice);
    a->voice = voice;
    a->interrupt_samples = qr_ack_samples(voice);
    if (a->interrupt_samples % QR_DMA_FRAMES) {
        a->interrupt_samples = 0;
    }
    esp_err_t err = initialize(a);
    if (err != ESP_OK) {
        qr_audio_stop(a);
        return err;
    }
    *out = a;
    return ESP_OK;
}

void qr_audio_stop(qr_audio_handle_t a)
{
    if (!a) {
        return;
    }
    atomic_store(&a->stopping, true);
    if (a->wake_available) {
        xSemaphoreGive(a->wake_available);
    }
    if (a->lock && a->available) {
        qr_audio_set_ready(a, false, 0);
    }
    while (atomic_load(&a->workers)) {
        vTaskDelay(1);
    }
    while (a->launched) {
        qr_worker_delete(a->tasks[--a->launched]);
    }
    qr_audio_board_close(&a->board);
    qr_turn_deinit(&a->turn);
    qr_wake_close(a->wake);
    heap_caps_free(a->standby.ring.pcm);
    heap_caps_free(a->scratch);
    if (a->wake_available) {
        vSemaphoreDelete(a->wake_available);
    }
    if (a->wake_detected) {
        vSemaphoreDelete(a->wake_detected);
    }
    if (a->aec) {
        afe_aec_destroy(a->aec);
    }
    heap_caps_free(a->uplink.pcm);
    heap_caps_free(a->ref.pcm);
    heap_caps_free(a->jitter.ring.pcm);
    if (a->available) {
        vSemaphoreDelete(a->available);
    }
    if (a->lock) {
        vSemaphoreDelete(a->lock);
    }
    heap_caps_free(a);
}

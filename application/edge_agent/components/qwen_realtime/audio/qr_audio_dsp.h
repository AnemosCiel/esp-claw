// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

// Only one worker updates each path. The fault mask is shared with status readers.
typedef enum {
    QR_HEALTH_MIC,
    QR_HEALTH_AEC,
    QR_HEALTH_PLAYBACK,
    QR_HEALTH_PATHS
} qr_health_path_t;

typedef struct {
    atomic_uint faults;
    uint8_t streak[QR_HEALTH_PATHS];
} qr_audio_health_t;

// Return true only when a path enters or leaves the faulted state.
bool qr_health_update(qr_audio_health_t *health, qr_health_path_t path, bool success);

// All ring storage is owned by the audio service. Cross-task access is serialized by the caller.
typedef struct {
    int16_t *pcm;
    size_t capacity;
    size_t head;
    size_t count;
} qr_pcm_ring_t;

bool qr_pcm_write(qr_pcm_ring_t *ring, const int16_t *src, size_t n);
size_t qr_pcm_read(qr_pcm_ring_t *ring, int16_t *dst, size_t n);
void qr_pcm_clear(qr_pcm_ring_t *ring);

// Protected by the audio mutex. In-flight reads and TX batches carry epoch.
typedef enum {
    QR_MIC_OFFLINE, QR_MIC_LISTEN, QR_MIC_ANSWER, QR_MIC_DRAIN, QR_MIC_STOPPED, QR_MIC_CANCELLING, QR_MIC_HOLD,
    // First connection only. None of these states permits TX or cloud VAD.
    QR_MIC_WAKING, QR_MIC_PREROLL, QR_MIC_EXPIRED,
    QR_MIC_HANDOFF // Cancellation complete, deciding whether to play the local cue.
} qr_mic_mode_t;

typedef struct {
    qr_mic_mode_t mode;
    uint32_t epoch;
    int64_t listen_since;
    bool tool_pending; // No mic capture between playback drain and tool dispatch.
    int64_t stop_us;
    int64_t release_us;
    int64_t voiced_us;
    bool continuing;
    bool natural;
    bool cue_sent;
    bool local_cue; // Cached wake and its echo tail, including pre-authentication.
} qr_mic_gate_t;

void qr_mic_switch(qr_mic_gate_t *gate, qr_mic_mode_t mode, qr_pcm_ring_t *uplink);
bool qr_mic_release(qr_mic_gate_t *gate, bool queued, bool in_flight, bool pa_tail,
                    int64_t echo_until, int64_t now);
bool qr_mic_can_send(const qr_mic_gate_t *gate, uint32_t epoch);
bool qr_mic_accept_vad(const qr_mic_gate_t *gate, int64_t arrival);
bool qr_mic_connecting(const qr_mic_gate_t *gate);
void qr_mic_abort_preroll(qr_mic_gate_t *gate, qr_pcm_ring_t *uplink);
// Include any partial frame in incoming. Never drop only the first word on overflow.
bool qr_mic_preroll(qr_mic_gate_t *gate, qr_pcm_ring_t *uplink, size_t incoming, int64_t now);
// Only on session.updated. False requires a fresh HOLD and RX drain.
bool qr_mic_promote(qr_mic_gate_t *gate, qr_pcm_ring_t *uplink, int64_t now);
// One post-hit capture epoch spans STOPPED, CANCELLING and HANDOFF.
typedef enum { QR_HANDOFF_WAIT, QR_HANDOFF_SPEECH, QR_HANDOFF_CUE, QR_HANDOFF_ABORT } qr_handoff_t;
bool qr_mic_interrupting(const qr_mic_gate_t *gate);
// Preserve only the confirmed candidate and invalidate every old TX batch.
void qr_mic_take_turn(qr_mic_gate_t *gate, int64_t now, int64_t echo_until);
bool qr_mic_stage_interrupt(qr_mic_gate_t *gate, qr_pcm_ring_t *uplink, const int16_t *pcm,
                            size_t n, int64_t now, int64_t echo_until);
qr_handoff_t qr_mic_handoff(qr_mic_gate_t *gate, qr_pcm_ring_t *uplink, int64_t now);
// Zero cue time retains the full guard for answers, aborted output and unknown timing.
int64_t qr_mic_echo_until(int64_t pa_off_us, int64_t last_cue_us, unsigned reference_ms);

// One post-hit decision, independent of PCM expiration during a slow handshake.
typedef struct {
    bool active;
    bool voiced;
    bool continuing;
    unsigned quiet_frames;
    int64_t local_hit_us; // Only the initial uninterrupted offline wake may start a cached cue early.
} qr_wake_probe_t;

// A fresh HOLD after failed promotion has no PCM backing the old decision.
// Never arm an inactive probe on a retry.
static inline void qr_wake_probe_restart(qr_wake_probe_t *probe)
{
    if (probe->active) *probe = (qr_wake_probe_t){.active = true};
}

void qr_wake_probe_frame(qr_wake_probe_t *probe, const int16_t *pcm, size_t n);

enum {
    QR_WAKE_FRAME_US = 32000,
    QR_WAKE_QUIET_FRAMES = 8,
    QR_WAKE_WINDOW_US = QR_WAKE_QUIET_FRAMES * QR_WAKE_FRAME_US,
    QR_WAKE_LOCAL_FRAMES = 4,
    QR_WAKE_FRAMES = 128,
};

// Called only on complete, post-drain frames. Allow one DMA block of
// scheduling jitter around 32 ms. A stalled first capture, a burst from
// backlog or even one possible onset forfeits the shortcut for this wake.
static inline void qr_wake_probe_timing(qr_wake_probe_t *probe, int64_t previous, int64_t now)
{
    if (!probe->local_hit_us) return;
    bool gap = previous ? now - previous < QR_WAKE_FRAME_US / 2 || now - previous > QR_WAKE_FRAME_US * 3 / 2 :
                          now - probe->local_hit_us > QR_WAKE_WINDOW_US - QR_WAKE_FRAME_US;
    if (probe->voiced || now <= probe->local_hit_us || gap) {
        probe->local_hit_us = 0;
    }
}

// Exactly one owner may consume the probe. A local reply suppresses audible
// cloud playback even if the connection opens during playback. Only a new
// capture can use the shorter path. Cache preparation alone passes zero.
static inline bool qr_wake_probe_claim_local(qr_wake_probe_t *probe, int64_t captured_us)
{
    bool early = probe->local_hit_us > 0 && captured_us >= probe->local_hit_us &&
                 captured_us - probe->local_hit_us >= QR_WAKE_WINDOW_US && probe->quiet_frames >= QR_WAKE_LOCAL_FRAMES;
    if (!probe->active || probe->continuing || probe->voiced ||
        (!early && probe->quiet_frames < QR_WAKE_QUIET_FRAMES)) return false;
    probe->active = false;
    return true;
}

// The epoch invalidates inference already in progress at an audio discontinuity.
typedef struct {
    qr_pcm_ring_t ring;
    uint32_t epoch;
    bool armed;
    bool pending;
} qr_wake_queue_t;

void qr_wake_reset(qr_wake_queue_t *q, bool armed);
void qr_wake_push(qr_wake_queue_t *q, const int16_t *stereo, size_t frames);
void qr_wake_push_mono(qr_wake_queue_t *q, const int16_t *mono, size_t frames);
bool qr_wake_latch(qr_wake_queue_t *q, uint32_t epoch);

enum { QR_CUE_SAMPLES = 16000 * 80 / 1000 };
void qr_ready_cue(int16_t *mono, size_t count, size_t offset);

// Capacity and every push/pop must be in whole frames. Returns false on invalid alignment.
bool qr_frame_push(qr_pcm_ring_t *ring, const int16_t *frame, size_t n, uint32_t *dropped);

enum {
    QR_CLOUD_RATE = 24000,
    QR_NATIVE_RATE = 16000,
    QR_BLOCK_MS = 16,
    QR_NATIVE_BLOCK = QR_NATIVE_RATE * QR_BLOCK_MS / 1000,
    QR_CLOUD_BLOCK = QR_CLOUD_RATE * QR_BLOCK_MS / 1000,
    QR_UPLINK_FRAMES = 40, // 1280 ms, drop the oldest frame on longer stalls.
    QR_PLAYBACK_SECONDS = 16,
    // Base startup and first restart. Finished replies bypass both gates.
    QR_PREBUFFER_SAMPLES = QR_CLOUD_RATE * 1280 / 1000,
    QR_REBUFFER_SAMPLES = QR_CLOUD_RATE * 2160 / 1000,
};

typedef struct {
    uint32_t underflows;
    uint32_t stall_ms;
    uint32_t worst_stall_ms;
} qr_jitter_stats_t;

typedef struct {
    qr_pcm_ring_t ring;
    size_t prebuffer;
    size_t block;
    size_t rebuffer;
    size_t drain; // Already completed audio preceding a new response.
    int64_t startup_us; // First PCM packet of the current response.
    int64_t cadence_us; // Last regular packet (zero disqualifies), then previous tick during a hold.
    int64_t hold_us;
    size_t first_samples;
    uint8_t stalls;
    bool greeting; // Wake-only first startup, consumed at first playback.
    bool draining;
    bool playing;
    bool finished;
    uint32_t wait_blocks;
    uint32_t underflows;
    uint32_t stall_ms;
    uint32_t worst_stall_ms;
} qr_jitter_t;

// Configure a fresh session, preserving storage. Reject unsupported sample rates.
bool qr_jitter_configure(qr_jitter_t *jitter, unsigned output_hz);
// Pass monotonic microseconds for the initial rate estimate. Nonpositive means unavailable.
bool qr_jitter_push(qr_jitter_t *jitter, const int16_t *pcm, size_t n, int64_t now_us);
// Snapshot before pull. Only use for a nonempty successful first I2S write.
int64_t qr_jitter_origin(const qr_jitter_t *jitter);
size_t qr_jitter_pull(qr_jitter_t *jitter, int16_t *pcm, size_t n, bool *end, int64_t now_us);
void qr_jitter_reset(qr_jitter_t *jitter);
// Consume once at a turn boundary. Resetting playback alone preserves the totals.
qr_jitter_stats_t qr_jitter_take_stats(qr_jitter_t *jitter);

enum { QR_FIR_TAPS = 31 };
typedef struct {
    int16_t history[QR_FIR_TAPS];
    unsigned phase;
} qr_resampler_t;

// Output space must hold ceil(2*n/3) samples. The filter retains history across chunks.
size_t qr_resample_24_to_16(qr_resampler_t *state, const int16_t *src, size_t n, int16_t *dst,
                            unsigned gain_percent);

// Normalized biquads at 16 kHz. Each row is b0, b1, b2, a1, a2 (a0 = 1).
typedef struct {
    const char *voice;
    float sos[5][5];
} qr_voice_profile_t;

typedef struct {
    float delay[5][2];
} qr_voice_state_t;

// NULL selects bit-exact bypass. State belongs to a single playback stream.
#ifndef ESP_PLATFORM
const qr_voice_profile_t *qr_voice_select(const char *voice);
#endif
void qr_voice_reset(qr_voice_state_t *state);
void qr_voice_filter(const qr_voice_profile_t *profile, qr_voice_state_t *state, int16_t *mono, size_t samples);

typedef struct {
    qr_resampler_t filter;
    qr_voice_state_t eq;
    bool flush;
    bool active;
} qr_playback_dsp_t;

// src is a writable 16 ms staging block, dst holds QR_NATIVE_BLOCK samples.
void qr_render_block(qr_playback_dsp_t *state, const qr_voice_profile_t *profile, int16_t *src, size_t block,
                     size_t count, bool end, int16_t *dst, unsigned gain_percent);

// Write delayed reference into the right slot, leaving ES8311 microphone samples in the left.
void qr_ref_read(qr_pcm_ring_t *ref, int16_t *mr, size_t frames);
void qr_ref_write(qr_pcm_ring_t *ref, const int16_t *played, size_t n, size_t max_backlog);
bool qr_above_threshold(const int16_t *pcm, size_t n, unsigned threshold);

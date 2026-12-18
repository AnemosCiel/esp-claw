// SPDX-License-Identifier: Apache-2.0
#include "qr_audio_dsp.h"

#include <limits.h>
#include <string.h>

#ifndef ESP_PLATFORM
// Archived profiles are only used by offline DSP tests.
#include "qr_daniya_profile.h"

const qr_voice_profile_t *qr_voice_select(const char *voice)
{
    if (voice && *voice) {
        for (size_t i = 0; i < sizeof(qr_daniya_profiles) / sizeof(qr_daniya_profiles[0]); ++i) {
            if (strcmp(voice, qr_daniya_profiles[i].voice) == 0) {
                return &qr_daniya_profiles[i];
            }
        }
    }
    return NULL;
}
#endif

void qr_voice_reset(qr_voice_state_t *state)
{
    memset(state, 0, sizeof(*state));
}

void qr_voice_filter(const qr_voice_profile_t *profile, qr_voice_state_t *state, int16_t *mono, size_t samples)
{
    if (!profile) {
        return;
    }
    for (size_t i = 0; i < samples; ++i) {
        float x = mono[i];
        // Transposed direct form II. Keep intermediate peaks in floating point.
        for (size_t k = 0; k < sizeof(profile->sos) / sizeof(profile->sos[0]); ++k) {
            const float *b = profile->sos[k];
            float *delay = state->delay[k];
            float y = b[0] * x + delay[0];
            delay[0] = b[1] * x - b[3] * y + delay[1];
            delay[1] = b[2] * x - b[4] * y;
            x = y;
        }
        if (x >= INT16_MAX) {
            mono[i] = INT16_MAX;
        } else if (x <= INT16_MIN) {
            mono[i] = INT16_MIN;
        } else {
            mono[i] = (int16_t)(x + (x < 0 ? -0.5f : 0.5f));
        }
    }
}

bool qr_health_update(qr_audio_health_t *health, qr_health_path_t path, bool success)
{
    const unsigned bit = 1u << path;
    const bool faulted = (atomic_load(&health->faults) & bit) != 0;
    // Count only consecutive results opposite to the current state. A long outage
    // never grows the counter beyond the transition threshold.
    if (success != faulted) {
        health->streak[path] = 0;
        return false;
    }
    if (++health->streak[path] < (faulted ? 8 : 3)) {
        return false;
    }
    health->streak[path] = 0;
    if (faulted) {
        atomic_fetch_and(&health->faults, ~bit);
    } else {
        atomic_fetch_or(&health->faults, bit);
    }
    return true;
}

void qr_pcm_clear(qr_pcm_ring_t *ring)
{
    ring->head = 0;
    ring->count = 0;
}

void qr_mic_switch(qr_mic_gate_t *gate, qr_mic_mode_t mode, qr_pcm_ring_t *uplink)
{
    *gate = (qr_mic_gate_t){.epoch = gate->epoch + 1, .mode = mode};
    qr_pcm_clear(uplink);
}

bool qr_mic_release(qr_mic_gate_t *gate, bool queued, bool in_flight, bool pa_tail,
                    int64_t echo_until, int64_t now)
{
    if ((gate->mode != QR_MIC_DRAIN && gate->mode != QR_MIC_HOLD && gate->mode != QR_MIC_WAKING) ||
        queued || in_flight || pa_tail || now < echo_until) {
        return false;
    }
    // A read that started under protection may complete after this transition.
    // Confirmed near speech spans the muted tail. Keep its partial frame,
    // but invalidate unconfirmed capture as for every other protected cue.
    if (!gate->local_cue || !gate->continuing) ++gate->epoch;
    gate->local_cue = false;
    gate->continuing = false;
    gate->mode = gate->mode == QR_MIC_WAKING ? QR_MIC_PREROLL : QR_MIC_LISTEN;
    gate->listen_since = now;
    return true;
}

bool qr_mic_can_send(const qr_mic_gate_t *gate, uint32_t epoch)
{
    return gate->mode == QR_MIC_LISTEN && !gate->tool_pending && gate->epoch == epoch;
}

bool qr_mic_accept_vad(const qr_mic_gate_t *gate, int64_t arrival)
{
    return gate->mode == QR_MIC_LISTEN && !gate->tool_pending && arrival >= gate->listen_since;
}

bool qr_mic_connecting(const qr_mic_gate_t *gate)
{
    return gate->mode == QR_MIC_WAKING || gate->mode == QR_MIC_PREROLL || gate->mode == QR_MIC_EXPIRED;
}

void qr_mic_abort_preroll(qr_mic_gate_t *gate, qr_pcm_ring_t *uplink)
{
    if (gate->mode == QR_MIC_WAKING || gate->mode == QR_MIC_PREROLL) {
        // Invalidate AEC work and the capture worker's partial frame as well.
        qr_mic_switch(gate, QR_MIC_EXPIRED, uplink);
    } else if (qr_mic_interrupting(gate) && gate->stop_us) {
        // Preserve the cancellation request even on a discontinuity.
        qr_mic_switch(gate, gate->mode, uplink);
    }
}

bool qr_mic_preroll(qr_mic_gate_t *gate, qr_pcm_ring_t *uplink, size_t incoming, int64_t now)
{
    if (gate->mode != QR_MIC_PREROLL) {
        return false;
    }
    // Wall time is independent of how many frames arrived (e.g. a blocked AEC).
    if (gate->tool_pending || gate->listen_since <= 0 || now < gate->listen_since ||
        now - gate->listen_since >= QR_WAKE_FRAMES * 32000 ||
        incoming > uplink->capacity - uplink->count) {
        qr_mic_abort_preroll(gate, uplink);
        return false;
    }
    return true;
}

bool qr_mic_promote(qr_mic_gate_t *gate, qr_pcm_ring_t *uplink, int64_t now)
{
    if (gate->mode == QR_MIC_WAKING) {
        gate->mode = QR_MIC_HOLD; // Keep the DMA drain and echo guard in progress.
        return true;
    }
    if (!qr_mic_preroll(gate, uplink, 0, now)) {
        return false;
    }
    // Same connection and capture epoch. Only VAD arriving after authentication counts.
    gate->mode = QR_MIC_LISTEN;
    gate->listen_since = now;
    return true;
}

int64_t qr_mic_echo_until(int64_t pa_off_us, int64_t last_cue_us, unsigned reference_ms)
{
    // The cue reference starts advancing at the final write, concurrently with
    // the PA drain. Always keep the full acoustic hold *after* both have passed.
    enum { ECHO_HOLD_US = 160000 };
    const int64_t delay = (int64_t)reference_ms * 1000;
    const int64_t overlap = last_cue_us > 0 && last_cue_us <= pa_off_us ? pa_off_us - last_cue_us : 0;
    const int64_t guard = ECHO_HOLD_US + (delay > overlap ? delay - overlap : 0);
    return pa_off_us > INT64_MAX - guard ? INT64_MAX : pa_off_us + guard;
}

void qr_wake_reset(qr_wake_queue_t *q, bool armed)
{
    qr_pcm_clear(&q->ring);
    ++q->epoch;
    q->armed = armed;
    q->pending = false;
}

static void wake_push(qr_wake_queue_t *q, const int16_t *pcm, size_t frames, size_t stride)
{
    if (!q->armed || !frames) {
        return;
    }
    qr_pcm_ring_t *r = &q->ring;
    if (frames > r->capacity - r->count) {
        // Never splice a stale syllable onto new speech if inference falls behind.
        qr_wake_reset(q, true);
        if (frames > r->capacity) {
            return;
        }
    }
    size_t dst = (r->head + r->count) % r->capacity;
    for (size_t i = 0; i < frames; ++i) {
        r->pcm[dst] = pcm[stride * i];
        if (++dst == r->capacity) {
            dst = 0;
        }
    }
    r->count += frames;
}

void qr_wake_push(qr_wake_queue_t *q, const int16_t *stereo, size_t frames)
{
    wake_push(q, stereo, frames, 2);
}

void qr_wake_push_mono(qr_wake_queue_t *q, const int16_t *mono, size_t frames)
{
    wake_push(q, mono, frames, 1);
}

bool qr_wake_latch(qr_wake_queue_t *q, uint32_t epoch)
{
    if (!q->armed || epoch != q->epoch) {
        return false;
    }
    qr_wake_reset(q, false);
    q->pending = true;
    return true;
}

void qr_ready_cue(int16_t *mono, size_t count, size_t offset)
{
    // 1 kHz, -30 dBFS peak, 16 ms ramps at both edges to avoid a click.
    static const int16_t cycle[] = {0, 392, 724, 946, 1024, 946, 724, 392,
                                    0, -392, -724, -946, -1024, -946, -724, -392};
    for (size_t i = 0; i < count; ++i) {
        if (offset >= QR_CUE_SAMPLES) {
            mono[i] = 0;
            continue;
        }
        unsigned edge = offset < QR_CUE_SAMPLES / 2 ? offset : QR_CUE_SAMPLES - 1 - offset;
        int level = edge < 256 ? (int)edge : 256;
        mono[i] = cycle[offset % 16] * level / 256;
        ++offset;
    }
}

static void discard(qr_pcm_ring_t *ring, size_t n)
{
    ring->head = (ring->head + n) % ring->capacity;
    ring->count -= n;
}

bool qr_pcm_write(qr_pcm_ring_t *ring, const int16_t *src, size_t n)
{
    if (!src || !n || n > ring->capacity - ring->count) {
        return false;
    }
    size_t offset = (ring->head + ring->count) % ring->capacity;
    size_t first = ring->capacity - offset;
    if (first > n) {
        first = n;
    }
    memcpy(ring->pcm + offset, src, first * sizeof(*src));
    memcpy(ring->pcm, src + first, (n - first) * sizeof(*src));
    ring->count += n;
    return true;
}

size_t qr_pcm_read(qr_pcm_ring_t *ring, int16_t *dst, size_t n)
{
    if (n > ring->count) {
        n = ring->count;
    }
    if (!n || !dst) {
        return 0;
    }
    size_t first = ring->capacity - ring->head;
    if (first > n) {
        first = n;
    }
    memcpy(dst, ring->pcm + ring->head, first * sizeof(*dst));
    memcpy(dst + first, ring->pcm, (n - first) * sizeof(*dst));
    discard(ring, n);
    return n;
}

bool qr_frame_push(qr_pcm_ring_t *ring, const int16_t *frame, size_t n, uint32_t *dropped)
{
    if (!frame || !n || !ring->capacity || ring->capacity % n || ring->count % n) {
        return false;
    }
    if (ring->count == ring->capacity) {
        discard(ring, n);
        if (*dropped < UINT32_MAX) {
            ++*dropped;
        }
    }
    return qr_pcm_write(ring, frame, n);
}

qr_jitter_stats_t qr_jitter_take_stats(qr_jitter_t *jitter)
{
    qr_jitter_stats_t stats = {
        .underflows = jitter->underflows,
        .stall_ms = jitter->stall_ms,
        .worst_stall_ms = jitter->worst_stall_ms,
    };
    jitter->underflows = 0;
    jitter->stall_ms = 0;
    jitter->worst_stall_ms = 0;
    return stats;
}

bool qr_jitter_configure(qr_jitter_t *jitter, unsigned output_hz)
{
    if (output_hz != QR_NATIVE_RATE && output_hz != QR_CLOUD_RATE) {
        return false;
    }
    qr_jitter_reset(jitter);
    qr_jitter_take_stats(jitter);
    jitter->block = output_hz * QR_BLOCK_MS / 1000;
    jitter->prebuffer = jitter->block * (QR_PREBUFFER_SAMPLES / QR_CLOUD_BLOCK);
    jitter->rebuffer = jitter->block * (QR_REBUFFER_SAMPLES / QR_CLOUD_BLOCK);
    return true;
}

bool qr_jitter_push(qr_jitter_t *jitter, const int16_t *pcm, size_t n, int64_t now_us)
{
    if (!qr_pcm_write(&jitter->ring, pcm, n)) {
        return false;
    }
    if (jitter->finished || (!jitter->playing && !jitter->stalls && jitter->ring.count == n)) {
        jitter->startup_us = now_us;
        jitter->cadence_us = now_us > 0 ? now_us : 0;
        jitter->first_samples = n;
        jitter->hold_us = 0;
    } else if (!jitter->playing && !jitter->stalls && !jitter->hold_us && jitter->cadence_us) {
        // A burst of backlogged packets or any long gap disqualifies this entire startup.
        int64_t gap = now_us > jitter->cadence_us ? now_us - jitter->cadence_us : 0;
        jitter->cadence_us = gap >= 32000 && gap <= 256000 ? now_us : 0;
    }
    if (jitter->finished) {
        // A tool follow-up can arrive before the previous tail has reached the DAC.
        // Drain that prefix independently, then apply a fresh startup gate.
        jitter->drain = jitter->ring.count - n;
        jitter->greeting = false;
        jitter->draining = jitter->playing || jitter->drain;
        jitter->playing = false;
        jitter->stalls = 0;
        jitter->wait_blocks = 0;
        jitter->finished = false;
    }
    return true;
}

int64_t qr_jitter_origin(const qr_jitter_t *jitter)
{
    return jitter->playing || jitter->stalls || jitter->draining || jitter->startup_us <= 0 ?
           0 : jitter->startup_us;
}

void qr_jitter_reset(qr_jitter_t *jitter)
{
    qr_pcm_clear(&jitter->ring);
    jitter->startup_us = 0;
    jitter->cadence_us = 0;
    jitter->first_samples = 0;
    jitter->hold_us = 0;
    jitter->drain = 0;
    jitter->greeting = false;
    jitter->draining = false;
    jitter->stalls = 0;
    jitter->wait_blocks = 0;
    jitter->playing = false;
    jitter->finished = false;
}

// Count the first missed DMA tick and every subsequent recovery tick, including
// waits beyond the point where the recovery gate returns to its normal target.
static void wait_for_audio(qr_jitter_t *jitter)
{
    if (jitter->wait_blocks < UINT32_MAX / QR_BLOCK_MS) {
        ++jitter->wait_blocks;
    }
    if (jitter->stall_ms <= UINT32_MAX - QR_BLOCK_MS) {
        jitter->stall_ms += QR_BLOCK_MS;
    }
    uint32_t elapsed = jitter->wait_blocks * QR_BLOCK_MS;
    if (elapsed > jitter->worst_stall_ms) {
        jitter->worst_stall_ms = elapsed;
    }
}

// Called only at the initial gate. Ignore the first packet, which arrived
// before the measurement interval. A completed reply never waits here.
static bool hold_slow_start(qr_jitter_t *jitter, int64_t now_us)
{
    enum {
        TARGET = QR_CLOUD_RATE * 1600 / 1000,
        MIN_RATE = QR_CLOUD_RATE * 82 / 100,
        LIMIT_US = 480000,
    };
    if (jitter->block != QR_CLOUD_BLOCK || jitter->ring.capacity < TARGET ||
        jitter->ring.count >= TARGET || jitter->first_samples >= jitter->prebuffer ||
        jitter->startup_us <= 0 || now_us <= (jitter->hold_us ? jitter->cadence_us : jitter->startup_us)) {
        return false;
    }
    if (!jitter->hold_us) {
        // Dividing the bounded sample count avoids multiplying a long elapsed time.
        int64_t samples = jitter->ring.count - jitter->first_samples;
        if (now_us - jitter->startup_us <= samples * 1000000 / MIN_RATE) {
            return false;
        }
        jitter->hold_us = now_us;
    }
    // A stopped or reversed clock releases the hold on the next tick.
    jitter->cadence_us = now_us;
    return now_us - jitter->hold_us < LIMIT_US;
}

// Normal speech covers the historical 1072 ms gap. A wake-only greeting
// may start on the first spaced continuation. Both require >1.25x real-time
// PCM after the first packet. Never accelerate recovery or an invalid clock.
static bool steady_start(const qr_jitter_t *jitter, int64_t now_us)
{
    const size_t target_ms = jitter->greeting ? 320 : 1120;
    const int64_t span_us = jitter->greeting ? 32000 : 288000;
    if ((jitter->block != QR_NATIVE_BLOCK && jitter->block != QR_CLOUD_BLOCK) ||
        jitter->ring.count < jitter->block * (target_ms / QR_BLOCK_MS) ||
        jitter->stalls || jitter->hold_us || !jitter->cadence_us || jitter->startup_us <= 0 ||
        now_us < jitter->cadence_us || now_us - jitter->cadence_us > 32000 ||
        jitter->cadence_us - jitter->startup_us < span_us) {
        return false;
    }
    int64_t samples = jitter->ring.count - jitter->first_samples;
    return now_us - jitter->startup_us < samples * (QR_BLOCK_MS * 1000 * 4 / 5) / (int64_t)jitter->block;
}

size_t qr_jitter_pull(qr_jitter_t *jitter, int16_t *pcm, size_t n, bool *end, int64_t now_us)
{
    enum {
        BURST_WINDOW = 512 / QR_BLOCK_MS,
        BURST_TARGET = 1600 / QR_BLOCK_MS,
        RECOVERY_LIMIT = 2240 / QR_BLOCK_MS,
    };
    *end = false;
    if (jitter->draining) {
        size_t got = qr_pcm_read(&jitter->ring, pcm, n < jitter->drain ? n : jitter->drain);
        jitter->drain -= got;
        *end = !jitter->drain;
        jitter->draining = !*end;
        return got;
    }
    size_t target = jitter->prebuffer;
    if (jitter->stalls >= 2 && jitter->rebuffer > target && jitter->rebuffer <= jitter->ring.capacity) {
        target = jitter->rebuffer;
        // Only on repeated starvation: a fast burst can restart within 512 ms.
        // After 2240 ms return to the normal gate, never start on an empty queue.
        if (jitter->block && jitter->wait_blocks <= BURST_WINDOW) {
            target = jitter->block * BURST_TARGET;
        } else if (jitter->block && jitter->wait_blocks >= RECOVERY_LIMIT) {
            target = jitter->prebuffer;
        }
    }
    if (!jitter->playing && !jitter->finished && jitter->ring.count < target && !steady_start(jitter, now_us)) {
        if (jitter->stalls) {
            wait_for_audio(jitter);
        }
        return 0;
    }
    if (!jitter->playing && !jitter->finished && !jitter->stalls && hold_slow_start(jitter, now_us)) {
        return 0;
    }
    if (!jitter->finished && jitter->ring.count < n) {
        // Retain a partial block and resume only after another prebuffer.
        if (jitter->playing) {
            if (jitter->underflows < UINT32_MAX) {
                ++jitter->underflows;
            }
            wait_for_audio(jitter);
            if (jitter->stalls < 2) {
                ++jitter->stalls;
            }
        }
        jitter->playing = false;
        return 0;
    }
    jitter->greeting = false;
    jitter->playing = true;
    jitter->wait_blocks = 0;
    size_t got = qr_pcm_read(&jitter->ring, pcm, n);
    if (jitter->finished && !jitter->ring.count) {
        *end = true;
        qr_jitter_reset(jitter);
    }
    return got;
}

// Two fractional phases of a 6.8 kHz Blackman-windowed sinc, Q15, normalized to unit DC gain.
// Input times 3k and 3k+1.5 are evaluated at indices 3k and 3k+2 with 15 samples of group delay.
// The largest absolute row sum (54640) times 32768, including rounding, fits in int32_t.
static const int16_t s_taps[2][QR_FIR_TAPS] = {
    {0, -1, -12, 21, 49, -117, -72, 375, -61, -843, 657, 1446, -2389, -1973, 10020, 18568,
     10020, -1973, -2389, 1446, 657, -843, -61, 375, -72, -117, 49, 21, -12, -1, 0},
    {0, 2, -12, -9, 70, -20, -207, 194, 389, -689, -430, 1716, -133, -3766, 3114, 16287,
     15994, 2950, -3438, -117, 1449, -348, -533, 286, 135, -134, -12, 37, -4, -3, 0},
};

size_t qr_resample_24_to_16(qr_resampler_t *state, const int16_t *src, size_t n, int16_t *dst,
                            unsigned gain_percent)
{
    if (gain_percent > 100) {
        return 0;
    }
    size_t written = 0;
    for (size_t i = 0; i < n; ++i) {
        memmove(state->history + 1, state->history, (QR_FIR_TAPS - 1) * sizeof(int16_t));
        state->history[0] = (int32_t)src[i] * (int32_t)gain_percent / 100;
        if (state->phase != 1) {
            const int16_t *coeff = s_taps[state->phase == 2];
            int32_t sum = 0;
            for (size_t k = 0; k < QR_FIR_TAPS; ++k) {
                sum += (int32_t)state->history[k] * coeff[k];
            }
            int32_t out = (sum + (sum < 0 ? -16384 : 16384)) / 32768;
            dst[written++] = out > INT16_MAX ? INT16_MAX : (out < INT16_MIN ? INT16_MIN : out);
        }
        state->phase = (state->phase + 1) % 3;
    }
    return written;
}

void qr_render_block(qr_playback_dsp_t *state, const qr_voice_profile_t *profile, int16_t *src, size_t block,
                     size_t count, bool end, int16_t *dst, unsigned gain_percent)
{
    if ((block != QR_NATIVE_BLOCK && block != QR_CLOUD_BLOCK) || count > block || gain_percent > 100) {
        memset(dst, 0, QR_NATIVE_BLOCK * sizeof(*dst));
        *state = (qr_playback_dsp_t){0};
        return;
    }
    memset(src + count, 0, (block - count) * sizeof(*src));
    if (block == QR_CLOUD_BLOCK) {
        qr_resample_24_to_16(&state->filter, src, block, dst, gain_percent);
    } else {
        for (size_t i = 0; i < block; ++i) {
            dst[i] = (int32_t)src[i] * (int32_t)gain_percent / 100;
        }
    }
    qr_voice_filter(profile, &state->eq, dst, QR_NATIVE_BLOCK);
    state->flush = end && count && (profile || (block == QR_CLOUD_BLOCK && block - count < QR_FIR_TAPS));
    state->active = count && !end;
    if (profile && !state->flush && !state->active) {
        qr_voice_reset(&state->eq);
    }
}

void qr_ref_read(qr_pcm_ring_t *ref, int16_t *mr, size_t frames)
{
    for (size_t i = 0; i < frames; ++i) {
        mr[2 * i + 1] = ref->count ? ref->pcm[ref->head] : 0;
        if (ref->count) {
            discard(ref, 1);
        }
    }
}

void qr_ref_write(qr_pcm_ring_t *ref, const int16_t *played, size_t n, size_t max_backlog)
{
    if (max_backlog > ref->capacity) {
        max_backlog = ref->capacity;
    }
    if (!n || n > max_backlog) {
        return;
    }
    if (ref->count > max_backlog - n) {
        // Recover from an RX scheduling stall without adding permanent echo delay.
        discard(ref, ref->count - (max_backlog - n));
    }
    qr_pcm_write(ref, played, n);
}

bool qr_above_threshold(const int16_t *pcm, size_t n, unsigned threshold)
{
    // PCM windows never exceed one second at 16 kHz.
    uint32_t sum = 0;
    for (size_t i = 0; i < n; ++i) {
        int32_t value = pcm[i];
        sum += value < 0 ? -value : value;
    }
    return n && sum >= threshold * n;
}

static bool possible_speech(const int16_t *pcm, size_t n)
{
    // S31 quiet standby measured 21-44 mean absolute PCM. Hysteresis keeps
    // tiny sign flips near zero from turning low-frequency hum into speech.
    enum { MIN_LEVEL = 96, DEAD_BAND = 48 };
    if (!qr_above_threshold(pcm, n, MIN_LEVEL)) return false;
    int side = 0;
    unsigned crossings = 0;
    for (size_t i = 0; i < n; ++i) {
        int next = pcm[i] > DEAD_BAND ? 1 : pcm[i] < -DEAD_BAND ? -1 : 0;
        if (!next) continue;
        if (side && side != next) ++crossings;
        side = next;
    }
    // Wide 32 ms voiced band. Reject mains hum, DC and high-frequency hiss.
    return crossings >= 5 && crossings <= 160;
}

void qr_wake_probe_frame(qr_wake_probe_t *probe, const int16_t *pcm, size_t n)
{
    if (!probe->active || probe->continuing) return;
    bool voiced = possible_speech(pcm, n);
    probe->continuing = voiced && probe->voiced;
    probe->voiced = voiced;
    if (voiced) {
        probe->quiet_frames = 0;
    } else if (probe->quiet_frames < QR_WAKE_QUIET_FRAMES) {
        ++probe->quiet_frames;
    }
}

bool qr_mic_interrupting(const qr_mic_gate_t *gate)
{
    return gate->mode == QR_MIC_STOPPED || gate->mode == QR_MIC_CANCELLING || gate->mode == QR_MIC_HANDOFF;
}

void qr_mic_take_turn(qr_mic_gate_t *gate, int64_t now, int64_t echo_until)
{
    // Keep MultiNet alive briefly so a late keyword can supersede the
    // general speech detector before any of the candidate reaches TX.
    int64_t grace = now + 300000;
    *gate = (qr_mic_gate_t){.mode = QR_MIC_STOPPED, .epoch = gate->epoch + 1,
                            .stop_us = now, .continuing = true, .natural = true,
                            .release_us = echo_until > grace ? echo_until : grace};
}

static bool interrupt_valid(const qr_mic_gate_t *gate, int64_t now)
{
    return gate->stop_us > 0 && now >= gate->stop_us && now - gate->stop_us < QR_UPLINK_FRAMES * 32000;
}

bool qr_mic_stage_interrupt(qr_mic_gate_t *gate, qr_pcm_ring_t *uplink, const int16_t *pcm,
                            size_t n, int64_t now, int64_t echo_until)
{
    if (!qr_mic_interrupting(gate) || gate->cue_sent) return false;
    if (!interrupt_valid(gate, now) || n != QR_NATIVE_RATE * 32 / 1000 || !qr_pcm_write(uplink, pcm, n)) {
        qr_mic_abort_preroll(gate, uplink);
        return false;
    }
    // After the RX drain a short word can finish inside the echo guard.
    // Latch two consecutive AEC frames locally, never shorten the TX guard.
    if (gate->release_us < echo_until) gate->release_us = echo_until;
    if (!gate->continuing && now - gate->stop_us <= 480000) {
        bool voiced = possible_speech(pcm, n);
        gate->continuing = voiced && gate->voiced_us && now >= gate->voiced_us &&
                           now - gate->voiced_us <= 96000;
        gate->voiced_us = voiced ? now : 0;
    }
    return true;
}

qr_handoff_t qr_mic_handoff(qr_mic_gate_t *gate, qr_pcm_ring_t *uplink, int64_t now)
{
    if (!qr_mic_interrupting(gate) || gate->cue_sent) return QR_HANDOFF_WAIT;
    bool valid = interrupt_valid(gate, now);
    if (valid && gate->continuing) {
        if (gate->mode != QR_MIC_HANDOFF || now < gate->release_us) return QR_HANDOFF_WAIT;
        // Same epoch keeps the staged onset and the capture worker's partial frame.
        gate->mode = QR_MIC_LISTEN;
        gate->natural = false;
        gate->listen_since = now;
        return QR_HANDOFF_SPEECH;
    }
    // Give a possible onset at the edge of the window one more frame.
    if (valid && now - gate->stop_us < (gate->voiced_us ? 480000 : 448000)) {
        return QR_HANDOFF_WAIT;
    }
    // A slow response.cancel must neither delay the cue nor open the mic.
    qr_mic_switch(gate, gate->mode == QR_MIC_HANDOFF ? QR_MIC_HOLD : gate->mode, uplink);
    gate->cue_sent = true;
    return valid ? QR_HANDOFF_CUE : QR_HANDOFF_ABORT;
}

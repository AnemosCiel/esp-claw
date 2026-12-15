// SPDX-License-Identifier: Apache-2.0
#include "qr_audio_dsp.h"

#include <limits.h>
#include <string.h>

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
        ++*dropped;
    }
    return qr_pcm_write(ring, frame, n);
}

bool qr_jitter_push(qr_jitter_t *jitter, const int16_t *pcm, size_t n)
{
    if (!qr_pcm_write(&jitter->ring, pcm, n)) {
        return false;
    }
    jitter->finished = false;
    return true;
}

void qr_jitter_reset(qr_jitter_t *jitter)
{
    qr_pcm_clear(&jitter->ring);
    jitter->playing = false;
    jitter->finished = false;
}

size_t qr_jitter_pull(qr_jitter_t *jitter, int16_t *pcm, size_t n, bool *end)
{
    *end = false;
    if (!jitter->playing && !jitter->finished && jitter->ring.count < jitter->prebuffer) {
        return 0;
    }
    if (!jitter->finished && jitter->ring.count < n) {
        // Retain a partial block and resume only after another prebuffer.
        if (jitter->playing) {
            ++jitter->underflows;
        }
        jitter->playing = false;
        return 0;
    }
    jitter->playing = true;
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

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    QR_MN_LISTENING, QR_MN_TIMEOUT, QR_MN_EMPTY, QR_MN_OTHER, QR_MN_MATCH,
} qr_mn_result_t;

// Owned exclusively by the inference worker. No audio or decoded text retained.
typedef struct {
    int64_t deadline_us;
    uint64_t magnitude;
    uint32_t reset_base;
    unsigned frames, samples, peak, max_frame_mean, clipped;
    unsigned timeouts, empty, other, matches;
} qr_wake_stats_t;

static inline void qr_wake_stats_begin(qr_wake_stats_t *s, int64_t now, uint32_t resets)
{
    *s = (qr_wake_stats_t){.deadline_us = now + 5000000, .reset_base = resets};
}

static inline bool qr_wake_stats_due(qr_wake_stats_t *s, bool standby, int64_t now, uint32_t resets)
{
    if (!standby) {
        s->deadline_us = 0; // Discard this window on leaving standby.
        return false;
    }
    if (!s->deadline_us) {
        qr_wake_stats_begin(s, now, resets);
    }
    return now >= s->deadline_us;
}

static inline void qr_wake_stats_feed(qr_wake_stats_t *s, const int16_t *mono, size_t count)
{
    // Each model frame contains at most 1024 samples. Widen only once per frame.
    unsigned total = 0;
    for (size_t i = 0; i < count; ++i) {
        int sample = mono[i];
        unsigned mag = (unsigned)(sample < 0 ? -sample : sample);
        if (mag > s->peak) s->peak = mag;
        s->clipped += sample == INT16_MIN || sample == INT16_MAX;
        total += mag;
    }
    unsigned mean = count ? total / (unsigned)count : 0;
    if (mean > s->max_frame_mean) s->max_frame_mean = mean;
    s->magnitude += total;
    s->samples += (unsigned)count;
    ++s->frames;
}

static inline unsigned qr_wake_stats_mean(const qr_wake_stats_t *s)
{
    return s->samples ? (unsigned)(s->magnitude / s->samples) : 0;
}

static inline void qr_wake_stats_result(qr_wake_stats_t *s, qr_mn_result_t result)
{
    switch (result) {
    case QR_MN_LISTENING: break;
    case QR_MN_TIMEOUT: ++s->timeouts; break;
    case QR_MN_EMPTY: ++s->empty; break;
    case QR_MN_OTHER: ++s->other; break;
    case QR_MN_MATCH: ++s->matches; break;
    }
}

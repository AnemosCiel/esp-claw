// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// 64 ms bins at 16 kHz. Keep the last 1.024 s (the call) out of the
// preceding 1.536 s background estimate. Never retain PCM or wait for data.
enum { QR_WAKE_BIN = 1024, QR_WAKE_RECENT = 16, QR_WAKE_HISTORY = 40 };

typedef struct {
    uint16_t mean[QR_WAKE_HISTORY];
    uint16_t samples;
    uint8_t next, count;
    uint32_t sum;
} qr_wake_filter_t;

static inline void qr_wake_filter_feed(qr_wake_filter_t *f, const int16_t *pcm, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        int32_t v = pcm[i];
        f->sum += (uint32_t)(v < 0 ? -v : v);
        if (++f->samples == QR_WAKE_BIN) {
            f->mean[f->next] = f->sum / QR_WAKE_BIN;
            f->next = (f->next + 1) % QR_WAKE_HISTORY;
            if (f->count < QR_WAKE_HISTORY) ++f->count;
            f->samples = 0;
            f->sum = 0;
        }
    }
}

typedef struct {
    unsigned background, recent, threshold_pct;
    bool accepted;
} qr_wake_decision_t;

static inline qr_wake_decision_t qr_wake_decide(const qr_wake_filter_t *f, float score)
{
    unsigned recent = 0, background = 0, active = 0, bins = 0;
    for (unsigned i = 0; i < f->count; ++i) {
        unsigned mean = f->mean[(f->next + QR_WAKE_HISTORY - 1 - i) % QR_WAKE_HISTORY];
        if (i < QR_WAKE_RECENT) {
            recent += mean;
        } else {
            background += mean;
            active += mean >= 96;
            ++bins;
        }
    }
    if (bins) background /= bins;
    if (f->count) recent /= f->count - bins;
    // MN7's reported candidate scores differ from its internal threshold.
    // Trust the winning command except for weak scores in sustained noise.
    bool sustained = bins >= 12 && active * 3 >= bins * 2 && recent * 2 < 3 * background;
    unsigned threshold = sustained ? 12 : 0;
    return (qr_wake_decision_t){background, recent, threshold,
                                score >= threshold / 100.0f && score <= 1.0f};
}

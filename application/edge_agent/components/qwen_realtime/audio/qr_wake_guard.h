// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include <stdbool.h>
#include <stdint.h>

// The Lua worker publishes a monotonic deadline. Only the wake worker owns
// the recognizer and the confirmation window.
int qr_wake_guard_set(bool strict, int minutes);

typedef struct {
    int64_t until_us, first_us;
    bool pending;
} qr_wake_guard_t;

typedef enum {
    QR_GUARD_NORMAL, QR_GUARD_FIRST, QR_GUARD_DEBOUNCE, QR_GUARD_CONFIRMED
} qr_guard_hit_t;

static inline int qr_guard_minutes(bool strict, int64_t minutes)
{
    if (!strict) return 0;
    return minutes < 5 ? 5 : minutes > 480 ? 480 : (int)minutes;
}

static inline float qr_guard_threshold(float base)
{
    float raised = base + 0.08f;
    return raised < 0.85f ? 0.85f : raised > 0.9999f ? 0.9999f : raised;
}

// Called even on quiet frames. Resetting the audio epoch only drops the
// pending hit, so an accepted conversation cannot consume the strict mode.
static inline void qr_guard_sync(qr_wake_guard_t *g, int64_t deadline, int64_t now, bool reset)
{
    if (now >= deadline) deadline = 0;
    if (reset || g->until_us != deadline || (g->pending && now - g->first_us > 6000000)) {
        g->pending = false;
    }
    g->until_us = deadline;
}

static inline qr_guard_hit_t qr_guard_hit(qr_wake_guard_t *g, int64_t now)
{
    qr_guard_sync(g, g->until_us, now, false);
    if (!g->until_us) return QR_GUARD_NORMAL;
    if (!g->pending) {
        g->pending = true;
        g->first_us = now;
        return QR_GUARD_FIRST;
    }
    if (now - g->first_us < 500000) return QR_GUARD_DEBOUNCE;
    g->pending = false;
    return QR_GUARD_CONFIRMED;
}
#endif

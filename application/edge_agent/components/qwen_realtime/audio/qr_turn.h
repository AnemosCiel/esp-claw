// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    QR_TURN_DROP,  // Discard the candidate, including this frame.
    QR_TURN_STAGE, // Keep this frame locally. No uplink yet.
    QR_TURN_TAKE,  // Include this frame and hand off once, subject to the gate epoch.
} qr_turn_result_t;

enum { QR_TURN_MAX_FRAMES = 16 };

typedef struct {
    struct qr_turn_vad *vad;
    int64_t last_us;
    int64_t start_us;
    unsigned noise;
    unsigned echo;
    unsigned quiet;
    unsigned frames;
    unsigned voiced;
    unsigned gaps;
    bool overlap;
    uint8_t reference[QR_TURN_MAX_FRAMES];
    uint8_t near_level[QR_TURN_MAX_FRAMES];
} qr_turn_t;

// Single capture owner. Reset on epoch changes, excluded cues and capture loss.
// Failure leaves the keyword detector usable and step() disabled.
bool qr_turn_init(qr_turn_t *turn);
void qr_turn_reset(qr_turn_t *turn);
void qr_turn_deinit(qr_turn_t *turn);
qr_turn_result_t qr_turn_step(qr_turn_t *turn, int16_t *clean, unsigned ref_mean,
                              bool output_active, int64_t now_us);

// Only after reset on entry to a cached wake. Date the quiet onset from
// capture, not worker scheduling, so the regular 96 ms gap check still applies.
static inline void qr_turn_seed_wake(qr_turn_t *t, unsigned quiet_frames, int64_t captured_us)
{
    if (captured_us > 0) {
        t->quiet = quiet_frames;
        t->last_us = captured_us;
    }
}

// Compare moving envelopes, allowing a one-frame acoustic delay. PCM16 means
// are scaled by 128 so n*n*255*255 fits in 32 bits and squared products in 64.
static inline bool qr_turn_echo(const qr_turn_t *t, unsigned lag)
{
    int32_t x = 0, y = 0, xx = 0, yy = 0, xy = 0, valid = 0;
    int32_t n = (int32_t)(t->frames - lag);
    for (int32_t i = 0; i < n; ++i) {
        int32_t a = t->reference[i], b = t->near_level[i + lag];
        valid += a >= 4;
        x += a;
        y += b;
        xx += a * a;
        yy += b * b;
        xy += a * b;
    }
    int64_t vx = n * xx - x * x, vy = n * yy - y * y, cov = n * xy - x * y;
    // Only veto strong positive correlation (r >= ~0.95) with enough far-end
    // energy and variation. Constant or missing references are inconclusive.
    // Keep two thirds of the 11-frame overlap window valid, including at lag 1.
    return valid >= 8 && vx >= 4 * n * n && vy >= n * n && cov > 0 &&
           10 * cov * cov >= 9 * vx * vy;
}

// One 32 ms frame. Both levels are mean absolute PCM16, not peak amplitude.
// Keep the policy independent of ESP-SR so host tests can supply speech decisions.
static inline qr_turn_result_t qr_turn_decide(qr_turn_t *t, bool speech, unsigned level,
                                              unsigned ref, bool output_active, int64_t now_us)
{
    if (now_us < t->last_us || now_us - t->last_us > 96000) {
        *t = (qr_turn_t){.vad = t->vad};
    }
    t->last_us = now_us;
    if (!t->noise) t->noise = 64;
    // A pause in the DAC stream can precede a much later acoustic tail.
    t->echo = t->echo * 3 / 4;
    if (ref > t->echo) t->echo = ref;
    bool far = output_active || t->echo >= 100;
    if (!t->frames) {
        if (!speech) {
            unsigned sample = level < 256 ? level : 256;
            t->noise = (15 * t->noise + sample + 8) / 16;
        }
        // Require a new onset. Do not accept speech already underway when
        // protection starts, or retry a failed candidate mid-utterance.
        if (!speech || level < 96) {
            if (t->quiet < 4) ++t->quiet;
            return QR_TURN_DROP;
        }
        if (t->quiet < 4) {
            t->quiet = 0;
            return QR_TURN_DROP;
        }
        t->start_us = now_us;
    }

    // A missing/delayed DAC reference during playback still requires strong
    // near speech. Once playback overlaps, keep the longer confirmation time.
    unsigned threshold = far ? 480 + t->echo / 2 : 200;
    if (threshold < 4 * t->noise) threshold = 4 * t->noise;
    if (t->voiced) threshold = threshold * 3 / 4;
    if (speech && level >= threshold) {
        ++t->voiced;
        t->gaps = 0;
    } else if (++t->gaps > 2) {
        t->quiet = t->frames = t->voiced = t->gaps = 0;
        t->overlap = false;
        return QR_TURN_DROP;
    }
    if (t->frames < QR_TURN_MAX_FRAMES) {
        t->reference[t->frames] = ref >= 32768 ? 255 : ref / 128;
        t->near_level[t->frames] = level >= 32768 ? 255 : level / 128;
    }
    ++t->frames;
    t->overlap |= far;
    unsigned needed = t->overlap ? 11 : 8;
    // Count samples as well as elapsed time. A backlog arriving in bursts
    // must not trigger a handoff or keep stale PCM indefinitely.
    int64_t elapsed = now_us - t->start_us;
    bool take = !t->gaps && t->voiced >= needed && elapsed >= (needed - 2) * 32000;
    bool expired = elapsed > 520000 || t->frames > QR_TURN_MAX_FRAMES;
    if (!expired && !take) return QR_TURN_STAGE;
    if (!expired && take && t->overlap && (qr_turn_echo(t, 0) || qr_turn_echo(t, 1))) {
        take = false; // The normal reset below requires a fresh quiet onset.
    }
    t->quiet = t->frames = t->voiced = t->gaps = 0;
    t->overlap = false;
    return take && !expired ? QR_TURN_TAKE : QR_TURN_DROP;
}

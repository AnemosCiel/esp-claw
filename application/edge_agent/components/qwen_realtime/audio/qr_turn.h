// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    QR_TURN_DROP,  // Discard the candidate, including this frame.
    QR_TURN_STAGE, // Keep this frame locally. No uplink yet.
    QR_TURN_TAKE,  // Include this frame and hand off once, subject to the gate epoch.
} qr_turn_result_t;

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
} qr_turn_t;

// Single capture owner. Reset on epoch changes, excluded cues and capture loss.
// Failure leaves the keyword detector usable and step() disabled.
bool qr_turn_init(qr_turn_t *turn);
void qr_turn_reset(qr_turn_t *turn);
void qr_turn_deinit(qr_turn_t *turn);
qr_turn_result_t qr_turn_step(qr_turn_t *turn, int16_t *clean, unsigned ref_mean,
                              bool output_active, int64_t now_us);

// One 32 ms frame. Both levels are mean absolute PCM16, not peak amplitude.
// Keep the policy independent of ESP-SR so host tests can supply speech decisions.
static inline qr_turn_result_t qr_turn_decide(qr_turn_t *t, bool speech, unsigned level,
                                              unsigned ref, bool output_active, int64_t now_us)
{
    if (now_us < t->last_us || now_us - t->last_us > 96000) {
        *t = (qr_turn_t){.vad = t->vad};
    }
    t->last_us = now_us;
    if (!t->noise) t->noise = 40; // S31 quiet mic typically measures 21-44.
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
    unsigned threshold = far ? 480 + t->echo / 3 : 180;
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
    ++t->frames;
    t->overlap |= far;
    unsigned needed = t->overlap ? 18 : 11;
    // Count samples as well as elapsed time. A backlog arriving in bursts
    // must not trigger a handoff or keep stale PCM indefinitely.
    int64_t elapsed = now_us - t->start_us;
    bool take = !t->gaps && t->voiced >= needed && elapsed >= (needed - 2) * 32000;
    bool expired = elapsed > 700000 || t->frames > 22;
    if (!expired && !take) return QR_TURN_STAGE;
    t->quiet = t->frames = t->voiced = t->gaps = 0;
    t->overlap = false;
    return take && !expired ? QR_TURN_TAKE : QR_TURN_DROP;
}

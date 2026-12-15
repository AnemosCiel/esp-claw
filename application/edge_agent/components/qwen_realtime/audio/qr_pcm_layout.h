// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { QR_PCM_ALIGN = 16 };

// Work in samples so callers can slice the resulting int16_t array directly.
// Keep the final byte count representable even after rounding each slice.
static inline bool qr_pcm_layout(const size_t *samples, size_t count, size_t *offsets, size_t *bytes)
{
    const size_t mask = QR_PCM_ALIGN / sizeof(int16_t) - 1;
    const size_t limit = SIZE_MAX / sizeof(int16_t);
    size_t total = 0;
    if (!samples || !count || !offsets || !bytes) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!samples[i] || samples[i] > limit - total) {
            return false;
        }
        offsets[i] = total;
        total += samples[i];
        if (total > limit - mask) {
            return false;
        }
        total = (total + mask) & ~mask;
    }
    *bytes = total * sizeof(int16_t);
    return true;
}

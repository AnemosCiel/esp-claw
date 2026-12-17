// SPDX-License-Identifier: Apache-2.0
#include "qr_wake_input.h"

// Offline Huihui “大小姐” from scripts/generate_wake_probe.ps1, samples
// [1152, 14464) of qr_probe_wake.pcm. No microphone or speaker involved.
extern const int16_t wake_start[] asm("_binary_qr_wake_input_pcm_start");
extern const int16_t wake_end[] asm("_binary_qr_wake_input_pcm_end");

const int16_t *qr_wake_input(size_t *samples)
{
    if (!samples) return NULL;
    *samples = wake_end - wake_start;
    // Only this 16 kHz clip has verified quiet margins outside [48, 800) ms.
    enum { CLIP_SAMPLES = 13312, FIRST = 48 * 16, END = 800 * 16 };
    if (*samples == CLIP_SAMPLES) {
        *samples = END - FIRST;
        return wake_start + FIRST;
    }
    return wake_start;
}

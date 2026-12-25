// SPDX-License-Identifier: Apache-2.0
#include "qr_wake_input.h"

// Offline Zira "Sophia", trimmed to [1280, 11520) at 16 kHz before embedding.
extern const int16_t wake_start[] asm("_binary_qr_wake_s31_pcm_start");
extern const int16_t wake_end[] asm("_binary_qr_wake_s31_pcm_end");

const int16_t *qr_wake_input(size_t *samples)
{
    if (!samples) return NULL;
    *samples = wake_end - wake_start;
    return wake_start;
}

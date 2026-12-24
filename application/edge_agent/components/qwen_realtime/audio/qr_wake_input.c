// SPDX-License-Identifier: Apache-2.0
#include "qr_wake_input.h"

#if defined(S31_WAVE4) && S31_WAVE4 == 1
// Offline Huihui “千问大小姐”, samples [1280, 23040) at 16 kHz. Uplink only.
extern const int16_t wake_start[] asm("_binary_qr_wake_s31_pcm_start");
extern const int16_t wake_end[] asm("_binary_qr_wake_s31_pcm_end");
#else
// Offline Huihui “大小姐”, samples [1152, 14464) of the original 16 kHz synthesis.
extern const int16_t wake_start[] asm("_binary_qr_wake_input_pcm_start");
extern const int16_t wake_end[] asm("_binary_qr_wake_input_pcm_end");
#endif

const int16_t *qr_wake_input(size_t *samples)
{
    if (!samples) return NULL;
    *samples = wake_end - wake_start;
#if !defined(S31_WAVE4) || S31_WAVE4 != 1
    // Only this 16 kHz clip has verified quiet margins outside [48, 800) ms.
    enum { CLIP_SAMPLES = 13312, FIRST = 48 * 16, END = 800 * 16 };
    if (*samples == CLIP_SAMPLES) {
        *samples = END - FIRST;
        return wake_start + FIRST;
    }
#endif
    return wake_start;
}

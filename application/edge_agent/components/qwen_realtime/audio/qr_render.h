// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include "qr_audio_dsp.h"
#include "sdkconfig.h"

typedef enum {
    QR_RENDER_WAKE_CACHE,
    QR_RENDER_INTERRUPT_ADPCM,
    QR_RENDER_FALLBACK_TONE,
    QR_RENDER_CLOUD,
    QR_RENDER_SOURCES
} qr_render_source_t;

typedef struct {
    unsigned level;
    unsigned drain;
    bool pending_mute;
} qr_render_t;

// A normal transition to zero reaches silence on sample 256. The playback
// owner clears level before a forced stop or a discontinuous source change.
static inline bool qr_render_final(qr_render_t *r, unsigned percent, int16_t *mono, int16_t *stereo)
{
    // At the fixed -2 dB DAC setting keep the original full-scale peak.
    // Apply the volume ramp after compression, including a fade to mute.
    enum {
        CEILING = CONFIG_QR_PLAYBACK_GAIN_PERCENT < 35 ? CONFIG_QR_PLAYBACK_GAIN_PERCENT : 35,
        PEAK = INT16_MAX * CEILING / 100
    };
    int target = r->drain ? 0 : (int)(percent > 100 ? 100 : percent) * CEILING;
    int from = (int)r->level;
    bool nonzero = false;
    for (int i = 0; i < QR_NATIVE_BLOCK; ++i) {
        int gain = from + (target - from) * (i + 1) / QR_NATIVE_BLOCK;
        // Soft knee y = x + x(1 - |x|)/2 for normalized PCM. Slope falls
        // from 1.5 to 0.5, with no boost at full scale. The product is
        // bounded by 2^28 and signed division keeps the rounding symmetric.
        int32_t x = mono[i];
        int32_t magnitude = x < 0 ? -x : x;
        int32_t shaped = x + x * (32768 - magnitude) / 65536;
        int32_t sample = shaped * gain / 10000;
        if (sample > PEAK) sample = PEAK;
        if (sample < -PEAK) sample = -PEAK;
        nonzero |= sample != 0;
        mono[i] = stereo[2 * i] = stereo[2 * i + 1] = (int16_t)sample;
    }
    r->level = nonzero ? target : 0;
    return nonzero;
}
#endif

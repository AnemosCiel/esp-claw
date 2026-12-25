// SPDX-License-Identifier: Apache-2.0
#include "qr_tone.h"
#include "qr_audio_dsp.h"

enum { TONE_SAMPLES = QR_NATIVE_RATE * 80 / 1000 };
_Static_assert(TONE_SAMPLES % QR_NATIVE_BLOCK == 0, "Tone must contain whole playback blocks");

size_t qr_tone_samples(qr_tone_kind_t kind)
{
    // All kinds share the existing short cue until distinct sounds are assigned.
    (void)kind;
    return TONE_SAMPLES;
}

void qr_tone_render(qr_tone_kind_t kind, int16_t *mono, size_t count, size_t offset)
{
    const size_t samples = qr_tone_samples(kind);
    // 1 kHz, -30 dBFS peak, 16 ms ramps at both edges to avoid a click.
    static const int16_t cycle[] = {0, 392, 724, 946, 1024, 946, 724, 392,
                                    0, -392, -724, -946, -1024, -946, -724, -392};
    for (size_t i = 0; i < count; ++i) {
        if (offset >= samples) {
            mono[i] = 0;
            continue;
        }
        unsigned edge = offset < samples / 2 ? offset : samples - 1 - offset;
        int level = edge < 256 ? (int)edge : 256;
        mono[i] = cycle[offset % 16] * level / 256;
        ++offset;
    }
}

// SPDX-License-Identifier: Apache-2.0
#include "qr_tone.h"
#include "qr_audio_dsp.h"

_Static_assert(QR_NATIVE_RATE == 16000 && QR_NATIVE_BLOCK == 256, "16 ms tone edges");

size_t qr_tone_samples(qr_tone_kind_t kind)
{
    unsigned blocks = kind == QR_TONE_ALARM ? 60 : kind == QR_TONE_TOOL ? 8 : 10;
    if (kind == QR_TONE_ACK) blocks = 5;
    return blocks * QR_NATIVE_BLOCK;
}

static unsigned note_hz(qr_tone_kind_t kind, unsigned note)
{
    switch (kind) {
    case QR_TONE_TOOL:  return note ? 880 : 660;
    case QR_TONE_SLEEP: return note ? 494 : 660;
    case QR_TONE_FAULT: return note ? 330 : 440;
    case QR_TONE_ALARM: return note % 3 == 0 ? 523 : note % 3 == 1 ? 659 : 784;
    case QR_TONE_ACK:   return 1000;
    }
    return 0;
}

// Bhaskara's sine approximation, phase in 1/16000 cycles. Scale the product
// before multiplying to keep the entire Q11 calculation in 32 bits.
static int sine_q11(unsigned phase)
{
    unsigned x = phase % 8000;
    unsigned p = x * (8000 - x) / 256;
    int wave = (32768 * p) / (1250000 - 4 * p);
    return phase < 8000 ? wave : -wave;
}

void qr_tone_render(qr_tone_kind_t kind, int16_t *mono, size_t count, size_t offset)
{
    size_t total = qr_tone_samples(kind);
    size_t length = total / (kind == QR_TONE_ALARM ? 6 : kind == QR_TONE_ACK ? 1 : 2);
    int level = kind == QR_TONE_ALARM ? 4096 : 1024;
    while (count && offset < total) {
        unsigned hz = note_hz(kind, offset / length);
        size_t pos = offset % length;
        unsigned phase = pos * hz % QR_NATIVE_RATE;
        while (count && pos < length) {
            int edge = pos < length / 2 ? pos : length - pos - 1;
            if (edge > QR_NATIVE_BLOCK) edge = QR_NATIVE_BLOCK;
            *mono++ = (sine_q11(phase) * level / 2048) * edge / QR_NATIVE_BLOCK;
            phase += hz;
            if (phase >= QR_NATIVE_RATE) phase -= QR_NATIVE_RATE;
            ++pos;
            ++offset;
            --count;
        }
    }
    while (count--) *mono++ = 0;
}

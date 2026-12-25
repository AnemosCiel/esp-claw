// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum {
    QR_TONE_TOOL,
    QR_TONE_SLEEP,
    QR_TONE_FAULT,
    QR_TONE_ALARM,
    QR_TONE_ACK,
} qr_tone_kind_t;

// Native mono PCM16. Offset and count are in samples, with silence past the end.
size_t qr_tone_samples(qr_tone_kind_t kind);
void qr_tone_render(qr_tone_kind_t kind, int16_t *mono, size_t count, size_t offset);

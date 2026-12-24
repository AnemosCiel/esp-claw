// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// QRA2 and the compatibility wake cache use independent 16 kHz mono IMA blocks.
// The first sample is the little-endian predictor. Codes start low nibble first.
enum { QR_ADPCM_FRAME = 256, QR_ADPCM_BLOCK = 132, QR_ADPCM_MAX_INDEX = 88 };

typedef struct {
    const uint8_t *data;
    size_t samples;
} qr_adpcm_clip_t;

static inline bool qr_adpcm_valid_block(const uint8_t *block)
{
    return block[2] <= QR_ADPCM_MAX_INDEX && !block[3];
}

static inline size_t qr_adpcm_blocks(size_t samples)
{
    return samples / QR_ADPCM_FRAME + (samples % QR_ADPCM_FRAME != 0);
}

// Write one complete block from 1..QR_ADPCM_FRAME samples.
void qr_adpcm_encode(uint8_t *block, const int16_t *pcm, size_t n);

// The owner supplies qr_adpcm_blocks(samples) complete blocks. A missing
// clip, invalid block or slice extending past the clip renders as silence.
void qr_adpcm_render(const qr_adpcm_clip_t *clip, int16_t *mono, size_t count, size_t offset);

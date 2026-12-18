// SPDX-License-Identifier: Apache-2.0
#include "qr_adpcm.h"

#include <stdlib.h>
#include <string.h>

static const int16_t steps[] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544,
    598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878,
    2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
    18500, 20350, 22385, 24623, 27086, 29794, 32767,
};
static const int8_t adjust[] = {-1, -1, -1, -1, 2, 4, 6, 8};

_Static_assert(sizeof(steps) / sizeof(steps[0]) == QR_ADPCM_MAX_INDEX + 1, "IMA step table");
_Static_assert(4 + QR_ADPCM_FRAME / 2 == QR_ADPCM_BLOCK, "IMA block size");

void qr_adpcm_encode(uint8_t *block, const int16_t *pcm, size_t n)
{
    if (!block || !pcm || !n || n > QR_ADPCM_FRAME) return;
    memset(block, 0, QR_ADPCM_BLOCK);
    int predictor = pcm[0], index = 0;
    if (n > 1) while (index < QR_ADPCM_MAX_INDEX && steps[index] < abs(pcm[1] - predictor)) ++index;
    block[0] = (uint8_t)predictor;
    block[1] = (uint8_t)((uint16_t)predictor >> 8);
    block[2] = index;
    for (size_t i = 1; i < n; ++i) {
        int delta = abs(pcm[i] - predictor);
        int code = pcm[i] < predictor ? 8 : 0;
        int step = steps[index], change = step >> 3;
        for (int bit = 4; bit; bit >>= 1, step >>= 1) {
            if (delta >= step) {
                code |= bit;
                delta -= step;
                change += step;
            }
        }
        block[4 + (i - 1) / 2] |= code << ((i & 1) ? 0 : 4);
        predictor += (code & 8) ? -change : change;
        if (predictor > INT16_MAX) predictor = INT16_MAX;
        if (predictor < INT16_MIN) predictor = INT16_MIN;
        index += adjust[code & 7];
        if (index > QR_ADPCM_MAX_INDEX) index = QR_ADPCM_MAX_INDEX;
        if (index < 0) index = 0;
    }
}

static void decode(const uint8_t *block, size_t skip, size_t count, int16_t *out)
{
    int index = block[2];
    if (!qr_adpcm_valid_block(block)) return;
    int sample = block[0] | (unsigned)block[1] << 8;
    if (sample > 32767) sample -= 65536;
    for (size_t i = 0; i < skip + count; ++i) {
        if (i) {
            unsigned byte = block[4 + (i - 1) / 2];
            unsigned code = (i & 1) ? byte & 15 : byte >> 4;
            int step = steps[index];
            int change = step >> 3;
            if (code & 4) change += step;
            if (code & 2) change += step >> 1;
            if (code & 1) change += step >> 2;
            sample += (code & 8) ? -change : change;
            if (sample > 32767) sample = 32767;
            if (sample < -32768) sample = -32768;
            index += adjust[code & 7];
            if (index > QR_ADPCM_MAX_INDEX) index = QR_ADPCM_MAX_INDEX;
            if (index < 0) index = 0;
        }
        if (i >= skip) *out++ = (int16_t)sample;
    }
}

void qr_adpcm_render(const qr_adpcm_clip_t *clip, int16_t *mono, size_t count, size_t offset)
{
    if (!mono || !count || count > SIZE_MAX / sizeof(*mono)) return;
    memset(mono, 0, count * sizeof(*mono));
    if (!clip || !clip->data) return;
    while (count && offset < clip->samples) {
        size_t skip = offset % QR_ADPCM_FRAME, n = QR_ADPCM_FRAME - skip;
        if (n > count) n = count;
        if (n > clip->samples - offset) n = clip->samples - offset;
        decode(clip->data + offset / QR_ADPCM_FRAME * QR_ADPCM_BLOCK, skip, n, mono);
        offset += n;
        count -= n;
        mono += n;
    }
}

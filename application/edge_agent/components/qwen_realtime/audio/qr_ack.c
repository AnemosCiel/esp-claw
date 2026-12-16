// SPDX-License-Identifier: Apache-2.0
#include "qr_ack.h"

#include <stdbool.h>
#include <string.h>

enum { CLIPS = 6, HEADER = 4 + 2 * CLIPS, FRAME = 256, BLOCK = 132 };
_Static_assert(HEADER + CLIPS * (19200 / FRAME) * BLOCK <= 60 * 1024, "acknowledgement flash budget");

#ifdef ESP_PLATFORM
extern const uint8_t ack_start[] asm("_binary_qr_ack_bin_start");
extern const uint8_t ack_end[] asm("_binary_qr_ack_bin_end");

static const uint8_t *ack_blob(size_t *bytes)
{
    *bytes = ack_end - ack_start;
    return ack_start;
}
#else
// The host harness supplies a synthetic memory-mapped image.
extern const uint8_t *ack_blob(size_t *bytes);
#endif

typedef struct {
    const uint8_t *data;
    size_t samples;
} clip_t;

static unsigned read_u16(const uint8_t *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

static bool find_clip(const char *voice, qr_ack_kind_t kind, clip_t *out, bool validate_blocks)
{
    if (!voice || (kind != QR_ACK_WAKE && kind != QR_ACK_INTERRUPT)) return false;
    unsigned slot;
    if (!strcmp(voice, "Momo")) slot = 0;
    else if (!strcmp(voice, "Cici")) slot = 2;
    else if (!strcmp(voice, "Tina")) slot = 4;
    else return false;
    slot += kind;

    size_t bytes;
    const uint8_t *blob = ack_blob(&bytes);
    if (!blob || bytes < HEADER || memcmp(blob, "QRA1", 4)) return false;
    size_t pos = HEADER;
    for (unsigned i = 0; i < CLIPS; ++i) {
        size_t samples = read_u16(blob + 4 + i * 2);
        if (samples < 1280 || samples > 19200) return false;
        size_t length = (samples + FRAME - 1) / FRAME * BLOCK;
        if (length > bytes - pos) return false;
        if (i == slot) *out = (clip_t){blob + pos, samples};
        pos += length;
    }
    if (pos != bytes) return false;
    // Called once at startup for each event. Never use a partial set.
    if (validate_blocks) {
        for (size_t i = HEADER; i < bytes; i += BLOCK) {
            if (blob[i + 2] > 88 || blob[i + 3] != 0) return false;
        }
    }
    return true;
}

size_t qr_ack_samples(const char *voice, qr_ack_kind_t kind)
{
    clip_t clip = {0};
    if (!find_clip(voice, kind, &clip, true)) return 0;
    return (clip.samples + FRAME - 1) / FRAME * FRAME;
}

static void decode(const uint8_t *block, size_t skip, size_t count, int16_t *out)
{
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
    int index = block[2];
    if (index > 88 || block[3]) return;
    int sample = read_u16(block);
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
            if (index > 88) index = 88;
            if (index < 0) index = 0;
        }
        if (i >= skip) *out++ = (int16_t)sample;
    }
}

void qr_ack_render(const char *voice, qr_ack_kind_t kind, int16_t *mono, size_t count, size_t offset)
{
    if (!mono || !count || count > SIZE_MAX / sizeof(*mono)) return;
    memset(mono, 0, count * sizeof(*mono));
    clip_t clip = {0};
    if (!find_clip(voice, kind, &clip, false)) return;
    while (count && offset < clip.samples) {
        size_t skip = offset % FRAME;
        size_t n = FRAME - skip;
        if (n > count) n = count;
        if (n > clip.samples - offset) n = clip.samples - offset;
        decode(clip.data + offset / FRAME * BLOCK, skip, n, mono);
        offset += n;
        count -= n;
        mono += n;
    }
}

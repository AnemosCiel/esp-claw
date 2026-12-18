// SPDX-License-Identifier: Apache-2.0
#include "qr_ack.h"
#include "qr_adpcm.h"
#include "qr_voice.h"

#include <stdbool.h>
#include <string.h>

enum { HEADER = 4 + 2 * QR_VOICE_COUNT };
_Static_assert(HEADER + QR_VOICE_COUNT * (19200 / QR_ADPCM_FRAME) * QR_ADPCM_BLOCK <= 60 * 1024, "acknowledgement flash budget");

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

static unsigned read_u16(const uint8_t *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

static bool find_clip(const char *voice, qr_adpcm_clip_t *out, bool validate_blocks)
{
    qr_voice_id_t slot = qr_voice_id(voice);
    if (slot == QR_VOICE_COUNT) return false;

    size_t bytes;
    const uint8_t *blob = ack_blob(&bytes);
    if (!blob || bytes < HEADER || memcmp(blob, "QRA2", 4)) return false;
    size_t pos = HEADER;
    for (unsigned i = 0; i < QR_VOICE_COUNT; ++i) {
        size_t samples = read_u16(blob + 4 + i * 2);
        if (samples < 1280 || samples > 19200) return false;
        size_t length = qr_adpcm_blocks(samples) * QR_ADPCM_BLOCK;
        if (length > bytes - pos) return false;
        if (i == slot) *out = (qr_adpcm_clip_t){blob + pos, samples};
        pos += length;
    }
    if (pos != bytes) return false;
    // Called once at startup. Never use a partial set.
    if (validate_blocks) {
        for (size_t i = HEADER; i < bytes; i += QR_ADPCM_BLOCK) {
            if (!qr_adpcm_valid_block(blob + i)) return false;
        }
    }
    return true;
}

size_t qr_ack_samples(const char *voice)
{
    qr_adpcm_clip_t clip = {0};
    if (!find_clip(voice, &clip, true)) return 0;
    return qr_adpcm_blocks(clip.samples) * QR_ADPCM_FRAME;
}

void qr_ack_render(const char *voice, int16_t *mono, size_t count, size_t offset)
{
    qr_adpcm_clip_t clip = {0};
    bool found = find_clip(voice, &clip, false);
    qr_adpcm_render(found ? &clip : NULL, mono, count, offset);
}

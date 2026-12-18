// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_ack.h"
#include "qr_profile.h"

typedef struct {
    const uint8_t *data;
    size_t samples;
} qr_cache_clip_t;

// RX owner only. Prepare and replace only while audio has released its clip.
void qr_cache_init(const char *voice);
void qr_cache_prepare(const qr_profile_t *profile);
bool qr_cache_put(const int16_t *pcm, size_t count, unsigned hz);

// Audio owner only. Pick after prepare, discard snapshot before next mutation.
// Returns padded 16 kHz sample count or 0 (empty snapshot).
size_t qr_cache_pick(qr_ack_kind_t kind, qr_cache_clip_t *out);
void qr_cache_render(const qr_cache_clip_t *clip, int16_t *mono, size_t count, size_t offset);

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_profile.h"

#if QR_PROFILE_DATA && defined(S31_WAVE4) && S31_WAVE4 == 1

#define QR_MEMORY_ID_CAP 33
typedef enum { QR_MEMORY_ADD, QR_MEMORY_UPDATE, QR_MEMORY_DELETE } qr_memory_op_t;
typedef struct {
    qr_memory_op_t op;
    char id[QR_MEMORY_ID_CAP];
    char text[QR_MEMORY_BYTES + 1];
} qr_memory_request_t;

// Zero-based within the active slot. Empty entries and guests have no ID.
bool qr_memory_id(const qr_profile_t *p, unsigned index, char out[QR_MEMORY_ID_CAP]);

// The session owner admits at most one validated request per committed turn.
// Use a zero-filled request, reject unexpected JSON fields before calling.
// current must be nonblocking and safe on the DATA task. Its context remains
// borrowed until return. Only a verified durable write replaces *verified.
qr_profile_result_t qr_memory_mutate(uint8_t slot, qr_profile_revision_t revision,
                                     const qr_memory_request_t *req,
                                     bool (*current)(void *), void *ctx,
                                     qr_profile_t *verified);
#endif

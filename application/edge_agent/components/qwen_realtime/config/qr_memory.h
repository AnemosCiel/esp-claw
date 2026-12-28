// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_profile.h"

#define QR_MEMORY_ID_CAP 33
typedef enum {
    QR_MEMORY_RECORD, QR_MEMORY_REINFORCE, QR_MEMORY_PIN, QR_MEMORY_UPDATE,
    QR_MEMORY_DELETE, QR_MEMORY_CLEAR_ALL, QR_MEMORY_AUTO
} qr_memory_op_t;
typedef struct {
    qr_memory_op_t op;
    char id[QR_MEMORY_ID_CAP];
    char text[QR_MEMORY_BYTES + 1];
} qr_memory_request_t;

// Zero-based within a member slot. Empty entries and guests have no ID.
bool qr_memory_id(const qr_profile_t *p, unsigned slot, unsigned index, char out[QR_MEMORY_ID_CAP]);

struct cJSON *qr_memory_json(const qr_memory_t *m);
unsigned qr_memory_percent(const qr_memory_t *m);
bool qr_memory_edit(qr_profile_t *p, unsigned slot, const qr_memory_request_t *req, unsigned *changed);
bool qr_memory_parse(qr_memory_request_t *req, const char *op, const char *id, const char *text);

// The session owner admits at most one validated request per committed turn.
// Use a zero-filled request, reject unexpected JSON fields before calling.
// current must be nonblocking and safe on the DATA task. Its context remains
// borrowed until return. Only a verified durable write replaces *verified.
qr_profile_result_t qr_memory_mutate(uint8_t slot, qr_profile_revision_t revision,
                                     const qr_memory_request_t *req,
                                     bool (*current)(void *), void *ctx,
                                     qr_profile_t *verified, unsigned *changed);

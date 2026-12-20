// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include "qr_memory.h"

// RX-owned across the WSS attempts of one wake. A Bloom hit may remove
// permission, never grant it. This contains no text or profile snapshots.
typedef struct {
    uint32_t inputs[256], responses[256], calls[256];
} qr_action_history_t;

typedef struct {
    uint8_t slot;
    qr_profile_revision_t revision;
    bool authorized;
} qr_action_grant_t;

typedef struct {
    enum { QR_ACTION_NONE, QR_ACTION_MEMORY, QR_ACTION_VOLUME } type;
    qr_memory_request_t memory;
    int level, muted;
} qr_tool_action_t;

// Retains the requested tool type even when validation fails, so a malformed
// second memory edit cannot leave the first one executable.
bool qr_action_parse(qr_tool_action_t *out, const char *name, const char *args);
bool qr_action_equal(const qr_tool_action_t *a, const qr_tool_action_t *b);

// Voice-worker only. profile is the job's private copy. True means it was
// replaced with a verified newer profile to publish after the result handoff.
bool qr_action_run(const qr_tool_action_t *action, qr_action_grant_t grant,
                   bool (*current)(void *), void *ctx, qr_profile_t *profile,
                   char *result, size_t cap);
#endif

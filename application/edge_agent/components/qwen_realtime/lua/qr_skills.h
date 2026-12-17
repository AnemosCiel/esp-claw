// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define QR_SKILL_OUTPUT_CAP 1536

typedef struct {
    uint8_t id;
    uint8_t present;
    int32_t values[4];
} qr_skill_call_t;

// Append this comma-prefixed fragment immediately before the tools array closes.
const char *qr_skills_tools(void);
bool qr_skill_parse(const char *name, const char *args, qr_skill_call_t *out);
bool qr_skill_equal(const qr_skill_call_t *a, const qr_skill_call_t *b);
// Returns true on success. Output is JSON, ready for encoding as a tool result.
bool qr_skill_invoke(const qr_skill_call_t *call, bool (*light)(uint8_t, uint8_t, uint8_t),
                     char *out, size_t cap);

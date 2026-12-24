// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(S31_WAVE3) && S31_WAVE3 == 1
#include "skill_registry.h"

enum { QR_TOOLS_MAX_BYTES = 8 * 1024 };
#if defined(S31_WAVE4) && S31_WAVE4 == 1
#define QR_SYSTEM_TOOLS_MIN_BYTES 1024
#endif
// The catalog only projects name and description from the offered tools.
#define QR_SKILL_OUTPUT_CAP (6 * 1024)

typedef struct {
    skill_snapshot_t *snapshot;
    uint16_t offered;
} qr_skill_set_t;
#else
#define QR_SKILL_OUTPUT_CAP 1536
#endif

typedef struct {
    uint8_t id;
    uint8_t present;
    int32_t values[4];
#if defined(S31_WAVE3) && S31_WAVE3 == 1
    qr_skill_set_t set; // Borrowed from the wake or the retaining voice job.
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    char city[49];
    const struct qr_weather_access *weather; // Bound only by the retaining job.
#endif
#endif
} qr_skill_call_t;

#if defined(S31_WAVE3) && S31_WAVE3 == 1
// Writes complete comma-prefixed functions. Cap includes the NUL. On a
// history retry, preserve tools first and let the caller drop the excerpts.
bool qr_skills_append(qr_skill_set_t *set, char *dst, size_t cap, size_t budget, bool history);
bool qr_skill_parse(const qr_skill_set_t *set, const char *name, const char *args, qr_skill_call_t *out);
bool qr_skill_live(const qr_skill_call_t *call);
// Called before TX, when a completed job may have outlived a deletion.
bool qr_skill_recheck(qr_skill_call_t *call, char *result, size_t cap);
#else
// Append this comma-prefixed fragment immediately before the tools array closes.
const char *qr_skills_tools(void);
bool qr_skill_parse(const char *name, const char *args, qr_skill_call_t *out);
#endif
bool qr_skill_equal(const qr_skill_call_t *a, const qr_skill_call_t *b);
// Returns true on success. Output is JSON, ready for encoding as a tool result.
bool qr_skill_invoke(const qr_skill_call_t *call, bool (*light)(uint8_t, uint8_t, uint8_t),
                     char *out, size_t cap);

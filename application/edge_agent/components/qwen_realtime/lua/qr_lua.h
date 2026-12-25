// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *name;
    enum { QR_LUA_INT, QR_LUA_STRING, QR_LUA_BOOL } type;
    int32_t number;
    const char *text;
} qr_lua_arg_t;

typedef struct {
#if defined(S31_WAVE4) && S31_WAVE4 == 1 && defined(S31_WAVE3) && S31_WAVE3 == 1
    char text[321]; // Two forecasts plus a 63-byte city. Other skills remain limited to 192.
    bool set_guard;
    int guard_minutes; // Staged until the retaining job validates the output. Zero restores normal.
#else
    char text[193];
#endif
    bool set_light;
    uint8_t red, green, blue;
    size_t peak_bytes;
} qr_lua_result_t;

// Called on the serial voice worker with up to four validated scalar arguments.
// NULL means success. Commit a staged light change only under the engine
// output barrier for the job's original epoch.
const char *qr_lua_run(const char *source, size_t length, const qr_lua_arg_t *args,
                       size_t count, bool allow_light, qr_lua_result_t *out);

#if defined(S31_WAVE3) && S31_WAVE3 == 1
#include "skill_registry.h"

// Caller holds the immutable snapshot through execution and publication.
// Recheck skill_view_live and the job epoch at the output barrier.
const char *qr_lua_run_bundle(const skill_view_t *view, const qr_lua_arg_t *args,
                              size_t count, qr_lua_result_t *out);
#if defined(S31_WAVE4) && S31_WAVE4 == 1
typedef struct qr_skill_access {
    char default_city[64];
    bool (*current)(void *);
    void *ctx;
    const skill_view_t *strict_view; // Borrowed from the retained job snapshot until resume.
} qr_skill_access_t;

const char *qr_lua_run_weather(const skill_view_t *view, const qr_lua_arg_t *args,
                               size_t count, const qr_skill_access_t *access, qr_lua_result_t *out);
#endif
#endif

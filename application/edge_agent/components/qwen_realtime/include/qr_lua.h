// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "skill_registry.h"

typedef struct qr_skill_access {
    char default_city[64];
    char amap_key[64]; // Native weather client only, never pushed to Lua.
    bool (*current)(void *);
    void *ctx;
    const skill_view_t *strict_view;
    bool (*light_current)(bool before_submit);
} qr_skill_access_t;

typedef struct {
    skill_kind_t kind;
    const char *name, *source;
    size_t size;
    unsigned grants;
    const cJSON *args;
    const skill_snapshot_t *snapshot;
    const skill_view_t *view;
    qr_skill_access_t *access;
    uint32_t epoch;
} qr_lua_input_t;

typedef struct {
    char text[513];
    size_t peak_bytes;
    unsigned log_count;
    char logs[8][129];
} qr_lua_result_t;

const char *qr_lua_run(const qr_lua_input_t *input, qr_lua_result_t *result);
const qr_lua_input_t *qr_lua_input(lua_State *L);
const char *qr_lua_trial(skill_kind_t kind, const char *name, const char *source, const cJSON *args,
                         qr_lua_result_t *result, size_t *bytes, bool *cached);

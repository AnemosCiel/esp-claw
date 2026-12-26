// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "claw_lua_api.h"
#include "s31_json.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { SKILL_SCRIPT, SKILL_LIB } skill_kind_t;

typedef struct {
    cJSON *json; // Owned by caller. NULL for local scripts.
    unsigned grants;
    bool enabled;
} skill_header_t;

bool skill_name_valid(const char *name);
size_t skill_skip_bom(const char *src, size_t size);
const char *skill_header_parse(const char *src, size_t size, skill_header_t *out);
bool skill_args_valid(const cJSON *header, const cJSON *args);
char *skill_tool_json(const char *name, const cJSON *header);

#ifdef __cplusplus
}
#endif

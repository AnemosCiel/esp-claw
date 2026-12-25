// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SKILL_MANIFEST_MAX_BYTES 1024
#define SKILL_MAX_PARAMS 4
#define SKILL_MAX_LIBS 4
#define SKILL_MAX_ENUM 16
#define SKILL_NAME_MAX 32

typedef enum {
    SKILL_PARAM_INT,
    SKILL_PARAM_BOOL,
    SKILL_PARAM_ENUM,
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    SKILL_PARAM_TEXT,
#endif
} skill_param_type_t;

typedef struct {
    char name[SKILL_NAME_MAX + 1];
    skill_param_type_t type;
    int32_t min, max;
    bool required;
    uint8_t enum_count;
    uint16_t description_offset, enum_offsets[SKILL_MAX_ENUM];
} skill_param_t;

/* Self-contained and copyable. Only use successfully parsed manifests. */
typedef struct {
    char name[SKILL_NAME_MAX + 1], description[241];
    char libs[SKILL_MAX_LIBS][SKILL_NAME_MAX + 1];
    uint8_t lib_count, count;
    bool allow_light;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    bool allow_weather;
    bool allow_timer;
    bool allow_wake_guard;
#endif
    skill_param_t params[SKILL_MAX_PARAMS];
    char strings[SKILL_MANIFEST_MAX_BYTES + 1];
} skill_manifest_t;

static inline const char *skill_manifest_enum(const skill_manifest_t *m, unsigned param, unsigned index)
{
    return m && param < m->count && index < m->params[param].enum_count
           ? m->strings + m->params[param].enum_offsets[index] : NULL;
}

/* stem excludes extension and skill_ prefix. trusted requires verified factory
 * provenance of both manifest and script. JSON lengths exclude terminators. */
bool skill_manifest_parse(const char *stem, const char *json, size_t len, bool trusted,
                          skill_manifest_t *out);
/* One compact function object, no comma/array. Returns bytes excluding NUL,
 * or zero on error. Passing NULL, 0 measures the required payload length. */
size_t skill_manifest_tool_json(const skill_manifest_t *m, char *out, size_t capacity);
/* Bit i corresponds to params[i]. Absent slots are zero, enums are zero-based. */
bool skill_manifest_args(const skill_manifest_t *m, const char *json, size_t len,
                         uint8_t *present, int32_t values[SKILL_MAX_PARAMS]);
#if defined(S31_WAVE4) && S31_WAVE4 == 1
// Only the trusted local_weather manifest has a non-enum string.
bool skill_manifest_args_text(const skill_manifest_t *m, const char *json, size_t len,
                              uint8_t *present, int32_t values[SKILL_MAX_PARAMS], char text[49]);
#endif
bool skill_manifest_validate_args(const skill_manifest_t *m, uint8_t present,
                                  const int32_t values[SKILL_MAX_PARAMS]);

#ifdef __cplusplus
}
#endif

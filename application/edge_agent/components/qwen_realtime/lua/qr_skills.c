// SPDX-License-Identifier: Apache-2.0
#include "qr_skills.h"
#include "qr_lua.h"

#include <stdio.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

typedef struct {
    const char *name;
    int type;
    bool required;
    int32_t low, high;
    const char *const *choices;
} parameter_t;

typedef struct {
    const char *name;
    const char *source;
    bool allow_light;
    uint8_t count;
    parameter_t params[4];
} skill_t;

#include "qr_skill_bundle.h"

#define SKILL_COUNT (sizeof(skills) / sizeof(skills[0]))
_Static_assert(sizeof(skill_listing) <= QR_SKILL_OUTPUT_CAP, "catalog too large");
_Static_assert(sizeof(skill_tools) <= 4097, "tool schema too large");
_Static_assert(SKILL_COUNT <= UINT8_MAX, "skill id overflow");

const char *qr_skills_tools(void)
{
    return skill_tools;
}

static const char *space(const char *p)
{
    return p + strspn(p, " \t\r\n");
}

// Names and enum literals are restricted to unescaped ASCII identifiers by
// the bundle generator. Never decode a second layer of escapes here.
static bool quoted(const char **cursor, const char *literal)
{
    const char *p = *cursor;
    size_t len = strlen(literal);
    if (*p != '"' || strncmp(p + 1, literal, len) || p[len + 1] != '"') return false;
    *cursor = p + len + 2;
    return true;
}

static bool integer(const char **cursor, int32_t *out)
{
    const char *p = *cursor;
    bool negative = *p == '-';
    if (negative) ++p;
    if (*p < '0' || *p > '9') return false;
    if (*p == '0' && p[1] >= '0' && p[1] <= '9') return false;
    int64_t magnitude = 0;
    do {
        magnitude = magnitude * 10 + (*p++ - '0');
        if (magnitude > (int64_t)INT32_MAX + negative) return false;
    } while (*p >= '0' && *p <= '9');
    *out = (int32_t)(negative ? -magnitude : magnitude);
    *cursor = p;
    return true;
}

static bool scalar(const char **cursor, const parameter_t *param, int32_t *out)
{
    switch (param->type) {
    case QR_LUA_INT:
        return integer(cursor, out);
    case QR_LUA_BOOL:
        if (!strncmp(*cursor, "true", 4)) {
            *out = 1;
            *cursor += 4;
            return true;
        }
        if (!strncmp(*cursor, "false", 5)) {
            *out = 0;
            *cursor += 5;
            return true;
        }
        return false;
    case QR_LUA_STRING:
        for (int32_t i = 0; i <= param->high; ++i) {
            if (quoted(cursor, param->choices[i])) {
                *out = i;
                return true;
            }
        }
    }
    return false;
}

// Recheck stored calls before dereferencing an enum index or invoking Lua.
static const skill_t *validated(const qr_skill_call_t *call)
{
    if (!call || !call->id || call->id > SKILL_COUNT) return NULL;
    const skill_t *skill = &skills[call->id - 1];
    if (call->present >> skill->count) return NULL;
    for (unsigned i = 0; i < skill->count; ++i) {
        const parameter_t *param = &skill->params[i];
        if (!(call->present & (1u << i))) {
            if (param->required) return NULL;
        } else if (call->values[i] < param->low || call->values[i] > param->high) {
            return NULL;
        }
    }
    return skill;
}

bool qr_skill_parse(const char *name, const char *args, qr_skill_call_t *out)
{
    if (!out) return false;
    *out = (qr_skill_call_t){0};
    if (!name || !args) return false;
    for (size_t n = 0; args[n]; ++n) {
        if (n >= 256) return false;
    }
    size_t index = 0;
    while (index < SKILL_COUNT && strcmp(name, skills[index].name)) ++index;
    if (index == SKILL_COUNT) return false;
    const skill_t *skill = &skills[index];
    qr_skill_call_t call = {.id = (uint8_t)(index + 1)};
    const char *p = space(args);
    if (*p != '{') return false;
    p = space(p + 1);
    if (*p != '}') {
        for (;;) {
            unsigned i = 0;
            while (i < skill->count && !quoted(&p, skill->params[i].name)) ++i;
            if (i == skill->count || (call.present & (1u << i))) return false;
            call.present |= 1u << i;
            p = space(p);
            if (*p != ':') return false;
            p = space(p + 1);
            if (!scalar(&p, &skill->params[i], &call.values[i])) return false;
            p = space(p);
            if (*p != ',') break;
            p = space(p + 1);
        }
    }
    if (*p != '}' || *space(p + 1) || !validated(&call)) return false;
    *out = call;
    return true;
}

bool qr_skill_equal(const qr_skill_call_t *a, const qr_skill_call_t *b)
{
    return a && b && a->id == b->id && a->present == b->present &&
           !memcmp(a->values, b->values, sizeof(a->values));
}

static bool failure(char *out, size_t cap, const char *code)
{
    // VM errors are fixed identifiers, never raw exception strings.
    int n = snprintf(out, cap, "{\"ok\":false,\"error\":\"%s\"}", code);
    if (n < 0 || (size_t)n >= cap) out[0] = '\0';
    return false;
}

bool qr_skill_invoke(const qr_skill_call_t *call, bool (*light)(uint8_t, uint8_t, uint8_t),
                     char *out, size_t cap)
{
    if (!out || !cap) return false;
    const skill_t *skill = validated(call);
    if (!skill) return failure(out, cap, "invalid_call");
    if (!skill->source) {
        if (sizeof(skill_listing) > cap) return failure(out, cap, "output_too_small");
        memcpy(out, skill_listing, sizeof(skill_listing));
        return true;
    }

    qr_lua_arg_t args[4] = {0};
    size_t count = 0;
    for (unsigned i = 0; i < skill->count; ++i) {
        if (!(call->present & (1u << i))) continue;
        const parameter_t *param = &skill->params[i];
        int32_t value = call->values[i];
        args[count++] = (qr_lua_arg_t){
            .name = param->name, .type = param->type, .number = value,
            .text = param->choices ? param->choices[value] : NULL
        };
    }
    qr_lua_result_t result = {0};
    const char *error = qr_lua_run(skill->source, strlen(skill->source), args, count,
                                   skill->allow_light, &result);
    if (error) goto finish;

    // VM already checked UTF-8 and excluded control characters.
    static const char prefix[] = "{\"ok\":true,\"result\":\"";
    static const char suffix[] = "\"}";
    size_t needed = sizeof(prefix) - 1 + sizeof(suffix);
    for (const char *p = result.text; *p; ++p) needed += (*p == '"' || *p == '\\') ? 2 : 1;
    if (needed > cap) {
        error = "output_too_small";
        goto finish;
    }
    memcpy(out, prefix, sizeof(prefix) - 1);
    char *dst = out + sizeof(prefix) - 1;
    for (const char *p = result.text; *p; ++p) {
        if (*p == '"' || *p == '\\') *dst++ = '\\';
        *dst++ = *p;
    }
    memcpy(dst, suffix, sizeof(suffix));
    if (result.set_light && (!skill->allow_light || !light ||
                             !light(result.red, result.green, result.blue))) {
        error = "light_failed";
    }

finish:
#ifdef ESP_PLATFORM
    ESP_LOGI("qwen_skill", "name=%s ok=%d peak_bytes=%zu", skill->name, !error, result.peak_bytes);
#endif
    return error ? failure(out, cap, error) : true;
}

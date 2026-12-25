// SPDX-License-Identifier: Apache-2.0
#include "qr_skills.h"
#include "qr_lua.h"

#include <stdio.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

#if defined(S31_WAVE3) && S31_WAVE3 == 1
#include "cJSON.h"

enum { LIST_SKILLS = 1, FIRST_SKILL = 2, SYSTEM_RESERVED = 5 };
#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include "qr_config.h"
#include "qr_wake_guard.h"
_Static_assert(SKILL_REGISTRY_MAX + SYSTEM_RESERVED == 18, "tool allocation");
_Static_assert(SKILL_BUILTIN_MAX == 8 && SKILL_USER_MAX == 5, "registry allocation");
// At 13 offered skills, projecting each JSON function down to name and
// description removes at least its envelope and the empty object schema.
enum { ENVELOPE = sizeof("{\"type\":\"function\",\"function\":}") - 1 +
                  sizeof(",\"parameters\":{\"type\":\"object\",\"properties\":{},"
                         "\"required\":[],\"additionalProperties\":false}") - 1 };
_Static_assert(sizeof("{\"ok\":true,\"skills\":[]}") + 5 + QR_TOOLS_MAX_BYTES -
               QR_SYSTEM_TOOLS_MIN_BYTES - SKILL_REGISTRY_MAX * ENVELOPE <= QR_SKILL_OUTPUT_CAP,
               "full catalog output too small");
#else
_Static_assert(SKILL_REGISTRY_MAX + SYSTEM_RESERVED == 16, "tool allocation");
_Static_assert(SKILL_BUILTIN_MAX == 6 && SKILL_USER_MAX == 5, "registry allocation");
#endif
// Each printable description byte can expand to at most two JSON bytes.
// Even without a wire bound, up to eleven rows always fit including NUL and cJSON margin.
_Static_assert(sizeof("{\"ok\":true,\"skills\":[]}") + 5 + 11 *
               (sizeof(",{\"name\":\"skill_\",\"description\":\"\"}") - 1 + SKILL_NAME_MAX +
                2 * (sizeof(((skill_manifest_t *)0)->description) - 1)) <= QR_SKILL_OUTPUT_CAP,
               "catalog output too small");

static const skill_view_t *live_view(const qr_skill_set_t *set, size_t i)
{
    if (!set->snapshot || i >= SKILL_REGISTRY_MAX) return NULL;
    const skill_view_t *view = skill_snapshot_at(set->snapshot, i);
    return view && view->manifest && view->source && view->size && skill_view_live(view) ? view : NULL;
}

bool qr_skills_append(qr_skill_set_t *set, char *dst, size_t cap, size_t budget, bool history)
{
    if (!set || !dst || !cap || budget > QR_TOOLS_MAX_BYTES) return false;
    set->offered = 0;
    uint16_t offered = 0;
    size_t used = 0;
    size_t count = set->snapshot ? skill_snapshot_count(set->snapshot) : 0;
    for (size_t i = 0; i < count && i < SKILL_REGISTRY_MAX; ++i) {
        const skill_view_t *v = live_view(set, i);
        if (!v) continue;
        size_t bytes = skill_manifest_tool_json(v->manifest, NULL, 0);
        if (!bytes || bytes >= budget - used) continue; // Include the comma.
        if (bytes + 1 >= cap - used) {
            if (history) return false;
            continue;
        }
        if (skill_manifest_tool_json(v->manifest, dst + used + 1, bytes + 1) != bytes ||
            !skill_view_live(v)) continue;
        dst[used] = ',';
        used += bytes + 1;
        offered |= 1u << i;
    }
    dst[used] = 0;
    set->offered = offered;
    return true;
}

static uint16_t live_mask(const qr_skill_set_t *set)
{
    uint16_t mask = 0;
    for (size_t i = 0; i < SKILL_REGISTRY_MAX; ++i) {
        if ((set->offered & (1u << i)) && live_view(set, i)) mask |= 1u << i;
    }
    return mask;
}

static const skill_view_t *bound_view(const qr_skill_call_t *call)
{
    if (!call || call->id < FIRST_SKILL || call->id >= FIRST_SKILL + SKILL_REGISTRY_MAX) return NULL;
    unsigned i = call->id - FIRST_SKILL;
    return (call->set.offered & (1u << i)) ? live_view(&call->set, i) : NULL;
}

bool qr_skill_live(const qr_skill_call_t *call)
{
    if (call && call->id == LIST_SKILLS) return call->set.offered == live_mask(&call->set);
    return bound_view(call) != NULL;
}

bool qr_skill_parse(const qr_skill_set_t *set, const char *name, const char *args, qr_skill_call_t *out)
{
    if (!out) return false;
    *out = (qr_skill_call_t){0};
    if (!set || !name || !args) return false;
    size_t length = 0;
    while (args[length]) if (++length > 256) return false;
    qr_skill_call_t call = {.set = *set};
    if (!strcmp(name, "list_skills")) {
        const char *p = args + strspn(args, " \t\r\n");
        if (*p++ != '{') return false;
        p += strspn(p, " \t\r\n");
        if (*p++ != '}' || p[strspn(p, " \t\r\n")]) return false;
        call.id = LIST_SKILLS;
        *out = call;
        return true;
    }
    if (strncmp(name, "skill_", 6)) return false;
    for (unsigned i = 0; i < SKILL_REGISTRY_MAX; ++i) {
        if (!(set->offered & (1u << i))) continue;
        const skill_view_t *v = live_view(set, i);
        if (!v || strcmp(name + 6, v->manifest->name)) continue;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        if (!skill_manifest_args_city(v->manifest, args, length, &call.present, call.values, call.city))
            return false;
        if (call.city[0]) {
            char normalized[64];
            if (!qr_city_normalize(call.city, normalized)) return false;
            strcpy(call.city, normalized); // Normalization only strips surrounding whitespace.
        }
#else
        if (!skill_manifest_args(v->manifest, args, length, &call.present, call.values)) return false;
#endif
        call.id = FIRST_SKILL + i;
        *out = call;
        return true;
    }
    return false;
}
#else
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
#endif

bool qr_skill_equal(const qr_skill_call_t *a, const qr_skill_call_t *b)
{
    return a && b && a->id == b->id && a->present == b->present &&
#if defined(S31_WAVE3) && S31_WAVE3 == 1
           a->set.snapshot == b->set.snapshot && a->set.offered == b->set.offered &&
#if defined(S31_WAVE4) && S31_WAVE4 == 1
           !strncmp(a->city, b->city, sizeof(a->city)) &&
#endif
#endif
           !memcmp(a->values, b->values, sizeof(a->values));
}

static bool failure(char *out, size_t cap, const char *code)
{
    // VM errors are fixed identifiers, never raw exception strings.
    int n = snprintf(out, cap, "{\"ok\":false,\"error\":\"%s\"}", code);
    if (n < 0 || (size_t)n >= cap) out[0] = '\0';
    return false;
}

#if defined(S31_WAVE3) && S31_WAVE3 == 1
static bool listing(qr_skill_set_t set, char *out, size_t cap)
{
    static const char prefix[] = "{\"ok\":true,\"skills\":[";
    size_t used = sizeof(prefix) - 1;
    if (cap < used + 3 || cap > INT32_MAX) goto small;
    memcpy(out, prefix, used);
    for (size_t i = 0; i < SKILL_REGISTRY_MAX; ++i) {
        if (!(set.offered & (1u << i))) continue;
        const skill_view_t *v = live_view(&set, i);
        if (!v) {
            set.offered &= ~(1u << i);
            continue;
        }
        // The validated stem is an ASCII identifier. The description must
        // be JSON quoted, even when the entire result will be quoted again.
        int n = snprintf(out + used, cap - used, "%s{\"name\":\"skill_%s\",\"description\":",
                         used == sizeof(prefix) - 1 ? "" : ",", v->manifest->name);
        if (n < 0 || (size_t)n >= cap - used) goto small;
        used += (size_t)n;
        cJSON value = {.type = cJSON_String | cJSON_IsReference,
                       .valuestring = (char *)v->manifest->description};
        if (!cJSON_PrintPreallocated(&value, out + used, (int)(cap - used), false)) goto small;
        used += strlen(out + used);
        if (cap - used < 4) goto small;
        out[used++] = '}';
    }
    memcpy(out + used, "]}", 3);
    if (set.offered != live_mask(&set)) return failure(out, cap, "skill_revoked");
    return true;
small:
    return failure(out, cap, "output_too_small");
}

bool qr_skill_recheck(qr_skill_call_t *call, char *result, size_t cap)
{
    static const char success[] = "{\"ok\":true,";
    if (!call || !result || cap < sizeof(success) || strncmp(result, success, sizeof(success) - 1) ||
        qr_skill_live(call)) return false;
    if (call->id == LIST_SKILLS) {
        call->set.offered = live_mask(&call->set);
        listing(call->set, result, cap);
    } else {
        failure(result, cap, "skill_revoked");
    }
    return true;
}
#endif

bool qr_skill_invoke(const qr_skill_call_t *call, bool (*light)(uint8_t, uint8_t, uint8_t),
                     char *out, size_t cap)
{
    if (!out || !cap) return false;
#if defined(S31_WAVE3) && S31_WAVE3 == 1
    if (call && call->id == LIST_SKILLS && !call->present) return listing(call->set, out, cap);
    const skill_view_t *view = bound_view(call);
    if (!view || !skill_manifest_validate_args(view->manifest, call->present, call->values))
        return failure(out, cap, "invalid_call");
    const skill_manifest_t *skill = view->manifest;
    qr_lua_arg_t args[SKILL_MAX_PARAMS] = {0};
    size_t count = 0;
    for (unsigned i = 0; i < skill->count; ++i) {
        if (!(call->present & (1u << i))) continue;
        const skill_param_t *param = &skill->params[i];
        qr_lua_arg_t *arg = &args[count++];
        arg->name = param->name;
        arg->number = call->values[i];
        switch (param->type) {
        case SKILL_PARAM_INT: arg->type = QR_LUA_INT; break;
        case SKILL_PARAM_BOOL: arg->type = QR_LUA_BOOL; break;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        case SKILL_PARAM_CITY:
            if (!skill->allow_weather || !memchr(call->city, 0, sizeof(call->city)))
                return failure(out, cap, "invalid_call");
            arg->type = QR_LUA_STRING;
            arg->text = call->city;
            break;
#endif
        case SKILL_PARAM_ENUM:
            arg->type = QR_LUA_STRING;
            arg->text = skill_manifest_enum(skill, i, arg->number);
            if (!arg->text) return failure(out, cap, "invalid_call");
            break;
        default: return failure(out, cap, "invalid_call");
        }
    }
    qr_lua_result_t result = {0};
    if (!skill_view_live(view)) return failure(out, cap, "skill_revoked");
    const char *error =
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        skill->allow_weather ? qr_lua_run_weather(view, args, count, call->access, &result) :
#endif
        qr_lua_run_bundle(view, args, count, &result);
#else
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
#endif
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
#if defined(S31_WAVE3) && S31_WAVE3 == 1
    if (!skill_view_live(view)) {
        error = "skill_revoked";
        goto finish;
    }
#endif
    if (result.set_light && (!skill->allow_light || !light ||
                             !light(result.red, result.green, result.blue))) {
        error = "light_failed";
    }

finish:
#if defined(S31_WAVE3) && S31_WAVE3 == 1
    if (!skill_view_live(view)) error = "skill_revoked";
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    if (!error && result.set_guard) {
        qr_skill_access_t *job = call->access;
        if (!skill->allow_wake_guard || !job || !job->current) error = "wake_guard_denied";
        else if (!job->current(job->ctx)) error = "cancelled";
        else job->strict_view = qr_wake_guard_set(result.guard_minutes > 0, result.guard_minutes) > 0 ? view : NULL;
    }
#endif
#endif
#ifdef ESP_PLATFORM
    ESP_LOGI("qwen_skill", "name=%s ok=%d peak_bytes=%zu", skill->name, !error, result.peak_bytes);
#endif
    return error ? failure(out, cap, error) : true;
}

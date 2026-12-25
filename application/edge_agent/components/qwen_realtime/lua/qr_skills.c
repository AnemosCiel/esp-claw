// SPDX-License-Identifier: Apache-2.0
#include "qr_skills.h"
#include "qr_lua.h"

#include <stdio.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

#include "cJSON.h"

enum { LIST_SKILLS = 1, FIRST_SKILL = 2, SYSTEM_RESERVED = 5 };
#include "qr_config.h"
#include "qr_wake_guard.h"
_Static_assert(SKILL_REGISTRY_MAX + SYSTEM_RESERVED == 19, "tool allocation");
_Static_assert(SKILL_BUILTIN_MAX == 9 && SKILL_USER_MAX == 5, "registry allocation");
// At 14 offered skills, projecting each JSON function down to name and
// description removes at least its envelope and the empty object schema.
enum { ENVELOPE = sizeof("{\"type\":\"function\",\"function\":}") - 1 +
                  sizeof(",\"parameters\":{\"type\":\"object\",\"properties\":{},"
                         "\"required\":[],\"additionalProperties\":false}") - 1 };
_Static_assert(sizeof("{\"ok\":true,\"skills\":[]}") + 5 + QR_TOOLS_MAX_BYTES -
               QR_SYSTEM_TOOLS_MIN_BYTES - SKILL_REGISTRY_MAX * ENVELOPE <= QR_SKILL_OUTPUT_CAP,
               "full catalog output too small");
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
        if (!skill_manifest_args_text(v->manifest, args, length, &call.present, call.values, call.text))
            return false;
        if (v->manifest->allow_weather && call.text[0]) {
            char normalized[64];
            if (!qr_city_normalize(call.text, normalized)) return false;
            strcpy(call.text, normalized); // Normalization only strips surrounding whitespace.
        }
        call.id = FIRST_SKILL + i;
        *out = call;
        return true;
    }
    return false;
}

bool qr_skill_equal(const qr_skill_call_t *a, const qr_skill_call_t *b)
{
    return a && b && a->id == b->id && a->present == b->present &&
           a->set.snapshot == b->set.snapshot && a->set.offered == b->set.offered &&
           !strncmp(a->text, b->text, sizeof(a->text)) &&
           !memcmp(a->values, b->values, sizeof(a->values));
}

static bool failure(char *out, size_t cap, const char *code)
{
    // VM errors are fixed identifiers, never raw exception strings.
    int n = snprintf(out, cap, "{\"ok\":false,\"error\":\"%s\"}", code);
    if (n < 0 || (size_t)n >= cap) out[0] = '\0';
    return false;
}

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

bool qr_skill_invoke(const qr_skill_call_t *call, bool (*light)(uint8_t, uint8_t, uint8_t),
                     char *out, size_t cap)
{
    if (!out || !cap) return false;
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
        case SKILL_PARAM_TEXT:
            if ((!skill->allow_weather && !skill->allow_timer) || !memchr(call->text, 0, sizeof(call->text)))
                return failure(out, cap, "invalid_call");
            arg->type = QR_LUA_STRING;
            arg->text = call->text;
            break;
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
        (skill->allow_weather || skill->allow_timer) ? qr_lua_run_trusted(view, args, count, call->access, &result) :
        qr_lua_run_bundle(view, args, count, &result);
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
    if (!skill_view_live(view)) {
        error = "skill_revoked";
        goto finish;
    }
    if (result.set_light && (!skill->allow_light || !light ||
                             !light(result.red, result.green, result.blue))) {
        error = "light_failed";
    }

finish:
    if (!skill_view_live(view)) error = "skill_revoked";
    if (!error && result.set_guard) {
        qr_skill_access_t *job = call->access;
        if (!skill->allow_wake_guard || !job || !job->current) error = "wake_guard_denied";
        else if (!job->current(job->ctx)) error = "cancelled";
        else job->strict_view = qr_wake_guard_set(result.guard_minutes > 0, result.guard_minutes) > 0 ? view : NULL;
    }
#ifdef ESP_PLATFORM
    ESP_LOGI("qwen_skill", "name=%s ok=%d peak_bytes=%zu", skill->name, !error, result.peak_bytes);
#endif
    return error ? failure(out, cap, error) : true;
}

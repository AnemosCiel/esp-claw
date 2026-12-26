// SPDX-License-Identifier: Apache-2.0
#include "qr_skills.h"
#include "qr_lua.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "engine.h"

enum { LIST_SKILLS = 1, FIRST_SKILL = 2 };
_Static_assert(SKILL_REGISTRY_MAX == 16, "offered mask size");

static const skill_view_t *live_view(const qr_skill_set_t *set, size_t i)
{
    if (!set->snapshot || i >= SKILL_REGISTRY_MAX) return NULL;
    const skill_view_t *view = skill_snapshot_at(set->snapshot, i);
    return view && view->header.json && view->source && view->size && skill_view_live(view) ? view : NULL;
}

bool qr_skills_append(qr_skill_set_t *set, char *dst, size_t cap, size_t budget, bool history)
{
    if (!dst || !cap || budget > QR_TOOLS_MAX_BYTES) return false;
    if (!set) {
        *dst = 0;
        return true;
    }
    set->offered = 0;
    uint16_t offered = 0;
    size_t used = 0;
    size_t count = set->snapshot ? skill_snapshot_count(set->snapshot) : 0;
    for (size_t i = 0; i < count && i < SKILL_REGISTRY_MAX; ++i) {
        const skill_view_t *v = live_view(set, i);
        if (!v) continue;
        size_t bytes = strlen(v->tool);
        if (bytes >= budget - used || bytes + 1 >= cap - used) {
            if (history && bytes < budget - used) return false;
            ESP_LOGW("qwen_skill", "tools truncated at %s, used=%zu", v->name, used);
            break;
        }
        memcpy(dst + used + 1, v->tool, bytes);
        dst[used] = ',';
        used += bytes + 1;
        offered |= 1u << i;
    }
    if (count > SKILL_REGISTRY_MAX) ESP_LOGW("qwen_skill", "16 skill limit, enabled=%zu", count);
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
        if (!v || strcmp(name + 6, v->name)) continue;
        cJSON *obj = s31_json_parse(args, length, 256, 8, 64);
        bool valid = skill_args_valid(v->header.json, obj);
        cJSON_Delete(obj);
        if (!valid) return false;
        memcpy(call.args, args, length + 1);
        call.id = FIRST_SKILL + i;
        *out = call;
        return true;
    }
    return false;
}

bool qr_skill_equal(const qr_skill_call_t *a, const qr_skill_call_t *b)
{
    return a && b && a->id == b->id && a->set.snapshot == b->set.snapshot &&
           a->set.offered == b->set.offered && !strcmp(a->args, b->args);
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
                         used == sizeof(prefix) - 1 ? "" : ",", v->name);
        if (n < 0 || (size_t)n >= cap - used) goto small;
        used += (size_t)n;
        cJSON *desc = cJSON_GetObjectItemCaseSensitive(v->header.json, "desc");
        if (!cJSON_PrintPreallocated(desc, out + used, (int)(cap - used), false)) goto small;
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
    if (!call || !result || !cap || qr_skill_live(call)) return false;
    if (call->id == LIST_SKILLS) {
        call->set.offered = live_mask(&call->set);
        listing(call->set, result, cap);
    } else {
        failure(result, cap, "skill_revoked");
    }
    return true;
}

bool qr_skill_invoke(const qr_skill_call_t *call, char *out, size_t cap)
{
    if (!out || !cap) return false;
    if (call && call->id == LIST_SKILLS) return listing(call->set, out, cap);
    const skill_view_t *view = bound_view(call);
    if (!view) return failure(out, cap, "invalid_call");
    cJSON *args = s31_json_parse(call->args, strlen(call->args), 256, 8, 64);
    if (!args) return failure(out, cap, "invalid_args");
    qr_lua_result_t result;
    const qr_lua_input_t input = {
        .name = view->name, .source = view->source, .size = view->size,
        .grants = view->header.grants, .args = args, .snapshot = call->set.snapshot,
        .view = view, .access = call->access, .epoch = engine_voice_epoch(),
    };
    const char *error = qr_lua_run(&input, &result);
    cJSON_Delete(args);
    if (!skill_view_live(view)) error = "skill_revoked";
    ESP_LOGI("qwen_skill", "name=%s ok=%d peak_bytes=%zu", view->name, !error, result.peak_bytes);
    if (error) return failure(out, cap, error);
    if (strlen(result.text) >= cap) return failure(out, cap, "output_too_small");
    strcpy(out, result.text);
    return true;
}

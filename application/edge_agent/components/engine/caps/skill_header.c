// SPDX-License-Identifier: Apache-2.0
#include "skill_header.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "engine.h"

const char *const claw_cap_names[] = {
    "led", "audio", "timer", "kv", "net", "fs", "gpio", "pwm", "adc",
    "i2c", "spi", "uart", "rmt", "pcnt", "can"
};

bool skill_name_valid(const char *name)
{
    if (!name || *name < 'a' || *name > 'z') return false;
    size_t n = strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789_");
    return n <= ENGINE_SCRIPT_MAX && !name[n];
}

size_t skill_skip_bom(const char *src, size_t size)
{
    return size >= 3 && !memcmp(src, "\xef\xbb\xbf", 3) ? 3 : 0;
}

#define field cJSON_GetObjectItemCaseSensitive

static bool contains(const cJSON *list, const char *key)
{
    const cJSON *item;
    cJSON_ArrayForEach(item, list)
        if (cJSON_IsString(item) && !strcmp(item->valuestring, key)) return true;
    return false;
}

static bool valid_param(const cJSON *p)
{
    const char *type = cJSON_GetStringValue(field(p, "type"));
    const cJSON *desc = field(p, "desc"), *values = field(p, "enum");
    const cJSON *min = field(p, "min"), *max = field(p, "max");
    if (!cJSON_IsObject(p) || !*p->string || !type || (desc && !cJSON_IsString(desc))) return false;
    bool numeric = !strcmp(type, "integer") || !strcmp(type, "number");
    if (!numeric && strcmp(type, "string") && strcmp(type, "boolean")) return false;
    if ((min && (!numeric || !cJSON_IsNumber(min))) || (max && (!numeric || !cJSON_IsNumber(max))) ||
        (min && max && min->valuedouble > max->valuedouble)) return false;
    if (values) {
        if (strcmp(type, "string") || !cJSON_IsArray(values) || !values->child) return false;
        const cJSON *v;
        cJSON_ArrayForEach(v, values) if (!cJSON_IsString(v)) return false;
    }
    return true;
}

static bool validate(skill_header_t *h)
{
    const cJSON *root = h->json, *p;
    const char *desc = cJSON_GetStringValue(field(root, "desc"));
    const cJSON *params = field(root, "params"), *required = field(root, "required");
    const cJSON *caps = field(root, "caps"), *enabled = field(root, "enabled");
    if (!cJSON_IsObject(root) || !desc || !*desc || strlen(desc) > 256 ||
        (params && (!cJSON_IsObject(params) || cJSON_GetArraySize(params) > 8)) ||
        (required && !cJSON_IsArray(required)) || (caps && !cJSON_IsArray(caps)) ||
        (enabled && !cJSON_IsBool(enabled))) return false;
    cJSON_ArrayForEach(p, params) if (!valid_param(p)) return false;
    cJSON_ArrayForEach(p, required)
        if (!cJSON_IsString(p) || !field(params, p->valuestring)) return false;
    cJSON_ArrayForEach(p, caps) {
        if (!cJSON_IsString(p)) return false;
        unsigned i = 0;
        while (i < CLAW_CAP_COUNT && strcmp(p->valuestring, claw_cap_names[i])) ++i;
        if (i == CLAW_CAP_COUNT) return false;
        h->grants |= 1u << i;
    }
    h->enabled = !cJSON_IsFalse(enabled);
    return true;
}

const char *skill_header_parse(const char *src, size_t size, skill_header_t *out)
{
    *out = (skill_header_t){0};
    if (!size || size > ENGINE_SOURCE_MAX || !s31_utf8(src, size)) return "invalid_source";
    const char *p = src + skill_skip_bom(src, size), *end = src + size;
    out->grants = CLAW_HARDWARE; // Plain main scripts only. Libraries inherit the caller VM.
    static const char marker[] = "--[[@skill";
    for (;;) {
        while (p < end && strchr(" \r\n\t\v\f", *p)) ++p;
        if ((size_t)(end - p) >= sizeof(marker) - 1 && !memcmp(p, marker, sizeof(marker) - 1)) break;
        if (end - p < 2 || memcmp(p, "--", 2)) return NULL;
        p += 2;
        if (p < end && *p == '[') {
            const char *q = p + 1;
            while (q < end && *q == '=') ++q;
            if (q < end && *q == '[') return NULL; // Not a single-line comment.
        }
        while (p < end && *p != '\r' && *p != '\n') ++p;
    }
    out->grants = 0;
    p += sizeof(marker) - 1;
    const char *close = p;
    while (end - close >= 2 && (close[0] != ']' || close[1] != ']')) ++close;
    if (end - close < 2) return "invalid_skill_header";
    out->json = s31_json_parse(p, close - p, ENGINE_SOURCE_MAX, 8, ENGINE_SOURCE_MAX / 2);
    if (validate(out)) return NULL;
    cJSON_Delete(out->json);
    *out = (skill_header_t){0};
    return "invalid_skill_header";
}

bool skill_args_valid(const cJSON *header, const cJSON *args)
{
    if (!cJSON_IsObject(args)) return false;
    if (!header) return true;
    const cJSON *params = field(header, "params"), *v;
    cJSON_ArrayForEach(v, field(header, "required"))
        if (!field(args, v->valuestring)) return false;
    cJSON_ArrayForEach(v, args) {
        const cJSON *p = field(params, v->string);
        if (!p) return false;
        const char *type = field(p, "type")->valuestring;
        if (!strcmp(type, "string")) {
            const cJSON *values = field(p, "enum");
            if (!cJSON_IsString(v) || (values && !contains(values, v->valuestring))) return false;
        } else if (!strcmp(type, "boolean")) {
            if (!cJSON_IsBool(v)) return false;
        } else {
            const cJSON *min = field(p, "min"), *max = field(p, "max");
            if (!cJSON_IsNumber(v) || (!strcmp(type, "integer") && trunc(v->valuedouble) != v->valuedouble) ||
                (min && v->valuedouble < min->valuedouble) || (max && v->valuedouble > max->valuedouble))
                return false;
        }
    }
    return true;
}

char *skill_tool_json(const char *name, const cJSON *header)
{
    char id[sizeof("skill_") + ENGINE_SCRIPT_MAX];
    snprintf(id, sizeof(id), "skill_%s", name);
    cJSON *tool = cJSON_CreateObject(), *fn, *schema, *props;
    char *json = NULL;
    if (!cJSON_AddStringToObject(tool, "type", "function") ||
        !(fn = cJSON_AddObjectToObject(tool, "function")) ||
        !cJSON_AddStringToObject(fn, "name", id) ||
        !cJSON_AddStringToObject(fn, "description", field(header, "desc")->valuestring) ||
        !(schema = cJSON_AddObjectToObject(fn, "parameters")) ||
        !cJSON_AddStringToObject(schema, "type", "object") ||
        !(props = cJSON_AddObjectToObject(schema, "properties"))) goto done;
    const cJSON *p, *required = field(header, "required");
    cJSON_ArrayForEach(p, field(header, "params")) {
        cJSON *item = cJSON_AddObjectToObject(props, p->string);
        static const char *const src[] = {"type", "desc", "enum", "min", "max"};
        static const char *const dst[] = {"type", "description", "enum", "minimum", "maximum"};
        for (unsigned i = 0; i < 5; ++i) {
            cJSON *v = field(p, src[i]);
            if (v && !cJSON_AddItemReferenceToObject(item, dst[i], v)) goto done;
        }
    }
    if (required ? !cJSON_AddItemReferenceToObject(schema, "required", (cJSON *)required)
                 : !cJSON_AddArrayToObject(schema, "required")) goto done;
    if (cJSON_AddFalseToObject(schema, "additionalProperties")) json = cJSON_PrintUnformatted(tool);
done:
    cJSON_Delete(tool);
    return json;
}

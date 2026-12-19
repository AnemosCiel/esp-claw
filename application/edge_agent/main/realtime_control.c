// SPDX-License-Identifier: Apache-2.0
#include "realtime_control.h"

#include <stdio.h>
#include <string.h>
#include "cJSON.h"

static bool identifier(const char *value)
{
    static const char allowed[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.:";
    return value && *value && strlen(value) <= 48 && !value[strspn(value, allowed)];
}

// Bound cJSON recursion and allocation before parsing. The v1 envelope has
// exactly one number (the integer version), all other values are ASCII strings,
// objects or the parts array. Reject escaped NUL before C string conversion.
static bool envelope(const char *line)
{
    int depth = 0, separators = 0;
    bool quoted = false;
    for (const char *p = line; *p; ++p) {
        if (*p == '"') quoted = !quoted;
        else if (quoted) {
            if ((unsigned char)*p < 32 || (unsigned char)*p >= 127) return false;
            if (*p == '\\') {
                if (!*++p) return false;
                if (*p == 'u') {
                    if (strspn(p + 1, "0123456789abcdefABCDEF") < 4 ||
                        !strncmp(p + 1, "0000", 4)) return false;
                    p += 4;
                }
            }
        } else if (*p == '{' || *p == '[') {
            if (++depth > 3) return false;
        } else if (*p == '}' || *p == ']') {
            if (--depth < 0) return false;
        } else if (*p == ',') {
            if (++separators > 32) return false;
        } else if (*p >= '0' && *p <= '9') {
            if (*p == '0' && p[1] >= '0' && p[1] <= '9') return false;
            p += strspn(p, "0123456789") - 1;
        } else if (!strchr(" \t:\r", *p)) return false;
    }
    return !quoted && !depth;
}

static bool valid_utf8(const unsigned char *p)
{
    while (*p) {
        unsigned c = *p++;
        if (c < 128) continue;
        if (c < 0xc2 || c > 0xf4 || (c == 0xe0 && *p < 0xa0) ||
            (c == 0xed && *p >= 0xa0) || (c == 0xf0 && *p < 0x90) ||
            (c == 0xf4 && *p >= 0x90)) return false;
        for (int i = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3; i; --i)
            if ((*p++ & 0xc0) != 0x80) return false;
    }
    return true;
}

static bool decode_parts(const cJSON *parts, char *out)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!cJSON_IsArray(parts)) return false;
    size_t used = 0;
    for (const cJSON *item = parts->child; item; item = item->next) {
        const char *part = cJSON_GetStringValue(item);
        size_t n = part ? strlen(part) : 0;
        if (!n || n > 120 || n % 4 || (item->next && n != 120)) return false;
        for (size_t i = 0; i < n; i += 4) {
            const char *q = part + i;
            unsigned bytes = 3 - (q[3] == '=') - (q[2] == '=');
            if (bytes < 3 && (item->next || i + 4 != n)) return false;
            uint32_t word = 0;
            for (unsigned j = 0; j < 4; ++j) {
                word <<= 6;
                if (j > bytes) {
                    if (q[j] != '=') return false;
                } else {
                    const char *v = strchr(alphabet, q[j]);
                    if (!v) return false;
                    word |= (unsigned)(v - alphabet);
                }
            }
            if ((bytes == 1 && (word & 65535)) || (bytes == 2 && (word & 255)) ||
                used + bytes > CONTROL_COMMAND_MAX) return false;
            for (unsigned j = 0; j < bytes; ++j)
                out[used++] = (char)(word >> (16 - 8 * j));
        }
    }
    out[used] = 0;
    return used && !memchr(out, 0, used) && !strpbrk(out, "\r\n") &&
           valid_utf8((const unsigned char *)out);
}

static const char *dispatch(control_session_t *s, const cJSON *request, const char *id,
                            char *result, size_t cap)
{
    if (!request) return "INVALID_JSON";
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(request, "v");
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "method"));
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(request, "params");
    // Exact field counts and mandatory names also exclude duplicate keys.
    if (!cJSON_IsObject(request) || cJSON_GetArraySize(request) != 4 || !id ||
        !identifier(method) || !cJSON_IsNumber(v) || !cJSON_IsObject(params))
        return "INVALID_REQUEST";
    if (v->valuedouble != 1) return "UNSUPPORTED_VERSION";
    if (!strcmp(method, "device.info")) {
        if (params->child) return "INVALID_PARAMS";
        snprintf(result, cap, "{\"phase\":\"local\",\"firmware\":\"esp-claw\",\"code\":\"%s\"}",
                 s->ops.device_code);
        return NULL;
    }
    if (strcmp(method, "fleet.command")) return "UNKNOWN_METHOD";
    if (cJSON_GetArraySize(params) != 1 ||
        !decode_parts(cJSON_GetObjectItemCaseSensitive(params, "parts"), s->input))
        return "INVALID_PARAMS";
    if (s->ops.lock && !s->ops.lock()) return "BUSY";
    const char *err = lua_command(&s->upload, s->input, s->ops.workspace, result, cap);
    if (s->ops.unlock) s->ops.unlock();
    if (err) snprintf(result, cap, "{\"error\":\"%s\"}", err);
    return NULL;
}

static bool respond(control_session_t *s)
{
    s->input[s->used] = 0;
    cJSON *request = !s->discard && envelope(s->input) ?
                     cJSON_ParseWithOpts(s->input, NULL, true) : NULL;
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "request_id"));
    if (!identifier(id)) id = NULL;
    char *out = s->output;
    size_t start = (size_t)snprintf(out, sizeof(s->output), "{\"v\":1,\"request_id\":%s%s%s,",
                                    id ? "\"" : "", id ? id : "null", id ? "\"" : "");
    static const char ok[] = "\"ok\":true,\"result\":";
    strcpy(out + start, ok);
    size_t prefix = start + sizeof(ok) - 1;
    const char *error = s->discard ? s->discard :
        dispatch(s, request, id, out + prefix, CONTROL_RESPONSE_MAX - prefix);
    cJSON_Delete(request);
    if (error) {
        memset(&s->upload, 0, sizeof(s->upload));
        snprintf(out + start, sizeof(s->output) - start,
                 "\"ok\":false,\"error\":{\"code\":\"%s\",\"message\":\"%s\"}", error, error);
    }
    size_t size = strlen(out);
    memcpy(out + size, "}\n", 3);
    return s->ops.send(s->ops.ctx, out, size + 2);
}

void control_close(control_session_t *s)
{
    if (s) memset(s, 0, sizeof(*s));
}

bool control_open(control_session_t *s, control_transport_t transport, bool authorized,
                  const control_ops_t *ops)
{
    control_close(s);
    if (!s || !authorized || (unsigned)transport > CONTROL_WIFI || !ops || !ops->send ||
        (ops->lock == NULL) != (ops->unlock == NULL) ||
        !ops->workspace || !ops->device_code || strlen(ops->device_code) != 64 ||
        strspn(ops->device_code, "0123456789abcdef") != 64) return false;
    s->ops = *ops;
    s->transport = transport;
    return true;
}

bool control_feed(control_session_t *s, const void *data, size_t len, uint32_t now_ms)
{
    if (!s || !s->ops.send || (!data && len)) return false;
    if (now_ms - s->last_ms >= CONTROL_TIMEOUT_MS) {
        s->used = 0;
        memset(&s->upload, 0, sizeof(s->upload));
        s->last_ms = now_ms;
    }
    if (len) s->last_ms = now_ms;
    const char *bytes = data;
    for (size_t i = 0; i < len; ++i) {
        if (bytes[i] == '\n') {
            if ((s->discard || s->used) && !respond(s)) {
                control_close(s);
                return false;
            }
            s->used = 0;
            s->discard = NULL;
        } else if (!bytes[i]) {
            s->discard = "INVALID_JSON";
        } else if (s->used == CONTROL_REQUEST_MAX) {
            s->discard = "REQUEST_TOO_LARGE";
        } else if (!s->discard) {
            s->input[s->used++] = bytes[i];
        }
    }
    return true;
}

// SPDX-License-Identifier: Apache-2.0
#include "ctrl_wire.h"

#include <stdint.h>
#include <string.h>

// The native link's envelope has only four fields, one optional array and
// ASCII-only tokens. Parsing this exact grammar keeps RX independent of the
// cJSON lock (which may be busy decoding a tool update or a profile).
typedef struct {
    const char *p, *end;
} cursor_t;

static void spaces(cursor_t *s)
{
    while (s->p < s->end && (*s->p == ' ' || *s->p == '\t' || *s->p == '\r')) ++s->p;
}

static bool take(cursor_t *s, char c)
{
    spaces(s);
    if (s->p == s->end || *s->p != c) return false;
    ++s->p;
    return true;
}

static int hex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool token(cursor_t *s, char *out, size_t cap)
{
    if (!take(s, '"')) return false;
    size_t used = 0;
    while (s->p < s->end) {
        unsigned c = (unsigned char)*s->p++;
        if (c == '"') {
            out[used] = 0;
            return true;
        }
        if (c == '\\') {
            if (s->p == s->end) return false;
            c = (unsigned char)*s->p++;
            if (c == 'u') {
                if (s->end - s->p < 4) return false;
                c = 0;
                for (unsigned i = 0; i < 4; ++i) {
                    int digit = hex(*s->p++);
                    if (digit < 0) return false;
                    c = (c << 4) | (unsigned)digit;
                }
            } else if (c != '/' && c != '\\' && c != '"') {
                return false;
            }
        }
        if (c < 0x20 || c > 0x7e || used + 1 >= cap) return false;
        out[used++] = (char)c;
    }
    return false;
}

static bool identifier(const char *s)
{
    static const char allowed[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.:";
    return *s && !s[strspn(s, allowed)];
}

static bool utf8(const unsigned char *s, size_t n)
{
    const unsigned char *end = s + n;
    while (s < end) {
        unsigned c = *s++;
        if (!c || c == '\r' || c == '\n') return false;
        if (c < 0x80) continue;
        int tail = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        if (c < 0xc2 || c > 0xf4 || end - s < tail ||
            (c == 0xe0 && *s < 0xa0) || (c == 0xed && *s >= 0xa0) ||
            (c == 0xf0 && *s < 0x90) || (c == 0xf4 && *s >= 0x90)) return false;
        while (tail--) if ((*s++ & 0xc0) != 0x80) return false;
    }
    return true;
}

static int base64(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

static bool parts(cursor_t *s, char *out)
{
    if (!take(s, '[')) return false;
    size_t used = 0;
    for (;;) {
        char word[121];
        if (!token(s, word, sizeof(word))) return false;
        size_t n = strlen(word);
        bool more = take(s, ',');
        if (!n || n % 4 || (more && n != 120)) return false;
        for (size_t i = 0; i < n; i += 4) {
            const char *q = word + i;
            unsigned bytes = 3 - (q[3] == '=') - (q[2] == '=');
            if (bytes < 3 && (more || i + 4 != n)) return false;
            uint32_t v = 0;
            for (unsigned j = 0; j < 4; ++j) {
                v <<= 6;
                if (j <= bytes) {
                    int digit = base64((unsigned char)q[j]);
                    if (digit < 0) return false;
                    v |= (unsigned)digit;
                } else if (q[j] != '=') {
                    return false;
                }
            }
            if ((bytes == 1 && (v & 0xffff)) || (bytes == 2 && (v & 0xff)) ||
                used + bytes > CTRL_COMMAND_MAX) return false;
            for (unsigned j = 0; j < bytes; ++j) out[used++] = (char)(v >> (16 - 8 * j));
        }
        if (!more) break;
    }
    out[used] = 0;
    return take(s, ']') && utf8((const unsigned char *)out, used);
}

static bool parameters(cursor_t *s, char *out)
{
    char key[6];
    if (!take(s, '{')) return false;
    if (take(s, '}')) {
        *out = 0;
        return true;
    }
    return token(s, key, sizeof(key)) && !strcmp(key, "parts") && take(s, ':') &&
           parts(s, out) && take(s, '}');
}

const char *ctrl_wire_decode(const char *line, size_t len, ctrl_request_t *req)
{
    req->id[0] = req->command[0] = 0;
    if (len > CTRL_LINE_MAX) return "REQUEST_TOO_LARGE";
    if (!line || !len || memchr(line, 0, len)) return "INVALID_JSON";
    cursor_t s = {line, line + len};
    if (!take(&s, '{')) return "INVALID_JSON";
    char method[CTRL_ID_MAX + 1] = {0};
    unsigned seen = 0;
    bool supported = false;
    for (int i = 0; i < 4; ++i) {
        char key[sizeof("request_id")];
        if (i && !take(&s, ',')) return "INVALID_REQUEST";
        if (!token(&s, key, sizeof(key)) || !take(&s, ':')) return "INVALID_REQUEST";
        unsigned bit = !strcmp(key, "v") ? 1u : !strcmp(key, "request_id") ? 2u :
                       !strcmp(key, "method") ? 4u : !strcmp(key, "params") ? 8u : 0u;
        if (!bit || (seen & bit)) return "INVALID_REQUEST";
        seen |= bit;
        if (bit == 1) {
            spaces(&s);
            const char *v = s.p;
            while (s.p < s.end && *s.p >= '0' && *s.p <= '9') ++s.p;
            if (s.p == v || s.p - v > 10 || (*v == '0' && s.p - v != 1)) return "INVALID_JSON";
            supported = s.p - v == 1 && *v == '1';
        } else if (bit == 2) {
            // Publish the id only after validation: error responses must never
            // interpolate a partially decoded string.
            char id[sizeof(req->id)];
            if (!token(&s, id, sizeof(id)) || !identifier(id)) return "INVALID_REQUEST";
            strcpy(req->id, id);
        } else if (bit == 4) {
            if (!token(&s, method, sizeof(method)) || !identifier(method)) return "INVALID_REQUEST";
        } else if (!parameters(&s, req->command)) {
            return "INVALID_PARAMS";
        }
    }
    if (!take(&s, '}')) return "INVALID_REQUEST";
    spaces(&s);
    if (s.p != s.end) return "INVALID_JSON";
    if (!supported) return "UNSUPPORTED_VERSION";
    if (!strcmp(method, "device.info")) return *req->command ? "INVALID_PARAMS" : NULL;
    if (strcmp(method, "fleet.command")) return "UNKNOWN_METHOD";
    return *req->command ? NULL : "INVALID_PARAMS";
}

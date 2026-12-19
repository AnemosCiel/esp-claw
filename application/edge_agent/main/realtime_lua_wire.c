// SPDX-License-Identifier: Apache-2.0
#include "realtime_lua_wire.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const char *token;
    bool (*send)(const char *);
    unsigned count;
} reply_t;

static bool reply(reply_t *r, const char *kind, const char *value)
{
    char line[LUA_WIRE_LINE];
    int n = snprintf(line, sizeof(line), "@SL1 %s %s %s", r->token, kind, value);
    return n > 0 && (size_t)n < sizeof(line) && r->send(line);
}

static bool item(bool library, const char *stem, void *ctx)
{
    reply_t *r = ctx;
    ++r->count;
    return reply(r, library ? "I L" : "I S", stem);
}

static void number(reply_t *r, const char *kind, unsigned value)
{
    char text[12];
    snprintf(text, sizeof(text), "%u", value);
    reply(r, kind, text);
}

// Same CRC-32 as zlib. Cover destination and payload, including every newline.
static uint32_t checksum(const lua_wire_t *w)
{
    char header[QR_SCRIPT_NAME_MAX + 4];
    int size = snprintf(header, sizeof(header), "%c %s\n", w->library ? 'L' : 'S', w->stem);
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < (size_t)size + w->used; ++i) {
        crc ^= (unsigned char)(i < (size_t)size ? header[i] : w->source[i - size]);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
        }
    }
    return ~crc;
}

static bool begin(lua_wire_t *w, const char *token, const char *args)
{
    if ((*args != 'S' && *args != 'L') || args[1] != ' ') return false;
    const char *name = args + 2;
    if (*name < 'a' || *name > 'z' || strlen(name) > QR_SCRIPT_NAME_MAX ||
        name[strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789_")]) return false;
    w->library = *args == 'L';
    strcpy(w->stem, name);
    strcpy(w->token, token);
    w->used = 0;
    return true;
}

static bool append(lua_wire_t *w, const char *data)
{
    static const char digits[] = "0123456789abcdef";
    size_t n = strlen(data);
    if (!n || n > 64 || n % 2 || n / 2 > sizeof(w->source) - w->used ||
        strspn(data, digits) != n) return false;
    for (size_t i = 0; i < n; i += 2) {
        unsigned hi = (unsigned)(strchr(digits, data[i]) - digits);
        unsigned lo = (unsigned)(strchr(digits, data[i + 1]) - digits);
        w->source[w->used++] = (char)((hi << 4) | lo);
    }
    return true;
}

void lua_wire_line(lua_wire_t *w, char *line, const char *(*workspace)(const char **root),
                   bool (*send)(const char *line))
{
    if (strncmp(line, "@SL1 ", 5) || strlen(line) >= LUA_WIRE_LINE) return;
    char *token = line + 5;
    if (strspn(token, "0123456789abcdef") != 8 || token[8] != ' ') return;
    token[8] = 0;
    reply_t r = {.token = token, .send = send};
    const char *op = token + 9;
    const char *root = NULL, *error;
    if (!strcmp(op, "L")) {
        w->token[0] = 0;
        error = workspace(&root);
        if (!error) error = qr_script_list(root, item, &r);
        if (error) reply(&r, "ERR", error);
        else number(&r, "OK", r.count);
        return;
    }
    if (!strncmp(op, "B ", 2) && begin(w, token, op + 2)) {
        number(&r, "NEXT", 0);
        return;
    }
    if (!strcmp(w->token, token)) {
        char prefix[20];
        int n = snprintf(prefix, sizeof(prefix), "%c %u ", *op, (unsigned)w->used);
        if (*op == 'D' && !strncmp(op, prefix, n) && append(w, op + n)) {
            number(&r, "NEXT", (unsigned)w->used);
            return;
        }
        w->token[0] = 0;
        if (*op == 'E' && w->used && !strncmp(op, prefix, n)) {
            char crc[9];
            snprintf(crc, sizeof(crc), "%08x", (unsigned)checksum(w));
            if (!strcmp(op + n, crc)) {
                error = workspace(&root);
                if (!error) error = qr_script_save(root, w->library, w->stem, w->source, w->used);
                if (error) reply(&r, "ERR", error);
                else number(&r, "OK", (unsigned)w->used);
                return;
            }
        }
    }
    reply(&r, "ERR", "bad_frame");
}

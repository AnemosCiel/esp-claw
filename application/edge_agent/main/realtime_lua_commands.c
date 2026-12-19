// SPDX-License-Identifier: Apache-2.0
#include "realtime_lua_commands.h"

#include <stdio.h>
#include <string.h>

static bool decimal(const char *s, size_t *value)
{
    size_t n = 0;
    if (!*s) return false;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return false;
        n = n * 10 + (unsigned)(*s - '0');
        if (n > QR_SCRIPT_MAX) return false;
    }
    *value = n;
    return true;
}

static int nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// EdgeCraft uses binascii.crc32 over the original source bytes alone.
static uint32_t checksum(const lua_upload_t *u)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < u->used; ++i) {
        crc ^= (unsigned char)u->source[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
    }
    return ~crc;
}

typedef struct {
    bool library, comma;
    char *out;
    size_t left;
} catalog_t;

static bool item(bool library, const char *stem, void *ctx)
{
    catalog_t *list = ctx;
    if (list->library != library) return true;
    // Store names contain only ASCII letters, digits and underscores.
    int n = snprintf(list->out, list->left, "%s\"%s\"", list->comma ? "," : "", stem);
    if (n < 0 || (size_t)n >= list->left) return false;
    list->out += n;
    list->left -= (size_t)n;
    list->comma = true;
    return true;
}

static const char *catalog(const char *root, bool library, char *out, size_t cap)
{
    const char *prefix = library ? "{\"libraries\":[" : "{\"selected\":\"\",\"scripts\":[";
    size_t n = strlen(prefix);
    if (cap < n + 3) return "response_too_large";
    memcpy(out, prefix, n);
    catalog_t list = {library, false, out + n, cap - n};
    const char *err = qr_script_list(root, item, &list);
    if (err) return !strcmp(err, "cancelled") ? "response_too_large" : err;
    if (list.left < 3) return "response_too_large";
    memcpy(list.out, "]}", 3);
    return NULL;
}

static const char *begin(lua_upload_t *u, bool library, char **args)
{
    const char *err = qr_script_check_name(args[0]);
    if (err) return err;
    if (!decimal(args[1], &u->length) || !u->length) return "invalid_length";
    if (strlen(args[2]) != 8) return "invalid_crc";
    u->crc = 0;
    for (int i = 0; i < 8; ++i) {
        int v = nibble(args[2][i]);
        if (v < 0) return "invalid_crc";
        u->crc = (u->crc << 4) | (unsigned)v;
    }
    u->used = 0;
    u->library = library;
    strcpy(u->name, args[0]);
    return NULL;
}

static const char *append(lua_upload_t *u, char **args)
{
    size_t offset;
    if (!decimal(args[0], &offset) || offset != u->used) return "invalid_offset";
    const char *hex = args[1];
    size_t n = strlen(hex);
    if (!n || n > 2048 || n % 2 || n / 2 > u->length - u->used) return "invalid_chunk";
    for (size_t i = 0; i < n; i += 2) {
        int hi = nibble(hex[i]), lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return "invalid_chunk";
        u->source[u->used++] = (char)((hi << 4) | lo);
    }
    return NULL;
}

static const char *dispatch(lua_upload_t *u, char *line, const char *(*workspace)(const char **),
                            char *out, size_t cap)
{
    char *args[5];
    size_t count = 0;
    while (line) {
        if (!*line || *line == ' ' || count == 5) return "invalid_args";
        args[count++] = line;
        line = strchr(line, ' ');
        if (line) *line++ = 0;
    }
    if (count < 2) return "invalid_args";
    bool library = !strcmp(args[0], "lib");
    if (!library && strcmp(args[0], "script")) return "unknown_command";
    const char *op = args[1], *root = NULL, *err;
    if (!strcmp(op, "list")) {
        if (count != 2) return "invalid_args";
        err = workspace(&root);
        return err ? err : catalog(root, library, out, cap);
    }
    if (!strcmp(op, "begin")) {
        if (count != 5) return "invalid_args";
        err = begin(u, library, args + 2);
    } else {
        bool commit = !strcmp(op, "commit");
        if (!commit && strcmp(op, "data")) return "unknown_command";
        if (count != (commit ? 2u : 4u)) return "invalid_args";
        if (!u->length) return "no_upload";
        if (u->library != library) return "upload_type_mismatch";
        if (commit) {
            if (u->used != u->length) return "incomplete_upload";
            if (checksum(u) != u->crc) return "crc_mismatch";
            // Guarantee room for the entire acknowledgement before publishing.
            int n = snprintf(out, cap, "{\"name\":\"%s\",\"source_bytes\":%u}", u->name, (unsigned)u->used);
            if (n < 0 || (size_t)n >= cap) return "response_too_large";
            err = workspace(&root);
            if (!err) err = qr_script_save(root, library, u->name, u->source, u->used);
            if (!err) memset(u, 0, sizeof(*u));
            return err;
        }
        err = append(u, args + 2);
    }
    if (err) return err;
    int n = snprintf(out, cap, "{\"offset\":%u}", (unsigned)u->used);
    return n < 0 || (size_t)n >= cap ? "response_too_large" : NULL;
}

const char *lua_command(lua_upload_t *upload, char *line, const char *(*workspace)(const char **root),
                        char *result, size_t cap)
{
    if (!upload) return "invalid_args";
    const char *err = line && workspace && result && cap
        ? dispatch(upload, line, workspace, result, cap) : "invalid_args";
    if (err) {
        memset(upload, 0, sizeof(*upload));
        if (result && cap) result[0] = 0;
    }
    return err;
}

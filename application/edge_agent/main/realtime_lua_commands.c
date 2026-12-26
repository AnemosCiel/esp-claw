// SPDX-License-Identifier: Apache-2.0
#include "realtime_lua_commands.h"

#include <stdio.h>
#include <string.h>

static int nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// EdgeCraft uses binascii.crc32 over the original source bytes alone.
static uint32_t checksum(const char *source, size_t length)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < length; ++i) {
        crc ^= (unsigned char)source[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
    }
    return ~crc;
}

#include <inttypes.h>
#include <stdarg.h>
#include <strings.h>
#include "engine.h"
#include "skill_registry.h"

enum { PAGE_SIZE = 12, CHUNK_SIZE = 1024 };

static bool number(const char *s, uint64_t *value)
{
    uint64_t n = 0;
    if (!*s) return false;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return false;
        unsigned digit = (unsigned)(*s - '0');
        if (n > (UINT64_MAX - digit) / 10) return false;
        n = n * 10 + digit;
    }
    *value = n;
    return true;
}

typedef struct {
    char *p;
    size_t left;
} response_t;

static bool emit(response_t *r, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(r->p, r->left, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= r->left) return false;
    r->p += n;
    r->left -= (size_t)n;
    return true;
}

// Registry entries have canonical ASCII stems. Leave the object open for read.
static bool metadata(response_t *r, const skill_entry_t *e)
{
    return emit(r, "{\"name\":\"%s\",\"rev\":\"%" PRIu64 "\",\"source_bytes\":%u,"
                "\"crc32\":\"%08" PRIx32 "\"", e->name, e->rev, (unsigned)e->size, e->crc32);
}

static const char *list_files(skill_kind_t kind, char **args, size_t count, response_t r)
{
    uint64_t cursor = 0, rev = 0;
    if (count > 4 || (count >= 3 && (!number(args[2], &cursor) || cursor > SIZE_MAX)) ||
        (count == 4 && !number(args[3], &rev))) return "invalid_args";
    if (cursor && !rev) return "rev_conflict";

    skill_entry_t entries[PAGE_SIZE];
    size_t num, next;
    const char *err = skill_registry_list(kind, (size_t)cursor, rev, entries, PAGE_SIZE,
                                          &num, &next, &rev);
    if (err) return err;
    if (!emit(&r, "{\"items\":[")) return "response_too_large";
    for (size_t i = 0; i < num; ++i) {
        if ((i && !emit(&r, ",")) || !metadata(&r, &entries[i]) || !emit(&r, "}"))
            return "response_too_large";
    }
    const char *key = kind == SKILL_SCRIPT ? "\"selected\":\"\",\"scripts\"" :
                      "\"libraries\"";
    if (!emit(&r, "],\"next\":%u,\"rev\":\"%" PRIu64 "\",%s:[", (unsigned)next, rev, key))
        return "response_too_large";
    for (size_t i = 0; i < num; ++i) {
        if (!emit(&r, "%s\"%s\"", i ? "," : "", entries[i].name)) return "response_too_large";
    }
    return emit(&r, "]}") ? NULL : "response_too_large";
}

static const char *read_file(lua_upload_t *u, skill_kind_t kind, char **args, bool read_data,
                             response_t r)
{
    uint64_t offset = 0, rev = 0;
    if (read_data) {
        if (!number(args[3], &offset)) return "invalid_offset";
        if (!number(args[4], &rev) || !rev) return "invalid_rev";
    }
    // Reads cannot interleave with uploads. Reuse the session buffer, not the worker stack.
    skill_entry_t e;
    const char *err = skill_registry_read(kind, args[2], rev, read_data ? u->source : NULL,
                                          read_data ? sizeof(u->source) : 0, &e);
    if (err) return err;
    if (strcmp(e.name, args[2])) return "invalid_name";
    if (read_data && e.size > sizeof(u->source)) return "entry_too_large";
    if (offset > e.size) return "invalid_offset";
    if (!metadata(&r, &e)) return "response_too_large";
    if (read_data) {
        size_t pos = (size_t)offset;
        size_t bytes = e.size - pos;
        if (bytes > CHUNK_SIZE) bytes = CHUNK_SIZE;
        if (!emit(&r, ",\"offset\":%u,\"data\":\"", (unsigned)pos) || r.left <= bytes * 2)
            return "response_too_large";
        static const char hex[] = "0123456789abcdef";
        for (size_t i = 0; i < bytes; ++i) {
            unsigned char b = (unsigned char)u->source[pos++];
            *r.p++ = hex[b >> 4];
            *r.p++ = hex[b & 15];
        }
        r.left -= bytes * 2;
        if (!emit(&r, "\",\"next\":%u", (unsigned)pos)) return "response_too_large";
    }
    return emit(&r, "}") ? NULL : "response_too_large";
}

static const char *parse_file(char **args, size_t limit, size_t *length, uint32_t *crc,
                              uint64_t *expected_rev)
{
    uint64_t size;
    if (!number(args[0], &size) || !size) return "invalid_length";
    if (size > limit) return "entry_too_large";
    *length = (size_t)size;
    if (strlen(args[1]) != 8) return "invalid_crc";
    *crc = 0;
    for (size_t i = 0; i < 8; ++i) {
        int v = nibble(args[1][i]);
        if (v < 0) return "invalid_crc";
        *crc = (*crc << 4) | (unsigned)v;
    }
    if (args[2] && !number(args[2], expected_rev)) return "invalid_rev";
    return NULL;
}

static const char *begin_upload(lua_upload_t *u, uint32_t epoch, skill_kind_t kind,
                                char **args, size_t count, response_t r)
{
    if (count != 5 && count != 6) return "invalid_args";
    u->epoch = epoch;
    u->library = kind == SKILL_LIB;
    strcpy(u->name, args[2]);
    const char *err = parse_file(args + 3, QR_SCRIPT_MAX, &u->length, &u->crc, &u->expected_rev);
    if (err) return err;
    return emit(&r, "{\"offset\":0}") ? NULL : "response_too_large";
}

static const char *append_data(lua_upload_t *u, char **args, response_t r)
{
    size_t *used = &u->used;
    size_t length = u->length;
    char *source = u->source;
    uint64_t offset;
    if (!number(args[2], &offset) || offset != *used) return "invalid_offset";
    const char *hex = args[3];
    size_t n = strlen(hex);
    if (!n || n % 2 || n > 2 * CHUNK_SIZE || n / 2 > length - *used) return "invalid_chunk";
    for (size_t i = 0; i < n; i += 2) {
        int hi = nibble(hex[i]), lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return "invalid_chunk";
        source[(*used)++] = (char)((hi << 4) | lo);
    }
    return emit(&r, "{\"offset\":%u}", (unsigned)*used) ? NULL : "response_too_large";
}

static bool commit_reply(response_t r, skill_entry_t *entry, uint64_t rev)
{
    if (!entry) return emit(&r, "{\"deleted\":true,\"rev\":\"%" PRIu64 "\"}", rev);
    entry->rev = rev;
    return metadata(&r, entry) && emit(&r, "}");
}

static const char *publish(uint32_t epoch, skill_edit_t *edit,
                           skill_entry_t *entry, response_t r)
{
    // Reserve even a 20-digit ACK before reaching the irreversible transaction.
    if (!commit_reply(r, entry, UINT64_MAX)) return "response_too_large";
    if (!engine_epoch_valid(epoch)) return "stopped";
    uint64_t rev;
    const char *err = skill_registry_apply(edit, epoch, &rev);
    if (err) return err;
    return commit_reply(r, entry, rev) ? NULL : "response_too_large";
}

static const char *commit_upload(lua_upload_t *u, skill_kind_t kind, response_t r)
{
    if (u->used != u->length) return "incomplete_upload";
    if (checksum(u->source, u->used) != u->crc) return "crc_mismatch";
    skill_edit_t edit = {kind, u->name, u->source, u->used, u->expected_rev, false};
    skill_entry_t entry = {.size = u->used, .crc32 = u->crc};
    strcpy(entry.name, u->name);
    return publish(u->epoch, &edit, &entry, r);
}

static const char *delete_file(uint32_t epoch, skill_kind_t kind, char **args, size_t count,
                               response_t r)
{
    if (count != 4) return "invalid_args";
    skill_edit_t edit = {.kind = kind, .name = args[2], .deleting = true};
    if (!number(args[3], &edit.expected_rev) || !edit.expected_rev) return "invalid_rev";
    return publish(epoch, &edit, NULL, r);
}

static const char *dispatch(uint32_t epoch, lua_upload_t *u, char *line, response_t r, bool *mutation)
{
    char *args[10] = {0};
    size_t count = 0;
    while (line) {
        if (!*line || *line == ' ' || count == 10) return "invalid_args";
        args[count++] = line;
        line = strchr(line, ' ');
        if (line) *line++ = 0;
    }
    if (count < 2) return "invalid_args";
    skill_kind_t kind;
    if (!strcmp(args[0], "script")) kind = SKILL_SCRIPT;
    else if (!strcmp(args[0], "lib")) kind = SKILL_LIB;
    else return "unknown_command";

    const char *op = args[1];
    skill_kind_t primary = u->library ? SKILL_LIB : SKILL_SCRIPT;
    if (!strcmp(op, "abort")) {
        if (count != 2) return "invalid_args";
        if (u->length && kind != primary) return "upload_type_mismatch";
        memset(u, 0, sizeof(*u));
        return emit(&r, "{\"aborted\":true}") ? NULL : "response_too_large";
    }
    if (!strcmp(op, "data")) {
        if (count != 4) return "invalid_args";
        if (!u->length) return "no_upload";
        if (kind != primary) return "upload_type_mismatch";
        return append_data(u, args, r);
    }
    if (!strcmp(op, "commit")) {
        if (count != 2) return "invalid_args";
        if (!u->length) return "no_upload";
        if (kind != primary) return "upload_type_mismatch";
        *mutation = true;
        const char *err = commit_upload(u, kind, r);
        if (!err) memset(u, 0, sizeof(*u));
        return err;
    }
    if (u->length) return "upload_in_progress";
    if (!strcmp(op, "list")) return list_files(kind, args, count, r);
    if (count < 3) return "invalid_args";
    bool read_data = !strcmp(op, "read");
    if (!skill_name_valid(args[2])) return "invalid_name";
    if (!strcmp(op, "begin")) return begin_upload(u, epoch, kind, args, count, r);
    if (!strcmp(op, "delete")) {
        *mutation = true;
        return delete_file(epoch, kind, args, count, r);
    }
    if (!read_data && strcmp(op, "info")) return "unknown_command";
    if (count != (read_data ? 5u : 3u)) return "invalid_args";
    return read_file(u, kind, args, read_data, r);
}

const char *lua_command_at(uint32_t epoch, lua_upload_t *upload, char *line,
                           const char *(*workspace)(const char **), char *result, size_t cap)
{
    (void)workspace;
    if (!upload) return "invalid_args";
    bool mutation = false;
    const char *err;
    if (!line || !result || !cap) err = "invalid_args";
    else if (!engine_epoch_valid(epoch) || (upload->length && upload->epoch != epoch)) err = "stopped";
    else err = dispatch(epoch, upload, line, (response_t){result, cap}, &mutation);
    // PREPARE is irreversible. A later stop must not turn a durable success into a rejection.
    if (!err && !mutation && !engine_epoch_valid(epoch)) err = "stopped";
    if (err) {
        memset(upload, 0, sizeof(*upload));
        if (result && cap) result[0] = 0;
    }
    return err;
}

const char *lua_command(lua_upload_t *upload, char *line, const char *(*workspace)(const char **),
                        char *result, size_t cap)
{
    return lua_command_at(engine_epoch(), upload, line, workspace, result, cap);
}

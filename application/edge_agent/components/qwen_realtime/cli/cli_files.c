// SPDX-License-Identifier: Apache-2.0
#include "cli_internal.h"
#include "engine.h"
#include "sdkconfig.h"
#include "luac_store.h"
#include "skill_registry.h"
#include "mbedtls/base64.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

static const char *kind_name(skill_kind_t kind) { return kind == SKILL_SCRIPT ? "root" : "lib"; }

static cJSON *entry(cJSON *list, skill_kind_t kind, const char *name, size_t bytes, bool ok)
{
    cJSON *item = cJSON_CreateObject();
    cJSON_AddItemToArray(list, item);
    cJSON_AddStringToObject(item, "kind", kind_name(kind));
    cJSON_AddStringToObject(item, "name", name);
    cJSON_AddNumberToObject(item, "bytecode_bytes", bytes);
    cJSON_AddBoolToObject(item, "bytecode_ok", ok);
    return item;
}

cJSON *claw_cli_bytecode(void)
{
    luac_info_t *items = calloc(LUAC_SLOTS, sizeof(*items));
    if (!items) return cli_error("memory");
    size_t n = luac_list(items, LUAC_SLOTS);
    luac_stats_t stats = luac_stats();
    cJSON *out = cli_ok();
    cJSON_AddBoolToObject(out, "available", luac_available());
    cJSON_AddNumberToObject(out, "total_bytes", stats.total_bytes);
    cJSON_AddNumberToObject(out, "used_bytes", stats.used_bytes);
    cJSON_AddNumberToObject(out, "slots_total", LUAC_SLOTS);
    cJSON_AddNumberToObject(out, "slots_used", stats.entries);
    cJSON *list = cJSON_AddArrayToObject(out, "items");
    for (size_t i = 0; i < n; ++i) {
        luac_info_t *bc = &items[i];
        cJSON *item = entry(list, bc->kind, bc->name, bc->bc_len, true);
        cJSON_AddNumberToObject(item, "src_crc32", bc->src_crc32);
        cJSON_AddNumberToObject(item, "bc_crc32", bc->bc_crc32);
    }
    free(items);
    return out;
}

static cJSON *catalog(bool compile, const char *name)
{
    if (compile && !luac_available()) return cli_error("bytecode_unavailable");
    uint32_t epoch = engine_epoch();
    const char *err = NULL;
    cJSON *items = cJSON_CreateArray();
    for (skill_kind_t kind = SKILL_SCRIPT; !err && kind <= SKILL_LIB; ++kind) {
        size_t cursor = 0, count;
        uint64_t rev = 0;
        do {
            skill_entry_t page[8];
            err = skill_registry_list(kind, cursor, rev, page, 8, &count, &cursor, &rev);
            for (size_t i = 0; !err && i < count; ++i) {
                skill_entry_t *f = &page[i];
                if (name && strcmp(f->name, name)) continue;
                size_t bytes = 0;
                if (compile) {
                    err = skill_registry_compile(kind, f->name, f->rev, epoch);
                    if (err) break;
                }
                bool ok = luac_load(kind, f->name, f->crc32, NULL, 0, &bytes);
                cJSON *item = entry(items, kind, f->name, bytes, ok);
                cJSON_AddNumberToObject(item, "size", f->size);
            }
        } while (!err && cursor);
    }
    if (!err && name && !cJSON_GetArraySize(items)) err = "not_found";
    if (!err) return cli_json(items);
    cJSON_Delete(items);
    return cli_error(err);
}

// Only the source owning a transfer can append or commit its bytes.
typedef struct upload {
    uint32_t crc, epoch;
    unsigned expected, seq;
    size_t used;
    skill_kind_t kind;
    char name[SKILL_NAME_MAX + 1];
    char data[];
} upload_t;

static pthread_mutex_t uploads_lock = PTHREAD_MUTEX_INITIALIZER;
// One transfer per physical stream. Reserve a slot when a socket opens so
// queued uploads cannot recreate abandoned transfers after disconnect.
typedef struct { uint32_t source; upload_t *upload; } stream_t;
enum { SOCKET_BASE = 3 };
static stream_t streams[SOCKET_BASE + CONFIG_LWIP_MAX_SOCKETS] = {
    {.source = CLI_UART}, {.source = CLI_WEB}, {.source = CLI_USB | (1u << 4)}
};

static stream_t *lookup(uint32_t source)
{
    for (size_t i = 0; i < sizeof(streams) / sizeof(*streams); ++i)
        if (streams[i].source == source) return &streams[i];
    return NULL;
}

uint32_t claw_cli_connect(unsigned kind)
{
    static unsigned generation;
    pthread_mutex_lock(&uploads_lock);
    stream_t *slot = lookup(0);
    uint32_t source = slot ? claw_cli_route(kind, ++generation) : 0;
    if (slot) slot->source = source;
    pthread_mutex_unlock(&uploads_lock);
    return source;
}

static upload_t *detach(uint32_t source, bool closing)
{
    pthread_mutex_lock(&uploads_lock);
    stream_t *slot = lookup(source);
    upload_t *u = slot ? slot->upload : NULL;
    if (slot) {
        slot->upload = NULL;
        if (closing) slot->source = claw_cli_kind(source) == CLI_USB ?
            claw_cli_route(CLI_USB, (source >> 4) + 1) : 0;
    }
    pthread_mutex_unlock(&uploads_lock);
    return u;
}

void claw_cli_disconnect(uint32_t source) { free(detach(source, true)); }

static cJSON *edit_file(skill_kind_t kind, const char *name, const char *src, size_t size, uint32_t epoch)
{
    skill_entry_t file = {0};
    const char *err = skill_registry_read(kind, name, 0, NULL, 0, &file);
    if (err && (!src || strcmp(err, "not_found"))) return cli_error(err);
    skill_edit_t edit = {.kind = kind, .name = name, .data = src, .size = size,
                         .expected_rev = file.rev, .deleting = !src};
    uint64_t revision;
    err = skill_registry_apply(&edit, epoch, &revision);
    return err ? cli_error(err) : cli_output(src ? "saved" : "removed");
}

static bool decode(const char *text, char *dst, size_t cap, size_t *length)
{
    return text && mbedtls_base64_decode((unsigned char *)dst, cap, length,
            (const unsigned char *)text, strlen(text)) == 0 && *length;
}

static cJSON *start_upload(uint32_t source, skill_kind_t kind, const char *name, char *args)
{
    const char *size = cli_word(&args);
    const char *sum = cli_word(&args);
    unsigned n;
    if (!cli_number(size, &n) || !n || n > ENGINE_SOURCE_MAX || !sum || *args ||
        *sum == '-' || *sum == '+') return cli_error("invalid_args");
    char *end;
    errno = 0;
    unsigned long crc = strtoul(sum, &end, strlen(sum) > 8 && sum[1] != 'x' && sum[1] != 'X' ? 10 : 16);
    if (errno || *end || end == sum || crc > UINT32_MAX) return cli_error("invalid_crc");
    upload_t *u = calloc(1, sizeof(*u) + n);
    if (!u) return cli_error("memory");
    u->crc = crc;
    u->expected = n;
    u->kind = kind;
    u->epoch = engine_epoch();
    strcpy(u->name, name);
    pthread_mutex_lock(&uploads_lock);
    stream_t *slot = lookup(source);
    upload_t *old = slot ? slot->upload : NULL;
    if (slot) slot->upload = u;
    pthread_mutex_unlock(&uploads_lock);
    if (!slot) {
        free(u);
        return cli_error("disconnected");
    }
    free(old);
    return cli_output("ready");
}

static cJSON *append_chunk(uint32_t source, char *args)
{
    unsigned seq;
    const char *num = cli_word(&args);
    const char *text = cli_word(&args);
    if (!cli_number(num, &seq) || !text || *args) return cli_error("invalid_args");
    const char *err = NULL;
    pthread_mutex_lock(&uploads_lock);
    stream_t *slot = lookup(source);
    upload_t *u = slot ? slot->upload : NULL;
    size_t n;
    if (!u) err = "no_upload";
    else if (seq != u->seq) err = "invalid_seq";
    else if (!decode(text, u->data + u->used, u->expected - u->used, &n)) err = "invalid_chunk";
    else {
        u->used += n;
        ++u->seq;
    }
    pthread_mutex_unlock(&uploads_lock);
    return err ? cli_error(err) : cli_output("accepted");
}

cJSON *cli_files(uint32_t source, const char *cmd, char *args)
{
    if (!strcmp(cmd, "ls") && !*args) return catalog(false, NULL);
    if (!strcmp(cmd, "compile")) {
        if (*args && !skill_name_valid(args)) return cli_error("invalid_name");
        return catalog(true, *args ? args : NULL);
    }
    if (!strcmp(cmd, "chunk")) return append_chunk(source, args);
    if (!strcmp(cmd, "commit") && !*args) {
        upload_t *u = detach(source, false);
        if (!u) return cli_error("no_upload");
        cJSON *out = u->used != u->expected ? cli_error("size_mismatch") :
            luac_source_crc(u->data, u->used) != u->crc ? cli_error("crc_mismatch") :
            edit_file(u->kind, u->name, u->data, u->used, u->epoch);
        free(u);
        return out;
    }
    if (strcmp(cmd, "rm") && strcmp(cmd, "put") && strcmp(cmd, "upload")) return cli_error("unknown_command");
    const char *type = cli_word(&args);
    const char *name = cli_word(&args);
    if (!type || (strcmp(type, "root") && strcmp(type, "lib")) || !skill_name_valid(name))
        return cli_error("invalid_args");
    skill_kind_t kind = !strcmp(type, "lib") ? SKILL_LIB : SKILL_SCRIPT;
    if (!strcmp(cmd, "upload")) return start_upload(source, kind, name, args);
    uint32_t epoch = engine_epoch();
    if (!strcmp(cmd, "rm")) return *args ? cli_error("invalid_args") : edit_file(kind, name, NULL, 0, epoch);
    size_t size;
    const char *text = cli_word(&args);
    if (!text || *args) return cli_error("invalid_args");
    size_t cap = strlen(text) / 4 * 3 + 3;
    char *src = malloc(cap);
    if (!src) return cli_error("memory");
    cJSON *out = decode(text, src, cap, &size) ? edit_file(kind, name, src, size, epoch) : cli_error("invalid_base64");
    free(src);
    return out;
}

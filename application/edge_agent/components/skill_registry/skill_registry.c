// SPDX-License-Identifier: Apache-2.0
#include "skill_registry.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "data_catalog.h"
#include "engine.h"
#include "luac_store.h"

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
static portMUX_TYPE refs = portMUX_INITIALIZER_UNLOCKED;
static void lock_refs(void) { portENTER_CRITICAL(&refs); }
static void unlock_refs(void) { portEXIT_CRITICAL(&refs); }
static void *alloc_zero(size_t size)
{
    return heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

_Static_assert((int)ENGINE_SOURCE_MAX == DATA_CATALOG_SOURCE_MAX && (int)SKILL_NAME_MAX == DATA_SCRIPT_MAX,
               "Registration and storage budgets must agree");

// An edit publishes a new immutable snapshot. Unchanged bundles are shared.
// Replacements keep the same authorization, so deleting a name can revoke
// every outstanding wake, even across multiple updates. A recreation gets a
// fresh authorization and can never revive a job from before the deletion.
typedef struct {
    unsigned refs;
    bool revoked;
} authority_t;

typedef struct {
    skill_view_t view;
    skill_kind_t kind;
    unsigned refs;
    authority_t *authority;
    char bytes[];
} bundle_t;

struct skill_snapshot {
    unsigned refs;
    size_t count, total;
    bundle_t *items[DATA_CATALOG_MAX]; // Enabled scripts sorted by stem, then libraries.
};

typedef struct {
    data_catalog_entry_t files[DATA_CATALOG_MAX];
    size_t count;
    uint64_t rev;
} catalog_t;

static skill_snapshot_t *current;
static const skill_builtin_t *defaults;
static size_t default_count;
// Fail fast if a second control writer appears. Readers need no writer lock.
static atomic_flag writing = ATOMIC_FLAG_INIT;

static skill_snapshot_t *new_snapshot(void)
{
    skill_snapshot_t *s = alloc_zero(sizeof(*s));
    if (s) s->refs = 1;
    return s;
}

skill_snapshot_t *skill_registry_acquire(void)
{
    lock_refs();
    skill_snapshot_t *s = current;
    if (s) ++s->refs;
    unlock_refs();
    return s;
}

void skill_registry_retain(skill_snapshot_t *s)
{
    if (!s) return;
    lock_refs();
    ++s->refs;
    unlock_refs();
}

static void drop_bundle(bundle_t *b)
{
    lock_refs();
    bool last = --b->refs == 0;
    bool retire = last && --b->authority->refs == 0;
    unlock_refs();
    if (retire) free(b->authority);
    if (last) {
        cJSON_Delete(b->view.header.json);
        cJSON_free(b->view.tool);
        free(b);
    }
}

void skill_registry_release(skill_snapshot_t *s)
{
    if (!s) return;
    lock_refs();
    bool last = --s->refs == 0;
    unlock_refs();
    if (!last) return;
    for (size_t i = 0; i < s->total; i++) drop_bundle(s->items[i]);
    free(s);
}

size_t skill_snapshot_count(const skill_snapshot_t *s) { return s ? s->count : 0; }

const skill_view_t *skill_snapshot_at(const skill_snapshot_t *s, size_t index)
{
    return s && index < s->count ? &s->items[index]->view : NULL;
}

bool skill_view_live(const skill_view_t *view)
{
    if (!view) return false;
    // The public view is the first member, owned by the caller's snapshot.
    const bundle_t *bundle = (const bundle_t *)view;
    lock_refs();
    bool live = !bundle->authority->revoked;
    unlock_refs();
    return live;
}

// Publication and revocation share one linearization point. No allocation,
// VM, logging or I/O occurs while the reference lock is held.
static void publish(skill_snapshot_t *next, bundle_t *deleted)
{
    lock_refs();
    skill_snapshot_t *old = current;
    if (deleted) deleted->authority->revoked = true;
    current = next;
    unlock_refs();
    skill_registry_release(old);
}

bool skill_registry_builtin(const char *name)
{
    for (size_t i = 0; i < default_count; ++i)
        if (!strcmp(defaults[i].name, name)) return true;
    return false;
}

const char *skill_snapshot_library(const skill_snapshot_t *s, const char *name, size_t *size)
{
    if (!s) return NULL;
    for (size_t i = s->count; i < s->total; ++i) {
        const skill_view_t *v = &s->items[i]->view;
        if (!strcmp(v->name, name) && skill_view_live(v)) {
            *size = v->size;
            return v->source;
        }
    }
    return NULL;
}

static const char *const prefixes[] = {"", "Library/"};

static void path_for(skill_kind_t kind, const char *name, char path[DATA_CATALOG_PATH])
{
    snprintf(path, DATA_CATALOG_PATH, "%s%s.lua", prefixes[kind], name);
}

static bool get_name(skill_kind_t kind, const char *path, char name[SKILL_NAME_MAX + 1])
{
    size_t len = strlen(path), a = strlen(prefixes[kind]);
    if (len <= a + 4 || len > a + 4 + SKILL_NAME_MAX || strncmp(path, prefixes[kind], a) ||
        strcmp(path + len - 4, ".lua")) return false;
    memcpy(name, path + a, len - a - 4);
    name[len - a - 4] = 0;
    return skill_name_valid(name);
}

static const char *status_error(data_status_t status)
{
    if (status == DATA_OK) return NULL;
    if (status == DATA_CONFLICT || status == DATA_EXISTS) return "rev_conflict";
    return data_status_name(status);
}

static const char *load_catalog(catalog_t *catalog)
{
    return status_error(data_catalog_list(catalog->files, DATA_CATALOG_MAX,
                                          &catalog->count, &catalog->rev));
}

static void describe(skill_entry_t *entry, const char *name, const data_catalog_entry_t *file)
{
    strcpy(entry->name, name);
    entry->rev = file->rev;
    entry->size = file->size;
    entry->crc32 = file->crc32;
}

const char *skill_registry_list(skill_kind_t kind, size_t cursor, uint64_t expected_rev,
                                skill_entry_t *entries, size_t cap, size_t *count,
                                size_t *next, uint64_t *rev)
{
    if ((unsigned)kind > SKILL_LIB || !entries || !cap || !count || !next || !rev)
        return "invalid_args";
    *count = *next = *rev = 0;
    if (cursor && !expected_rev) return "rev_conflict";
    if (!data_store_ready()) return "storage_unavailable";
    catalog_t *catalog = alloc_zero(sizeof(*catalog));
    if (!catalog) return "memory";
    const char *error = load_catalog(catalog);
    if (!error && expected_rev && catalog->rev != expected_rev) error = "rev_conflict";
    if (!error) {
        size_t seen = 0;
        for (size_t i = 0; i < catalog->count; i++) {
            char name[SKILL_NAME_MAX + 1];
            const data_catalog_entry_t *file = &catalog->files[i];
            if (!get_name(kind, file->rel, name) || seen++ < cursor) continue;
            if (*count == cap) {
                *next = cursor + *count;
                break;
            }
            describe(&entries[(*count)++], name, file);
        }
        if (seen < cursor) error = "invalid_cursor";
        else *rev = catalog->rev;
    }
    free(catalog);
    return error;
}

const char *skill_registry_read(skill_kind_t kind, const char *name, uint64_t expected_rev,
                                void *buf, size_t cap, skill_entry_t *info)
{
    if ((unsigned)kind > SKILL_LIB || !info || (!buf && cap)) return "invalid_args";
    if (!skill_name_valid(name)) return "invalid_name";
    if (!data_store_ready()) return "storage_unavailable";
    char path[DATA_CATALOG_PATH];
    path_for(kind, name, path);
    data_catalog_entry_t file;
    data_status_t status = data_catalog_read(path, expected_rev, buf, cap, &file);
    if (status == DATA_CONFLICT && (!expected_rev ||
        data_catalog_read(path, 0, NULL, 0, &file) == DATA_CONFLICT)) return "invalid_name";
    if (status != DATA_OK) return status_error(status);
    if (strcmp(file.rel, path)) return "invalid_name";
    describe(info, name, &file);
    return NULL;
}

static const char *insert(skill_snapshot_t *s, skill_kind_t kind, const char *name,
                          const char *src, size_t size, bundle_t *old)
{
    skill_header_t h = {0};
    if (kind == SKILL_SCRIPT) {
        const char *error = skill_header_parse(src, size, &h);
        if (error) return error;
        if (!h.enabled) {
            cJSON_Delete(h.json);
            return NULL;
        }
    } else if (!s31_utf8(src, size)) return "invalid_source";

    bundle_t *b = s->total < DATA_CATALOG_MAX ? alloc_zero(sizeof(*b) + size + 1) : NULL;
    if (!b) {
        cJSON_Delete(h.json);
        return "memory";
    }
    b->authority = old ? old->authority : alloc_zero(sizeof(authority_t));
    if (!b->authority) {
        cJSON_Delete(h.json);
        free(b);
        return "memory";
    }
    lock_refs();
    ++b->authority->refs;
    unlock_refs();
    b->refs = 1;
    b->kind = kind;
    b->view.header = h;
    strcpy(b->view.name, name);
    memcpy(b->bytes, src, size);
    b->view.source = b->bytes;
    b->view.size = size;
    size_t pos = s->total;
    if (kind == SKILL_SCRIPT) {
        b->view.tool = skill_tool_json(name, h.json);
        if (!b->view.tool) {
            drop_bundle(b);
            return "memory";
        }
        pos = s->count++;
        while (pos && strcmp(s->items[pos - 1]->view.name, name) > 0) --pos;
    }
    memmove(s->items + pos + 1, s->items + pos, (s->total - pos) * sizeof(b));
    s->items[pos] = b;
    ++s->total;
    return NULL;
}

// A reset after a DATA deletion may have left a stale cache entry.
static void forget_deleted(const catalog_t *cat)
{
    luac_info_t *items = alloc_zero(LUAC_SLOTS * sizeof(*items));
    if (!items) return;
    size_t n = luac_list(items, LUAC_SLOTS);
    for (size_t i = 0; i < n; ++i) {
        char path[DATA_CATALOG_PATH];
        path_for(items[i].kind, items[i].name, path);
        size_t j = 0;
        while (j < cat->count && strcmp(path, cat->files[j].rel)) ++j;
        if (j == cat->count && !luac_delete(items[i].kind, items[i].name))
            ESP_LOGW("skills", "cannot discard stale bytecode: %s", path);
    }
    free(items);
}

static const char *load_files(skill_snapshot_t *s)
{
    bool cache = luac_store_init();
    if (!data_store_volume_ready()) {
        for (size_t i = 0; i < default_count; ++i) {
            const char *src = defaults[i].source;
            const char *err = insert(s, SKILL_SCRIPT, defaults[i].name, src, strlen(src), NULL);
            if (err) return err;
        }
        return NULL;
    }
    catalog_t *cat = alloc_zero(sizeof(*cat));
    char *src = alloc_zero(ENGINE_SOURCE_MAX);
    const char *err = cat && src ? load_catalog(cat) : "memory";
    if (!err && cache) forget_deleted(cat);
    for (size_t i = 0; !err && i < cat->count; ++i) {
        const data_catalog_entry_t *file = &cat->files[i];
        skill_kind_t kind = !strncmp(file->rel, "Library/", 8) ? SKILL_LIB : SKILL_SCRIPT;
        char name[SKILL_NAME_MAX + 1];
        if (!get_name(kind, file->rel, name)) continue;
        skill_entry_t info;
        const char *reason = skill_registry_read(kind, name, file->rev, src, ENGINE_SOURCE_MAX, &info);
        size_t bytes;
        if (!reason && cache && !luac_load(kind, name, info.crc32, NULL, 0, &bytes)) {
            const char *error = luac_compile_and_store(kind, name, src, info.size, &bytes);
            if (error) ESP_LOGW("skills", "bytecode %s: %s", file->rel, error);
        }
        if (!reason) reason = insert(s, kind, name, src, info.size, NULL);
        if (reason) ESP_LOGW("skills", "skip %s: %s", name, reason);
    }
    free(cat);
    free(src);
    return err;
}

const char *skill_registry_init(const skill_builtin_t *builtins, size_t count)
{
    defaults = builtins;
    default_count = count;
    skill_snapshot_t *next = new_snapshot();
    if (!next) return "memory";
    const char *err = load_files(next);
    if (err) skill_registry_release(next);
    else publish(next, NULL);
    return err;
}

static bool commit_allowed(void *ctx)
{
    return engine_epoch_valid(*(uint32_t *)ctx);
}

// Prepare the immutable replacement before PREPARE. Publication cannot fail after the write.
static const char *mutate(const skill_edit_t *edit, uint32_t epoch, uint64_t *new_rev, bool compile_only)
{
    if (!engine_epoch_valid(epoch)) return "stopped";
    skill_snapshot_t *next = new_snapshot();
    if (!next) return "memory";
    luac_chunk_t chunk = {0};
    if (!edit->deleting) {
        const char *error = luac_prepare(epoch, edit->data, edit->size, &chunk);
        if (error) {
            skill_registry_release(next);
            return error;
        }
    }
    bundle_t *old = NULL;
    for (size_t i = 0; i < current->total; ++i) {
        bundle_t *b = current->items[i];
        if (b->kind == edit->kind && !strcmp(b->view.name, edit->name)) {
            old = b;
            continue;
        }
        lock_refs();
        ++b->refs;
        unlock_refs();
        next->items[next->total++] = b;
        if (b->kind == SKILL_SCRIPT) ++next->count;
    }
    const char *err = edit->deleting ? NULL :
        insert(next, edit->kind, edit->name, edit->data, edit->size, old);
    if (!err && compile_only) {
        err = luac_store(edit->kind, edit->name, &chunk);
    } else if (!err) {
        char path[DATA_CATALOG_PATH];
        path_for(edit->kind, edit->name, path);
        data_catalog_edit_t change = {path, edit->data, edit->size, edit->expected_rev, edit->deleting};
        err = status_error(data_catalog_apply(&change, commit_allowed, &epoch, new_rev));
    }
    if (err) skill_registry_release(next);
    else publish(next, edit->deleting ? old : NULL);
    if (!err && !compile_only) {
        const char *cache_error = edit->deleting ?
            (luac_delete(edit->kind, edit->name) ? NULL : "bytecode_io") :
            luac_store(edit->kind, edit->name, &chunk);
        if (cache_error) ESP_LOGW("skills", "bytecode %s: %s", edit->name, cache_error);
    }
    free(chunk.data);
    return err;
}

const char *skill_registry_apply(const skill_edit_t *edit, uint32_t epoch, uint64_t *new_rev)
{
    if (!edit || (unsigned)edit->kind > SKILL_LIB || !skill_name_valid(edit->name))
        return "invalid_name";
    if (atomic_flag_test_and_set(&writing)) return "busy";
    const char *error = current && data_store_ready() ? mutate(edit, epoch, new_rev, false) : "storage_unavailable";
    atomic_flag_clear(&writing);
    return error;
}

const char *skill_registry_compile(skill_kind_t kind, const char *name, uint64_t rev, uint32_t epoch)
{
    if (atomic_flag_test_and_set(&writing)) return "busy";
    char *src = alloc_zero(ENGINE_SOURCE_MAX);
    skill_entry_t file;
    const char *err = !current || !luac_available() ? "bytecode_unavailable" :
        src ? skill_registry_read(kind, name, rev, src, ENGINE_SOURCE_MAX, &file) : "memory";
    if (!err) {
        skill_edit_t edit = {.kind = kind, .name = name, .data = src, .size = file.size};
        err = mutate(&edit, epoch, NULL, true);
    }
    free(src);
    atomic_flag_clear(&writing);
    return err;
}

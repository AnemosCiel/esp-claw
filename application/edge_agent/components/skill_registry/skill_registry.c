// SPDX-License-Identifier: Apache-2.0
#include "skill_registry.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "data_catalog.h"
#include "engine.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
static portMUX_TYPE refs = portMUX_INITIALIZER_UNLOCKED;
static void lock_refs(void) { portENTER_CRITICAL(&refs); }
static void unlock_refs(void) { portEXIT_CRITICAL(&refs); }
static void *alloc_zero(size_t size)
{
    return heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
#else
#include <pthread.h>
static pthread_mutex_t refs = PTHREAD_MUTEX_INITIALIZER;
static void lock_refs(void) { pthread_mutex_lock(&refs); }
static void unlock_refs(void) { pthread_mutex_unlock(&refs); }
static void *alloc_zero(size_t size) { return calloc(1, size); }
#endif

_Static_assert((int)ENGINE_SOURCE_MAX == (int)DATA_CATALOG_SOURCE_MAX &&
               SKILL_MANIFEST_MAX_BYTES == DATA_CATALOG_SKILL_MAX &&
               SKILL_NAME_MAX == DATA_SCRIPT_MAX && SKILL_MAX_LIBS == 4,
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
    skill_manifest_t parsed;
    uint64_t library_revs[SKILL_MAX_LIBS];
    unsigned refs;
    authority_t *authority;
    char bytes[];
} bundle_t;

struct skill_snapshot {
    unsigned refs;
    size_t count;
    bundle_t *items[SKILL_REGISTRY_MAX];
};

static skill_snapshot_t *current;
static skill_builtin_t defaults[SKILL_BUILTIN_MAX];
static size_t default_count;
static bool fallback;
static bool initialized;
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
    if (last) free(b);
}

void skill_registry_release(skill_snapshot_t *s)
{
    if (!s) return;
    lock_refs();
    bool last = --s->refs == 0;
    unlock_refs();
    if (!last) return;
    for (size_t i = 0; i < s->count; i++) drop_bundle(s->items[i]);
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

static const skill_builtin_t *builtin(const char *name)
{
    for (size_t i = 0; i < default_count; i++) {
        if (!strcmp(name, defaults[i].name)) return &defaults[i];
    }
    return NULL;
}

static bundle_t *lookup(const skill_snapshot_t *s, const char *name)
{
    for (size_t i = 0; i < s->count; i++) {
        if (!strcmp(s->items[i]->parsed.name, name)) return s->items[i];
    }
    return NULL;
}

static bool has_room(const skill_snapshot_t *s, const char *name)
{
    if (s->count >= SKILL_REGISTRY_MAX) return false;
    if (builtin(name)) return true;
    size_t users = 0;
    for (size_t i = 0; i < s->count; i++) {
        if (!builtin(s->items[i]->parsed.name)) users++;
    }
    return users < SKILL_USER_MAX;
}

static bool referenced(const skill_snapshot_t *s, const char *library)
{
    for (size_t i = 0; i < s->count; i++) {
        const skill_manifest_t *m = &s->items[i]->parsed;
        for (unsigned j = 0; j < m->lib_count; j++) {
            if (!strcmp(m->libs[j], library)) return true;
        }
    }
    return false;
}

typedef struct {
    data_catalog_entry_t files[DATA_CATALOG_MAX];
    size_t count;
    uint64_t rev;
} catalog_t;

static bool valid_name(const char *name, bool lowercase)
{
    if (!name || !*name) return false;
    size_t n = 0;
    for (; name[n]; n++) {
        char c = name[n];
        if (n == SKILL_NAME_MAX ||
            (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_' &&
             (lowercase || !(c >= 'A' && c <= 'Z')))) return false;
    }
    if (n == 3 && (!strcasecmp(name, "aux") || !strcasecmp(name, "con") ||
                   !strcasecmp(name, "prn") || !strcasecmp(name, "nul"))) return false;
    return !(n == 4 && (!strncasecmp(name, "com", 3) || !strncasecmp(name, "lpt", 3)) &&
             name[3] >= '0' && name[3] <= '9');
}

static const char *const prefixes[] = {"scripts/", "scripts/lib/", "skills/"};
static const char *const suffixes[] = {".lua", "/init.lua", ".json"};

static void path_for(skill_kind_t kind, const char *name, char path[DATA_CATALOG_PATH])
{
    snprintf(path, DATA_CATALOG_PATH, "%s%s%s", prefixes[kind], name, suffixes[kind]);
}

static bool get_name(skill_kind_t kind, const char *path, char name[SKILL_NAME_MAX + 1])
{
    size_t len = strlen(path), a = strlen(prefixes[kind]), b = strlen(suffixes[kind]);
    if (len <= a + b || len - a - b > SKILL_NAME_MAX || strncmp(path, prefixes[kind], a) ||
        strcmp(path + len - b, suffixes[kind])) return false;
    size_t n = len - a - b;
    memcpy(name, path + a, n);
    name[n] = 0;
    return valid_name(name, false);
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

// Check for case aliases before looking up the file on a case-insensitive FAT.
static const data_catalog_entry_t *find_file(const catalog_t *catalog, const char *path)
{
    for (size_t i = 0; i < catalog->count; i++) {
        if (!strcasecmp(path, catalog->files[i].rel)) return &catalog->files[i];
    }
    return NULL;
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
    if ((unsigned)kind > SKILL_MANIFEST || !entries || !cap || !count || !next || !rev)
        return "invalid_args";
    *count = *next = *rev = 0;
    if (cursor && !expected_rev) return "rev_conflict";
    if (fallback || !data_store_ready()) return "storage_unavailable";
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
    if ((unsigned)kind > SKILL_MANIFEST || !info || (!buf && cap)) return "invalid_args";
    if (!valid_name(name, false)) return "invalid_name";
    if (fallback || !data_store_ready()) return "storage_unavailable";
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

// Temporary registration workspace is never allocated on the task stack or
// on the wake path. Each source gets a sentinel outside its byte budget.
typedef struct {
    catalog_t catalog;
    data_catalog_edit_t edits[2];
    char paths[2][DATA_CATALOG_PATH];
    size_t count;
    char json[SKILL_MANIFEST_MAX_BYTES + 1];
    skill_manifest_t parsed;
    engine_source_t sources[SKILL_MAX_LIBS + 1];
    uint64_t library_revs[SKILL_MAX_LIBS];
    char code[ENGINE_SOURCE_MAX + SKILL_MAX_LIBS + 1];
} work_t;

static const char *read_part(const work_t *w, skill_kind_t kind, const char *name,
                             char *buf, size_t capacity, size_t *size, uint64_t *rev)
{
    char path[DATA_CATALOG_PATH];
    path_for(kind, name, path);
    const void *input = NULL;
    const data_catalog_entry_t *file = NULL;
    if (fallback) {
        const skill_builtin_t *b = builtin(name);
        if (!b || kind == SKILL_LIB) return "not_found";
        input = kind == SKILL_SCRIPT ? b->source : b->manifest;
        *size = strlen(input);
    } else {
        for (size_t i = 0; i < w->count; i++) {
            if (strcmp(w->edits[i].rel, path)) continue;
            if (w->edits[i].deleting) return "not_found";
            input = w->edits[i].data;
            *size = w->edits[i].size;
            break;
        }
        if (!input) {
            file = find_file(&w->catalog, path);
            if (!file) return "not_found";
            if (strcmp(file->rel, path)) return "invalid_name";
            *size = file->size;
        }
    }
    if (*size > (kind == SKILL_MANIFEST ? SKILL_MANIFEST_MAX_BYTES : ENGINE_SOURCE_MAX))
        return "entry_too_large";
    if (*size > capacity) return "bundle_too_large";
    if (file) {
        data_catalog_entry_t info;
        data_status_t status = data_catalog_read(path, file->rev, buf, *size, &info);
        if (status != DATA_OK) return status_error(status);
        if (info.size != *size || info.rev != file->rev || strcmp(info.rel, path))
            return "rev_conflict";
    } else {
        memcpy(buf, input, *size);
    }
    if (rev) *rev = file ? file->rev : 0;
    buf[*size] = 0;
    return NULL;
}

static bool identical(const char *str, const char *data, size_t size)
{
    return strlen(str) == size && !memcmp(str, data, size);
}

// Only a previously admitted bundle is a cache hit. Compare actual bytes,
// including the entry, and every explicit dependency's identity and revision.
static bool cache_hit(const work_t *w, const bundle_t *prior)
{
    if (!prior || prior->parsed.lib_count != w->parsed.lib_count ||
        prior->view.size != w->sources[0].length ||
        memcmp(prior->view.source, w->code, prior->view.size)) return false;
    for (size_t i = 0; i < w->parsed.lib_count; i++) {
        const engine_source_t *source = &w->sources[i + 1];
        if (strcmp(prior->parsed.libs[i], w->parsed.libs[i]) ||
            prior->library_revs[i] != w->library_revs[i] ||
            prior->view.library_sizes[i] != source->length ||
            memcmp(prior->view.libraries[i], source->data, source->length)) return false;
    }
    return true;
}

static bundle_t *freeze_bundle(const work_t *w, size_t bytes, bundle_t *prior)
{
    bundle_t *b = alloc_zero(sizeof(*b) + bytes);
    if (!b) return NULL;
    if (prior) {
        b->authority = prior->authority;
        lock_refs();
        ++b->authority->refs;
        unlock_refs();
    } else {
        b->authority = alloc_zero(sizeof(*b->authority));
        if (!b->authority) {
            free(b);
            return NULL;
        }
        b->authority->refs = 1;
    }
    b->refs = 1;
    b->parsed = w->parsed;
    memcpy(b->bytes, w->code, bytes);
    b->view.manifest = &b->parsed;
    b->view.source = b->bytes;
    b->view.size = w->sources[0].length;
    for (size_t i = 0; i < w->parsed.lib_count; i++) {
        b->view.libraries[i] = b->bytes + (w->sources[i + 1].data - w->code);
        b->view.library_sizes[i] = w->sources[i + 1].length;
        b->library_revs[i] = w->library_revs[i];
    }
    return b;
}

static const char *admit(work_t *w, const char *name, uint32_t epoch,
                         bundle_t *prior, bundle_t **out)
{
    size_t json_len, total;
    const char *err = read_part(w, SKILL_MANIFEST, name, w->json, SKILL_MANIFEST_MAX_BYTES,
                                &json_len, NULL);
    if (err) return err;
    err = read_part(w, SKILL_SCRIPT, name, w->code, ENGINE_SOURCE_MAX, &total, NULL);
    if (err) return err;
    const skill_builtin_t *original = builtin(name);
    bool trusted = original && identical(original->source, w->code, total) &&
                   identical(original->manifest, w->json, json_len);
    if (!skill_manifest_parse(name, w->json, json_len, trusted, &w->parsed))
        return "invalid_manifest";
    w->sources[0] = (engine_source_t){w->code, total};
    for (size_t i = 0; i < w->parsed.lib_count; i++) {
        char *dest = w->code + total + i + 1;
        size_t length;
        err = read_part(w, SKILL_LIB, w->parsed.libs[i], dest, ENGINE_SOURCE_MAX - total,
                        &length, &w->library_revs[i]);
        if (err) return err;
        w->sources[i + 1] = (engine_source_t){dest, length};
        total += length;
    }
    if (!engine_epoch_valid(epoch)) return "cancelled";
    if (!cache_hit(w, prior)) {
        err = engine_compile_at(epoch, w->sources, 1 + w->parsed.lib_count, NULL);
        if (err) return err;
    }
    *out = freeze_bundle(w, total + 1 + w->parsed.lib_count, prior);
    return *out ? NULL : "memory";
}

static const char *initialize(const skill_builtin_t *builtins, size_t count)
{
    if (initialized) return "already_initialized";
    if (count > SKILL_BUILTIN_MAX || (count && !builtins)) return "invalid_args";
    default_count = 0;
    for (size_t i = 0; i < count; i++) {
        const skill_builtin_t *b = &builtins[i];
        if (!valid_name(b->name, true) || !b->source || !b->manifest || builtin(b->name))
            return "invalid_args";
        defaults[default_count++] = *b;
    }
    uint32_t epoch = engine_epoch();
    // Freeze the boot decision even if startup fails. A mounted volume with
    // faulty recovery may contain tombstones, and must never enable defaults.
    initialized = true;
    bool ready = data_store_ready();
    fallback = !ready && !data_store_volume_ready();
    if (!ready && !fallback) return "storage_unavailable";
    work_t *w = alloc_zero(sizeof(*w));
    skill_snapshot_t *s = new_snapshot();
    const char *err = (!w || !s) ? "memory" : NULL;
    if (!err && !fallback) err = load_catalog(&w->catalog);
    if (!err) {
        // Factory slots retain a deterministic order. On DATA, even a factory
        // slot needs two live, valid files. A bad pair never hides its peers.
        for (size_t i = 0; i < count + w->catalog.count; i++) {
            char stem[SKILL_NAME_MAX + 1];
            const char *name;
            if (i < count) {
                name = defaults[i].name;
            } else {
                if (!get_name(SKILL_MANIFEST, w->catalog.files[i - count].rel, stem) ||
                    !valid_name(stem, true) || builtin(stem)) continue;
                name = stem;
            }
            if (!has_room(s, name)) continue;
            bundle_t *b;
            if (!admit(w, name, epoch, NULL, &b)) s->items[s->count++] = b;
        }
        if (!engine_epoch_valid(epoch)) err = "cancelled";
    }
    free(w);
    if (err) skill_registry_release(s);
    else publish(s, NULL);
    return err;
}

const char *skill_registry_init(const skill_builtin_t *builtins, size_t count)
{
    if (atomic_flag_test_and_set(&writing)) return "busy";
    const char *err = initialize(builtins, count);
    atomic_flag_clear(&writing);
    return err;
}

static const char *stage_edits(work_t *w, const skill_edit_t *edits, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        const skill_edit_t *e = &edits[i];
        if ((unsigned)e->kind > SKILL_MANIFEST) return "invalid_args";
        if (!valid_name(e->name, true)) return "invalid_name";
        if (!strncmp(e->name, "espclaw_", 8)) return "reserved";
        if (e->deleting) {
            if (e->data || e->size) return "invalid_args";
            if (!e->expected_rev) return "rev_conflict";
        } else {
            if (e->size > (e->kind == SKILL_MANIFEST ? SKILL_MANIFEST_MAX_BYTES : ENGINE_SOURCE_MAX))
                return "entry_too_large";
            if (!e->data || !e->size)
                return e->kind == SKILL_MANIFEST ? "invalid_manifest" : "invalid_source";
        }
        path_for(e->kind, e->name, w->paths[i]);
        const data_catalog_entry_t *file = find_file(&w->catalog, w->paths[i]);
        if (file && strcmp(w->paths[i], file->rel)) return "invalid_name";
        if ((file ? file->rev : 0) != e->expected_rev) return "rev_conflict";
        w->edits[i] = (data_catalog_edit_t){
            w->paths[i], e->data, e->size, e->expected_rev, e->deleting
        };
    }
    if (count == 2 && (edits[0].kind == SKILL_LIB || edits[1].kind == SKILL_LIB ||
        edits[0].kind == edits[1].kind || strcmp(edits[0].name, edits[1].name) ||
        edits[0].deleting != edits[1].deleting)) return "invalid_args";
    w->count = count;
    return NULL;
}

// Construct the entire replacement before PREPARE. There is no allocation
// between a successful store commit and publication of the new generation.
static skill_snapshot_t *replace(bundle_t *prior, bundle_t *replacement)
{
    skill_snapshot_t *s = new_snapshot();
    if (!s) return NULL;
    for (size_t i = 0; i < current->count; i++) {
        bundle_t *b = current->items[i];
        if (b == prior) {
            if (replacement) s->items[s->count++] = replacement;
        } else {
            lock_refs();
            ++b->refs;
            unlock_refs();
            s->items[s->count++] = b;
        }
    }
    if (!prior && replacement) s->items[s->count++] = replacement;
    return s;
}

static bool commit_allowed(void *ctx)
{
    return engine_epoch_valid(*(const uint32_t *)ctx);
}

static const char *mutate(work_t *w, const skill_edit_t *edits, size_t count,
                          uint32_t epoch, uint64_t *new_rev)
{
    const char *err = load_catalog(&w->catalog);
    if (!err) err = stage_edits(w, edits, count);
    if (err) return err;
    const char *name = edits[0].name;
    bool deleting = edits[0].deleting;
    bool is_lib = edits[0].kind == SKILL_LIB;
    bool paired = count == 2 || edits[0].kind == SKILL_MANIFEST;
    if (is_lib && referenced(current, name)) return "library_in_use";
    if (!paired && !is_lib) {
        char path[DATA_CATALOG_PATH];
        path_for(SKILL_MANIFEST, name, path);
        const data_catalog_entry_t *manifest = find_file(&w->catalog, path);
        if (manifest && strcmp(path, manifest->rel)) return "invalid_name";
        if (!manifest) {
            // Enumeration may omit corrupt legacy files. Do not silently
            // detach such a manifest or sign over its entry point.
            data_catalog_entry_t info;
            data_status_t rc = data_catalog_read(path, 0, NULL, 0, &info);
            if (rc != DATA_NOT_FOUND) return rc == DATA_OK ? "rev_conflict" : status_error(rc);
        }
        paired = manifest != NULL;
        if (paired && (deleting || !edits[0].expected_rev)) return "paired_revision_required";
    }
    bundle_t *prior = is_lib ? NULL : lookup(current, name);
    // A published pair cannot become a standalone script behind this writer.
    if (prior && !paired) return "rev_conflict";
    bundle_t *replacement = NULL;
    if (!engine_epoch_valid(epoch)) return "cancelled";
    if (!deleting) {
        if (paired) {
            if (!prior && !has_room(current, name)) return "skill_limit";
            err = admit(w, name, epoch, prior, &replacement);
        } else {
            const engine_source_t source = {edits[0].data, edits[0].size};
            err = engine_compile_at(epoch, &source, 1, NULL);
        }
        if (err) return err;
    }
    skill_snapshot_t *next = NULL;
    if (prior || replacement) {
        next = replace(prior, replacement);
        if (!next) {
            if (replacement) drop_bundle(replacement);
            return "memory";
        }
    }
    if (!commit_allowed(&epoch)) err = "cancelled";
    else err = status_error(data_catalog_apply(w->edits, count, commit_allowed, &epoch, new_rev));
    if (next) {
        // After PREPARE a failed store may finish the deletion in recovery.
        // Retire the name conservatively when durability is uncertain.
        if (!err || (deleting && !data_store_ready())) publish(next, deleting ? prior : NULL);
        else skill_registry_release(next);
    }
    return err;
}

const char *skill_registry_apply(const skill_edit_t *edits, size_t count,
                                 uint32_t epoch, uint64_t *new_rev)
{
    if (!edits || !count || count > 2 || !new_rev) return "invalid_args";
    *new_rev = 0;
    if (atomic_flag_test_and_set(&writing)) return "busy";
    const char *err;
    if (!current || fallback || !data_store_ready()) err = "storage_unavailable";
    else if (!engine_epoch_valid(epoch)) err = "cancelled";
    else {
        work_t *w = alloc_zero(sizeof(*w));
        err = w ? mutate(w, edits, count, epoch, new_rev) : "memory";
        free(w);
    }
    atomic_flag_clear(&writing);
    return err;
}

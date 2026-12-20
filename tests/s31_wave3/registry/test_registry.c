// SPDX-License-Identifier: Apache-2.0
#include "data_catalog.h"
#include "engine.h"
#include "qr_lua.h"
#include "skill_registry.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static unsigned checks;
#define CHECK(x) do { \
    if (!(x)) { fprintf(stderr, "registry failed at %d: %s\n", __LINE__, #x); exit(1); } \
    ++checks; \
} while (0)

static void expect(const char *result, const char *code, int line)
{
    if (result && code && !strcmp(result, code)) { ++checks; return; }
    if (!result && !code) { ++checks; return; }
    fprintf(stderr, "line %d got %s, expected %s\n", line, result ? result : "ok", code ? code : "ok");
    exit(1);
}
#define EXPECT(expr, code) expect((expr), (code), __LINE__)

typedef struct {
    data_catalog_entry_t meta;
    char data[ENGINE_SOURCE_MAX + 1];
} file_t;

static file_t files[DATA_CATALOG_MAX];
static size_t used;
static uint64_t revision = 1, committed;
static uint32_t epoch = 7;
static bool ready = true, mounted = true, stop_before_prepare, stop_in_compile;
static bool drop_store, reenter, stop_after_prepare;
static unsigned io_calls, compile_calls, store_calls;
static const char *compile_error;
static data_status_t store_error;
static size_t compiled_bytes, compiled_count;

bool data_store_ready(void) { return ready; }
bool data_store_volume_ready(void) { return mounted; }
uint32_t engine_epoch(void) { return epoch; }
bool engine_epoch_valid(uint32_t e) { return e == epoch; }

const char *data_status_name(data_status_t rc)
{
    switch (rc) {
    case DATA_NOT_FOUND: return "not_found";
    case DATA_CANCELLED: return "cancelled";
    case DATA_LIMIT: return "limit";
    case DATA_IO: return "io";
    case DATA_BUSY: return "busy";
    default: return "unexpected";
    }
}

static file_t *find(const char *path)
{
    for (size_t i = 0; i < used; i++) {
        if (!strcasecmp(files[i].meta.rel, path)) return &files[i];
    }
    return NULL;
}

static void write_file(const char *path, const void *data, size_t len)
{
    file_t *f = find(path);
    if (!f) {
        CHECK(used < DATA_CATALOG_MAX);
        f = &files[used++];
    }
    CHECK(len <= ENGINE_SOURCE_MAX && strlen(path) < sizeof(f->meta.rel));
    strcpy(f->meta.rel, path);
    f->meta.size = len;
    f->meta.rev = revision;
    f->meta.crc32 = 42; // Deliberate collisions: equality must compare actual bytes.
    memcpy(f->data, data, len);
    f->data[len] = 0;
}
#define SEED(path, value) write_file(path, value, strlen(value))

static int compare(const void *a, const void *b)
{
    return strcmp(((const data_catalog_entry_t *)a)->rel, ((const data_catalog_entry_t *)b)->rel);
}

data_status_t data_catalog_list(data_catalog_entry_t *entries, size_t cap, size_t *n, uint64_t *rev)
{
    ++io_calls;
    CHECK(ready && cap >= used);
    for (size_t i = 0; i < used; i++) entries[i] = files[i].meta;
    qsort(entries, used, sizeof(*entries), compare);
    *n = used;
    *rev = revision;
    return DATA_OK;
}

data_status_t data_catalog_read(const char *path, uint64_t rev, void *buf, size_t cap,
                                data_catalog_entry_t *info)
{
    ++io_calls;
    CHECK(ready);
    file_t *f = find(path);
    if (!f) return DATA_NOT_FOUND;
    if (strcmp(f->meta.rel, path) || (rev && f->meta.rev != rev)) return DATA_CONFLICT;
    if (buf && cap < f->meta.size) return DATA_LIMIT;
    if (buf) memcpy(buf, f->data, f->meta.size);
    *info = f->meta;
    return DATA_OK;
}

data_status_t data_catalog_apply(const data_catalog_edit_t *edits, size_t count,
                                 data_catalog_guard_t guard, void *ctx, uint64_t *rev)
{
    ++store_calls;
    ++io_calls;
    CHECK(ready && guard && count && count <= 2);
    for (size_t i = 0; i < count; i++) {
        file_t *f = find(edits[i].rel);
        if ((f ? f->meta.rev : 0) != edits[i].expected_rev) return DATA_CONFLICT;
    }
    if (stop_before_prepare) ++epoch;
    if (!guard(ctx)) return DATA_CANCELLED;
    if (drop_store) ready = mounted = false;
    if (store_error) return store_error;
    if (stop_after_prepare) ++epoch;
    *rev = ++revision;
    for (size_t i = 0; i < count; i++) {
        if (edits[i].deleting) {
            file_t *f = find(edits[i].rel);
            CHECK(f);
            *f = files[--used];
        } else {
            write_file(edits[i].rel, edits[i].data, edits[i].size);
        }
    }
    return DATA_OK;
}

const char *engine_compile_at(uint32_t e, const engine_source_t *sources, size_t count,
                              engine_compile_stats_t *stats)
{
    (void)stats;
    ++compile_calls;
    CHECK(e == epoch && count && count <= 5);
    compiled_count = count;
    compiled_bytes = 0;
    for (size_t i = 0; i < count; ++i) {
        compiled_bytes += sources[i].length;
        if (!sources[i].length || memchr(sources[i].data, 0, sources[i].length)) return "invalid_source";
        if (sources[i].data[0] == '!') return "compile_syntax";
    }
    CHECK(compiled_bytes <= ENGINE_SOURCE_MAX);
    if (stop_in_compile) ++epoch;
    if (reenter) {
        skill_edit_t edit = {SKILL_SCRIPT, "reentrant", "foo", 3, 0, false};
        uint64_t rev;
        EXPECT(skill_registry_apply(&edit, 1, e, &rev), "busy");
    }
    return compile_error;
}

#define SCHEMA "\"parameters\":{\"type\":\"object\",\"properties\":{},\"required\":[],\"additionalProperties\":false}"
#define DOC(name, light, extra) "{\"name\":\"" name "\",\"description\":\"demo\",\"realtime\":{" light SCHEMA "}" extra "}"
#define MANIFEST(name) DOC(name, "", "")
#define DEP(name) DOC(name, "", ",\"libs\":[\"utility\",\"utility\"]")
#define LIGHT DOC("light_scene", "\"allow_light\":true,", "")
static const skill_builtin_t defaults[] = {
    {"light_scene", "return 7", LIGHT},
    {"one", "return 1", MANIFEST("one")},
    {"two", "return 2", MANIFEST("two")},
    {"three", "return 3", MANIFEST("three")},
    {"four", "return 4", MANIFEST("four")},
    {"five", "return 5", MANIFEST("five")},
};

static const skill_view_t *view_of(const skill_snapshot_t *s, const char *name)
{
    for (size_t i = 0; i < skill_snapshot_count(s); i++) {
        const skill_view_t *v = skill_snapshot_at(s, i);
        if (!strcmp(v->manifest->name, name)) return v;
    }
    return NULL;
}

static skill_edit_t edit(skill_kind_t kind, const char *name, const char *text, uint64_t rev)
{
    return (skill_edit_t){kind, name, text, text ? strlen(text) : 0, rev, !text};
}

static const char *change(skill_kind_t kind, const char *name, const char *text, uint64_t rev)
{
    skill_edit_t e = edit(kind, name, text, rev);
    return skill_registry_apply(&e, 1, epoch, &committed);
}

static const char *pair(const char *name, const char *source, const char *json,
                        uint64_t script_rev, uint64_t manifest_rev)
{
    skill_edit_t edits[] = {
        edit(SKILL_MANIFEST, name, json, manifest_rev), edit(SKILL_SCRIPT, name, source, script_rev)
    };
    return skill_registry_apply(edits, 2, epoch, &committed);
}

static void no_store(bool recover)
{
    ready = false;
    mounted = recover;
    EXPECT(skill_registry_init(defaults, 6), recover ? "storage_unavailable" : NULL);
    skill_snapshot_t *s = skill_registry_acquire();
    CHECK(skill_snapshot_count(s) == (recover ? 0u : 6u));
    CHECK(compile_calls == (recover ? 0u : 6u));
    if (!recover) {
        CHECK(view_of(s, "light_scene")->manifest->allow_light);
        CHECK(!strcmp(view_of(s, "three")->source, "return 3"));
    }
    mounted = false;
    EXPECT(skill_registry_init(defaults, 6), "already_initialized");
    skill_entry_t info;
    EXPECT(skill_registry_read(SKILL_SCRIPT, "one", 0, NULL, 0, &info), "storage_unavailable");
    EXPECT(change(SKILL_SCRIPT, "one", "return 9", 1), "storage_unavailable");
    CHECK(io_calls == 0);
    skill_registry_release(s);
}

static void seed_factory(size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char path[64];
        snprintf(path, sizeof(path), "scripts/%s.lua", defaults[i].name);
        SEED(path, defaults[i].source);
        snprintf(path, sizeof(path), "skills/%s.json", defaults[i].name);
        SEED(path, defaults[i].manifest);
    }
}

static void capacity(void)
{
    seed_factory(6);
    EXPECT(skill_registry_init(defaults, 6), NULL);
    const char *labels[] = {"aa", "bb", "cc", "dd", "ee", "ff"};
    const char *json[] = {MANIFEST("aa"), MANIFEST("bb"), MANIFEST("cc"),
                          MANIFEST("dd"), MANIFEST("ee"), MANIFEST("ff")};
    for (size_t i = 0; i < 5; i++)
        EXPECT(pair(labels[i], "return 1", json[i], 0, 0), NULL);
    skill_snapshot_t *s = skill_registry_acquire();
    CHECK(skill_snapshot_count(s) == 11);
    CHECK(skill_snapshot_at(s, 11) == NULL);
    EXPECT(pair("ff", "return 1", json[5], 0, 0), "skill_limit");
    EXPECT(change(SKILL_MANIFEST, "one", NULL, 1), NULL);
    CHECK(!skill_view_live(view_of(s, "one")));
    EXPECT(pair("ff", "return 1", json[5], 0, 0), "skill_limit");
    EXPECT(change(SKILL_MANIFEST, "one", defaults[1].manifest, 0), NULL);
    EXPECT(change(SKILL_MANIFEST, "aa", NULL, 2), NULL);
    EXPECT(pair("ff", "return 1", json[5], 0, 0), NULL);
    CHECK(!skill_view_live(view_of(s, "one")));
    CHECK(!skill_view_live(view_of(s, "aa")));
    CHECK(!view_of(s, "ff"));
    skill_registry_release(s);
}

static void listing(void)
{
    skill_entry_t info[2];
    size_t n, next;
    uint64_t rev;
    EXPECT(skill_registry_list(SKILL_SCRIPT, 0, 0, info, 2, &n, &next, &rev), NULL);
    CHECK(n == 2 && next == 2 && rev == 1 && !strcmp(info[0].name, "Legacy"));
    EXPECT(skill_registry_list(SKILL_SCRIPT, next, rev, info, 2, &n, &next, &rev), NULL);
    CHECK(n == 2 && next == 4);
    EXPECT(skill_registry_list(SKILL_SCRIPT, next, 0, info, 2, &n, &next, &rev), "rev_conflict");
    EXPECT(skill_registry_list(SKILL_SCRIPT, 99, 1, info, 2, &n, &next, &rev), "invalid_cursor");
    EXPECT(skill_registry_list(SKILL_LIB, 0, 0, info, 2, &n, &next, &rev), NULL);
    CHECK(n == 1 && next == 0 && !strcmp(info->name, "utility"));
    EXPECT(skill_registry_read(SKILL_SCRIPT, "missing", 0, NULL, 0, info), "not_found");
    EXPECT(skill_registry_read(SKILL_SCRIPT, "Legacy", 0, NULL, 0, info), NULL);
    CHECK(info->size == 8 && info->rev == 1 && info->crc32 == 42);
    char buf[8];
    EXPECT(skill_registry_read(SKILL_SCRIPT, "Legacy", 1, buf, 7, info), "limit");
    EXPECT(skill_registry_read(SKILL_SCRIPT, "Legacy", 1, buf, sizeof(buf), info), NULL);
    CHECK(!memcmp(buf, "return 0", 8));
    EXPECT(skill_registry_read(SKILL_SCRIPT, "legacy", 0, NULL, 0, info), "invalid_name");
    EXPECT(skill_registry_read(SKILL_SCRIPT, "legacy", 1, NULL, 0, info), "invalid_name");
    EXPECT(skill_registry_read(SKILL_SCRIPT, "Legacy", 2, NULL, 0, info), "rev_conflict");
    EXPECT(change(SKILL_SCRIPT, "Legacy", "return 0", 1), "invalid_name");
    EXPECT(change(SKILL_SCRIPT, "legacy", "return 0", 0), "invalid_name");
    EXPECT(change(SKILL_LIB, "espclaw_private", "return {}", 0), "reserved");
    const char *bad[] = {"", "../a", "a.b", "a/b", "aux", "con", "lpt0", "com9",
                         "012345678901234567890123456789012"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        EXPECT(change(SKILL_SCRIPT, bad[i], "return 0", 0), "invalid_name");
        EXPECT(skill_registry_read(SKILL_SCRIPT, bad[i], 0, NULL, 0, info), "invalid_name");
    }
    EXPECT(change(SKILL_SCRIPT, "orphan", "return 0", 0), "paired_revision_required");
    EXPECT(change(SKILL_MANIFEST, "missing", MANIFEST("missing"), 0), "not_found");
    EXPECT(change(SKILL_SCRIPT, "broken", "return 0", 1), "invalid_manifest");
    EXPECT(change(SKILL_SCRIPT, "light_scene", "return 8", 1), "invalid_manifest");
    EXPECT(change(SKILL_MANIFEST, "light_scene", LIGHT " ", 1), "invalid_manifest");
    EXPECT(change(SKILL_SCRIPT, "standalone", "return 0", 0), NULL);
    EXPECT(skill_registry_list(SKILL_SCRIPT, 2, 1, info, 2, &n, &next, &rev), "rev_conflict");
    EXPECT(change(SKILL_SCRIPT, "standalone", "return 0", 0), "rev_conflict");
    EXPECT(change(SKILL_SCRIPT, "standalone", NULL, 0), "rev_conflict");
    EXPECT(change(SKILL_SCRIPT, "standalone", NULL, revision), NULL);
}

static void failures(void)
{
    unsigned stores = store_calls, compiled = compile_calls;
    uint64_t before = revision;
    skill_edit_t e = edit(SKILL_SCRIPT, "demo", "return 9", 1);
    skill_edit_t invalid[] = {e, e};
    EXPECT(skill_registry_apply(invalid, 2, epoch, &committed), "invalid_args");
    invalid[1] = edit(SKILL_MANIFEST, "orphan", MANIFEST("orphan"), 1);
    EXPECT(skill_registry_apply(invalid, 2, epoch, &committed), "invalid_args");
    invalid[1] = edit(SKILL_MANIFEST, "demo", NULL, 1);
    EXPECT(skill_registry_apply(invalid, 2, epoch, &committed), "invalid_args");
    invalid[1] = edit(SKILL_LIB, "demo", "return 0", 0);
    EXPECT(skill_registry_apply(invalid, 2, epoch, &committed), "invalid_args");
    EXPECT(skill_registry_apply(&e, 1, epoch - 1, &committed), "cancelled");
    EXPECT(change(SKILL_LIB, "utility", "return {}", 1), "library_in_use");
    EXPECT(change(SKILL_LIB, "utility", NULL, 1), "library_in_use");
    EXPECT(change(SKILL_SCRIPT, "demo", NULL, 1), "paired_revision_required");
    EXPECT(pair("demo", NULL, NULL, 1, 42), "rev_conflict");
    EXPECT(pair("demo", "return 9", MANIFEST("other"), 1, 1), "invalid_manifest");
    EXPECT(change(SKILL_MANIFEST, "demo", DOC("demo", "", ",\"libs\":[\"missing\"]"), 1), "not_found");
    CHECK(compile_calls == compiled);
    compile_error = "compile_memory";
    EXPECT(change(SKILL_SCRIPT, "demo", "return 9", 1), compile_error);
    compile_error = "compile_timeout";
    EXPECT(change(SKILL_SCRIPT, "demo", "return 9", 1), compile_error);
    compile_error = NULL;
    EXPECT(change(SKILL_SCRIPT, "demo", "!invalid", 1), "compile_syntax");
    stop_in_compile = true;
    EXPECT(change(SKILL_SCRIPT, "demo", "return 9", 1), "cancelled");
    stop_in_compile = false;
    CHECK(store_calls == stores);
    stop_before_prepare = true;
    EXPECT(change(SKILL_SCRIPT, "demo", "return 9", 1), "cancelled");
    stop_before_prepare = false;
    store_error = DATA_CONFLICT;
    EXPECT(pair("demo", NULL, NULL, 1, 1), "rev_conflict");
    store_error = DATA_IO;
    EXPECT(change(SKILL_SCRIPT, "demo", "return 9", 1), "io");
    store_error = DATA_OK;
    CHECK(revision == before);
    skill_snapshot_t *s = skill_registry_acquire();
    const skill_view_t *v = view_of(s, "demo");
    CHECK(skill_view_live(v) && !strcmp(v->source, "return 0"));
    CHECK(v->manifest->lib_count == 1 && !strcmp(v->libraries[0], "return {}"));
    compiled = compile_calls;
    EXPECT(change(SKILL_MANIFEST, "demo", DEP("demo") " ", 1), NULL);
    CHECK(compile_calls == compiled);
    // A new dependency generation invalidates a previous compilation, even
    // when an external repair writes the same bytes and CRC.
    find("scripts/lib/utility/init.lua")->meta.rev = ++revision;
    EXPECT(change(SKILL_MANIFEST, "demo", DEP("demo"), revision - 1), NULL);
    CHECK(compile_calls == compiled + 1);
    skill_registry_release(s);
}

static atomic_bool end_reader;
static atomic_uint read_loops;

static void *reader(void *arg)
{
    (void)arg;
    do {
        skill_snapshot_t *s = skill_registry_acquire();
        const skill_view_t *v = view_of(s, "demo");
        if (v && skill_view_live(v)) {
            if (v->size != strlen(v->source) || strncmp(v->source, "return ", 7) ||
                v->manifest->lib_count != 1 || strcmp(v->libraries[0], "return {}")) abort();
        }
        skill_registry_release(s);
        atomic_fetch_add(&read_loops, 1);
    } while (!atomic_load(&end_reader));
    return NULL;
}

static void generations(void)
{
    skill_snapshot_t *held[21];
    held[0] = skill_registry_acquire();
    uint64_t sr = 1, mr = revision;
    pthread_t thread;
    CHECK(!pthread_create(&thread, NULL, reader, NULL));
    while (!atomic_load(&read_loops)) { }
    char source[32];
    for (unsigned i = 1; i <= 20; i++) {
        snprintf(source, sizeof(source), "return %u", i);
        reenter = i == 1;
        EXPECT(pair("demo", source, DEP("demo"), sr, mr), NULL);
        reenter = false;
        CHECK(committed == revision && find("scripts/demo.lua")->meta.rev == revision &&
              find("skills/demo.json")->meta.rev == revision);
        sr = mr = revision;
        held[i] = skill_registry_acquire();
        CHECK(!strcmp(view_of(held[i], "demo")->source, source));
        for (unsigned j = 0; j <= i; j++) {
            snprintf(source, sizeof(source), "return %u", j);
            const skill_view_t *v = view_of(held[j], "demo");
            CHECK(skill_view_live(v) && !strcmp(v->source, source));
        }
    }
    unsigned calls = compile_calls;
    // Script-only replacement must compile against the retained manifest.
    EXPECT(change(SKILL_SCRIPT, "demo", "return 21", sr), NULL);
    sr = revision;
    CHECK(compiled_count == 2 && compile_calls == calls + 1);
    EXPECT(pair("demo", NULL, NULL, sr, sr), "rev_conflict");
    stop_after_prepare = true;
    EXPECT(pair("demo", NULL, NULL, sr, mr), NULL);
    stop_after_prepare = false;
    CHECK(!find("scripts/demo.lua") && !find("skills/demo.json"));
    EXPECT(pair("demo", "return 22", DEP("demo"), 0, 0), NULL);
    atomic_store(&end_reader, true);
    CHECK(!pthread_join(thread, NULL));
    for (unsigned i = 0; i <= 20; i++) {
        CHECK(!skill_view_live(view_of(held[i], "demo")));
        CHECK(skill_view_live(view_of(held[i], "light_scene")));
        skill_registry_release(held[i]);
    }
    skill_snapshot_t *latest = skill_registry_acquire();
    CHECK(skill_view_live(view_of(latest, "demo")));
    EXPECT(change(SKILL_MANIFEST, "demo", NULL, revision), NULL);
    CHECK(find("scripts/demo.lua") && !find("skills/demo.json"));
    CHECK(!skill_view_live(view_of(latest, "demo")));
    EXPECT(change(SKILL_LIB, "utility", NULL, find("scripts/lib/utility/init.lua")->meta.rev), NULL);
    CHECK(!strcmp(view_of(latest, "demo")->libraries[0], "return {}"));
    skill_registry_release(latest);
}

static void pinned_library(void)
{
    EXPECT(change(SKILL_LIB, "utility", "return 'original'", 0), NULL);
    uint64_t library = revision;
    EXPECT(pair("pin", "return require('utility')", DEP("pin"), 0, 0), NULL);
    skill_snapshot_t *old = skill_registry_acquire();
    const skill_view_t *v = view_of(old, "pin");
    EXPECT(pair("pin", "return 'updated'", MANIFEST("pin"), revision, revision), NULL);
    uint64_t pair_rev = revision;
    skill_snapshot_t *updated = skill_registry_acquire();
    EXPECT(change(SKILL_LIB, "utility", NULL, library), NULL);
    CHECK(!find("scripts/lib/utility/init.lua"));
    unsigned io = io_calls, compiles = compile_calls;
    qr_lua_result_t result;
    EXPECT(qr_lua_run_bundle(v, NULL, 0, &result), NULL);
    CHECK(!strcmp(result.text, "original"));
    EXPECT(qr_lua_run_bundle(view_of(updated, "pin"), NULL, 0, &result), NULL);
    CHECK(!strcmp(result.text, "updated"));
    CHECK(io_calls == io && compile_calls == compiles);
    EXPECT(pair("pin", NULL, NULL, pair_rev, pair_rev), NULL);
    CHECK(!skill_view_live(v) && !skill_view_live(view_of(updated, "pin")));
    EXPECT(qr_lua_run_bundle(v, NULL, 0, &result), "cancelled");
    CHECK(!result.text[0] && !result.set_light);
    skill_registry_release(updated);
    skill_registry_release(old);
}

static void budgets(void)
{
    static char source[ENGINE_SOURCE_MAX + 2];
    skill_edit_t binary = {SKILL_SCRIPT, "binary", "a\0b", 3, 0, false};
    EXPECT(skill_registry_apply(&binary, 1, epoch, &committed), "invalid_source");
    CHECK(!find("scripts/binary.lua"));
    memset(source, ' ', sizeof(source) - 1);
    EXPECT(change(SKILL_SCRIPT, "long", source, 0), "entry_too_large");
    EXPECT(change(SKILL_LIB, "long", source, 0), "entry_too_large");
    source[1025] = 0;
    EXPECT(change(SKILL_MANIFEST, "long", source, 0), "entry_too_large");
    source[1025] = ' ';
    source[ENGINE_SOURCE_MAX] = 0;
    EXPECT(change(SKILL_SCRIPT, "long", source, 0), NULL);
    CHECK(compiled_bytes == ENGINE_SOURCE_MAX && compiled_count == 1);
    char exact[SKILL_MANIFEST_MAX_BYTES + 1] = MANIFEST("long");
    size_t suffix = strlen(exact);
    memset(exact + suffix, ' ', SKILL_MANIFEST_MAX_BYTES - suffix);
    EXPECT(change(SKILL_MANIFEST, "long", exact, 0), NULL);
    CHECK(compiled_count == 1 && compiled_bytes == ENGINE_SOURCE_MAX);
    EXPECT(change(SKILL_LIB, "a", " ", 0), NULL);
    EXPECT(change(SKILL_LIB, "b", " ", 0), NULL);
    EXPECT(change(SKILL_LIB, "c", " ", 0), NULL);
    EXPECT(change(SKILL_LIB, "d", " ", 0), NULL);
    const char *json = DOC("bundle", "", ",\"libs\":[\"a\",\"b\",\"c\",\"d\"]");
    source[ENGINE_SOURCE_MAX - 3] = 0;
    unsigned before = compile_calls;
    EXPECT(pair("bundle", source, json, 0, 0), "bundle_too_large");
    CHECK(compile_calls == before && !find("scripts/bundle.lua"));
    source[ENGINE_SOURCE_MAX - 4] = 0;
    EXPECT(pair("bundle", source, json, 0, 0), NULL);
    CHECK(compiled_bytes == ENGINE_SOURCE_MAX && compiled_count == 5);
    skill_snapshot_t *s = skill_registry_acquire();
    const skill_view_t *v = view_of(s, "bundle");
    CHECK(v && v->size == ENGINE_SOURCE_MAX - 4 && strlen(v->source) == v->size);
    for (size_t i = 0; i < 4; i++)
        CHECK(v->library_sizes[i] == 1 && !strcmp(v->libraries[i], " "));
    EXPECT(change(SKILL_MANIFEST, "bundle", DOC("bundle", "", ",\"libs\":[\"a\",\"a\"]"),
                  revision), NULL);
    CHECK(compiled_count == 2 && compiled_bytes == ENGINE_SOURCE_MAX - 3);
    CHECK(v->manifest->lib_count == 4);
    skill_registry_release(s);
}

static void mounted_suite(void)
{
    seed_factory(1);
    SEED("scripts/Legacy.lua", "return 0");
    SEED("scripts/lib/utility/init.lua", "return {}");
    SEED("scripts/demo.lua", "return 0");
    SEED("skills/demo.json", DEP("demo"));
    SEED("scripts/broken.lua", "return 0");
    SEED("skills/broken.json", "{}");
    SEED("skills/orphan.json", MANIFEST("orphan"));
    SEED("scripts/bad.lua", "!syntax");
    SEED("skills/bad.json", MANIFEST("bad"));
    EXPECT(skill_registry_init(defaults, 6), NULL);
    CHECK(compile_calls == 3);
    unsigned before = io_calls;
    for (int i = 0; i < 100; i++) {
        skill_snapshot_t *s = skill_registry_acquire();
        CHECK(skill_snapshot_count(s) == 2);
        CHECK(!view_of(s, "one") && !view_of(s, "broken") && !view_of(s, "bad"));
        CHECK(view_of(s, "light_scene")->manifest->allow_light);
        skill_registry_retain(s);
        skill_registry_release(s);
        CHECK(skill_view_live(view_of(s, "demo")));
        skill_registry_release(s);
    }
    CHECK(before == io_calls && compile_calls == 3);
    listing();
    failures();
    generations();
    pinned_library();
    budgets();
    skill_snapshot_t *old = skill_registry_acquire();
    drop_store = true;
    store_error = DATA_IO;
    EXPECT(change(SKILL_MANIFEST, "bundle", NULL, revision), "io");
    CHECK(!skill_view_live(view_of(old, "bundle")));
    EXPECT(skill_registry_init(defaults, 6), "already_initialized");
    skill_snapshot_t *s = skill_registry_acquire();
    CHECK(!view_of(s, "one") && !view_of(s, "bundle"));
    EXPECT(change(SKILL_SCRIPT, "foo", "return 0", 0), "storage_unavailable");
    skill_registry_release(s);
    skill_registry_release(old);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    if (!strcmp(argv[1], "fallback")) no_store(false);
    else if (!strcmp(argv[1], "recovery")) no_store(true);
    else if (!strcmp(argv[1], "mounted")) mounted_suite();
    else if (!strcmp(argv[1], "capacity")) capacity();
    else return 1;
    printf("%u\n", checks);
    return 0;
}

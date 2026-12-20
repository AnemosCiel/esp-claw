// SPDX-License-Identifier: Apache-2.0
#include "claw_paths.h"
#include "data_catalog.h"
#include "qr_script_store.h"
#include "skill_registry.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

typedef struct {
    char path[DATA_CATALOG_PATH], bytes[4097];
    size_t len;
    bool tomb;
} entry_t;

static entry_t entries[24];
static size_t used, pairs, calls, fail_at, reads;
static bool ready, marked, fail_mark, changed_rev;
static data_status_t reread_status;
static const skill_builtin_t *builtins;
static const char root[] = "data/scripts";
static const char script[] = "scripts/light_scene.lua", manifest[] = "skills/light_scene.json";
static const char lib[] = "scripts/lib/espclaw_units/init.lua", cli[] = "scripts/espclaw_units.lua";

static void reset(void)
{
    used = pairs = calls = fail_at = reads = 0;
    marked = fail_mark = changed_rev = false;
    reread_status = DATA_OK;
    ready = true;
}

static entry_t *find(const char *path)
{
    for (size_t i = 0; i < used; ++i)
        if (!strcasecmp(entries[i].path, path)) return &entries[i];
    return NULL;
}

static void put(const char *path, const void *data, size_t size)
{
    CHECK(!find(path) && used < 24 && strlen(path) < DATA_CATALOG_PATH && size <= 4096);
    entry_t *e = &entries[used++];
    strcpy(e->path, path);
    e->tomb = !data;
    e->len = size;
    if (data) memcpy(e->bytes, data, size);
    e->bytes[size] = 0;
}

static void verify(const char *path, const char *bytes, size_t size)
{
    char expected[4097];
    FILE *f = fopen(path, "rb");
    CHECK(f && fread(expected, 1, sizeof(expected), f) == size && feof(f));
    CHECK(!memcmp(expected, bytes, size) && !fclose(f));
}

const char *skill_registry_init(const skill_builtin_t *table, size_t count)
{
    CHECK(table && count == 6 && !ready);
    builtins = table;
    for (size_t i = 0; i < count; ++i) {
        char path[DATA_CATALOG_PATH];
        for (size_t j = 0; j < i; ++j) CHECK(strcmp(table[i].name, table[j].name));
        snprintf(path, sizeof(path), "scripts/%s.lua", table[i].name);
        verify(path, table[i].source, strlen(table[i].source));
        snprintf(path, sizeof(path), "skills/%s.json", table[i].name);
        verify(path, table[i].manifest, strlen(table[i].manifest));
    }
    return NULL;
}

esp_err_t claw_paths_join(claw_path_root_t base, const char *rel, char *out, size_t cap)
{
    CHECK(base == CLAW_PATH_DATA && !strcmp(rel, "scripts") && cap >= sizeof(root));
    strcpy(out, root);
    return ESP_OK;
}

bool data_store_ready(void) { return ready; }
const char *data_status_name(data_status_t s) { CHECK(s != DATA_OK); return "error"; }
data_status_t data_marked(data_marker_t m, bool *done)
{
    CHECK(ready && m == DATA_SEED_DONE);
    *done = marked;
    return DATA_OK;
}
data_status_t data_mark(data_marker_t m)
{
    CHECK(ready && !marked && m == DATA_SEED_DONE);
    if (fail_mark) return DATA_FULL;
    marked = true;
    return DATA_OK;
}
data_status_t data_write(const char *p, const void *b, size_t n, uint64_t r, bool c)
{
    (void)p; (void)b; (void)n; (void)r; (void)c;
    CHECK(false);
    return DATA_IO;
}

data_status_t data_catalog_read(const char *rel, uint64_t rev, void *buf, size_t cap,
                                data_catalog_entry_t *info)
{
    CHECK(ready && !marked);
    ++reads;
    entry_t *e = find(rel);
    if (e && strcmp(e->path, rel)) return DATA_CONFLICT;
    if (!e || e->tomb) return DATA_NOT_FOUND;
    CHECK(buf ? (cap >= e->len && rev == 42) : (!cap && !rev));
    if (buf && reread_status != DATA_OK) return reread_status;
    strcpy(info->rel, e->path);
    info->size = e->len;
    info->rev = buf && changed_rev ? 43 : 42;
    info->crc32 = 0;
    if (buf) memcpy(buf, e->bytes, e->len);
    return DATA_OK;
}

data_status_t data_catalog_seed(const data_catalog_edit_t *edits, size_t count, uint64_t *rev)
{
    CHECK(ready && !marked && (count == 1 || count == 2));
    if (++calls == fail_at) return DATA_IO;
    for (size_t i = 0; i < count; ++i) {
        CHECK(!edits[i].expected_rev && !edits[i].deleting && edits[i].size);
        if (find(edits[i].rel)) return DATA_EXISTS;
    }
    if (count == 2) {
        char stem[33], expected[DATA_CATALOG_PATH];
        CHECK(sscanf(edits[0].rel, "scripts/%32[a-z_].lua", stem) == 1);
        snprintf(expected, sizeof(expected), "skills/%s.json", stem);
        CHECK(!strcmp(expected, edits[1].rel));
        ++pairs;
    }
    for (size_t i = 0; i < count; ++i) put(edits[i].rel, edits[i].data, edits[i].size);
    if (rev) *rev = 42;
    return DATA_OK;
}

int main(void)
{
    CHECK(qr_script_seed(root) && !calls && !reads);
    qr_skills_registry_init();
    CHECK(builtins && !reads);
    reset();
    CHECK(qr_script_seed("wrong/scripts") && !calls && !reads);
    CHECK(!qr_script_seed(root) && marked && used == 18 && pairs == 6);
    for (size_t i = 0; i < used; ++i) verify(entries[i].path, entries[i].bytes, entries[i].len);
    entry_t original[] = {*find(script), *find(manifest), *find(lib), *find(cli)};
    used = 0;
    CHECK(!qr_script_seed(root) && !used);
    for (size_t i = 0; i < 4; ++i) {
        entry_t *e = &original[i], *other = &original[i ^ 1];
        reset();
        put(e->path, e->bytes, e->len);
        CHECK(!qr_script_seed(root) && marked && used == 18);
        CHECK(find(other->path) && !strcmp(find(other->path)->bytes, other->bytes));
        reset();
        put(e->path, e->bytes, e->len);
        find(e->path)->bytes[0] ^= 1;
        CHECK(!qr_script_seed(root) && !find(other->path) && marked);
        CHECK(find(e->path)->bytes[0] == (e->bytes[0] ^ 1));
        reset();
        put(e->path, NULL, 0);
        CHECK(!qr_script_seed(root) && marked && find(e->path)->tomb);
        if (i != 3) CHECK(!find(other->path));
        reset();
        put(e->path, NULL, 0);
        put(other->path, other->bytes, other->len);
        CHECK(!qr_script_seed(root) && marked && find(e->path)->tomb);
        CHECK(!strcmp(find(other->path)->bytes, other->bytes));
    }
    reset();
    put("scripts/LIGHT_scene.lua", original[0].bytes, original[0].len);
    put("scripts/light_scene_old.lua", "user", 4);
    CHECK(!qr_script_seed(root) && marked && !find(manifest) && pairs == 5 && used == 18);
    CHECK(!strcmp(find("scripts/light_scene_old.lua")->bytes, "user"));
    reset();
    put("skills/LIGHT_scene.json", "unknown", 7);
    CHECK(!qr_script_seed(root) && marked && !find(script) && used == 17);
    CHECK(!strcmp(find(manifest)->bytes, "unknown"));
    reset();
    put("scripts/lib/ESPCLAW_UNITS/init.lua", original[2].bytes, original[2].len);
    CHECK(!qr_script_seed(root) && marked && !find(cli) && used == 17);
    reset();
    put(script, original[0].bytes, original[0].len + 1);
    CHECK(!qr_script_seed(root) && !find(manifest));
    reset();
    put(script, "unknown", 7);
    put(manifest, "user", 4);
    CHECK(!qr_script_seed(root) && !strcmp(find(script)->bytes, "unknown"));
    CHECK(!strcmp(find(manifest)->bytes, "user"));
    reset();
    put(script, "unknown", 7);
    CHECK(!qr_script_seed(root) && !find(manifest) && !strcmp(find(script)->bytes, "unknown"));
    reset();
    put(script, original[0].bytes, original[0].len);
    reread_status = DATA_IO;
    CHECK(qr_script_seed(root) && !marked && !find(manifest));
    reread_status = DATA_OK;
    CHECK(!qr_script_seed(root) && marked && find(manifest));
    const data_status_t changes[] = {DATA_CONFLICT, DATA_NOT_FOUND, DATA_OK};
    for (size_t i = 0; i < sizeof(changes) / sizeof(changes[0]); ++i) {
        reset();
        put(script, original[0].bytes, original[0].len);
        reread_status = changes[i];
        changed_rev = reread_status == DATA_OK;
        CHECK(!qr_script_seed(root) && marked && !find(manifest) && pairs == 5 && used == 17);
        CHECK(!strcmp(find(script)->bytes, original[0].bytes));
    }
    for (size_t i = 1; i <= 12; ++i) {
        reset();
        fail_at = i;
        CHECK(qr_script_seed(root) && !marked);
        CHECK(!qr_script_seed(root) && marked && used == 18);
    }
    reset();
    fail_mark = true;
    CHECK(qr_script_seed(root) && !marked && used == 18);
    fail_mark = false;
    size_t before = calls;
    CHECK(!qr_script_seed(root) && marked && calls == before);
    printf("seed3: %u/%u checks PASS\n", checks, checks);
    return 0;
}

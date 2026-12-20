// SPDX-License-Identifier: Apache-2.0
#include "store_priv.h"
#include "data_catalog.h"
#include "store_host.h"
#include "esp_timer.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(path) _mkdir(path)
#else
#define make_dir(path) mkdir(path, 0700)
#endif

#define COUNT(a) (sizeof(a) / sizeof(*(a)))
#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "store check failed at %d: %s (%s, %s)\n", __LINE__, #expr, \
                volume, data_store_reason()); \
        exit(1); \
    } \
    ++checks; \
} while (0)

static unsigned checks;
static char volume[32];
static const char *cut;
static data_status_t injected;
static unsigned prepares;
static const char script[] = "scripts/demo.lua";
static const char profile[] = "profile/people.json";
static char upload[DATA_FILE_MAX];

data_status_t data_test_cut(const char *stage)
{
    if (!strcmp(stage, "after_prepare")) ++prepares;
    if (!cut || strcmp(stage, cut)) return DATA_OK;
    cut = NULL;
    return injected;
}

static void fail_once(const char *stage, data_status_t status)
{
    assert(!cut);
    cut = stage;
    injected = status;
}

static void empty_volume(void)
{
    static int next;
    snprintf(volume, sizeof(volume), "volume%d", ++next);
    assert(make_dir(volume) == 0);
    host_volume(volume);
}

static void fresh(void)
{
    empty_volume();
    CHECK(data_test_reboot() == DATA_OK && data_store_ready());
}

static const char *raw(const char *rel)
{
    static char path[160];
    int n = snprintf(path, sizeof(path), "%s/%s", volume, rel);
    assert(n > 0 && (size_t)n < sizeof(path));
    return path;
}

static void put(const char *name, const void *value, size_t n)
{
    FILE *f = fopen(raw(name), "wb");
    assert(f && fwrite(value, 1, n, f) == n && fclose(f) == 0);
}

static long file_size(const char *name)
{
    FILE *f = fopen(raw(name), "rb");
    if (!f) return -1;
    assert(fseek(f, 0, SEEK_END) == 0);
    long size = ftell(f);
    assert(fclose(f) == 0);
    return size;
}

static void damage(const char *name)
{
    FILE *f = fopen(raw(name), "r+b");
    assert(f);
    int c = fgetc(f);
    assert(c != EOF && fseek(f, 0, SEEK_SET) == 0 && fputc(c ^ 1, f) != EOF && fclose(f) == 0);
}

static void expect_file(const char *name, const void *value, size_t n)
{
    char actual[DATA_FILE_MAX];
    size_t size = 99;
    data_status_t rc = data_read(name, actual, sizeof(actual), &size);
    if (!value) CHECK(rc == DATA_NOT_FOUND && !size);
    else CHECK(rc == DATA_OK && size == n && !memcmp(actual, value, n));
}

static void expect_flags(bool seeded, bool migrated)
{
    bool done;
    CHECK(data_marked(DATA_SEED_DONE, &done) == DATA_OK && done == seeded);
    CHECK(data_marked(DATA_QRP1_DONE, &done) == DATA_OK && done == migrated);
}

static void expect_fault(const char *reason)
{
    CHECK(data_test_reboot() != DATA_OK && !data_store_ready());
    CHECK(!strcmp(data_store_reason(), reason));
    CHECK(data_write(script, "x", 1, 0, false) == DATA_READ_ONLY);
    CHECK(data_mark(DATA_SEED_DONE) == DATA_READ_ONLY);
}

static void boot_tests(void)
{
    empty_volume();
    assert(make_dir(raw("scripts")) == 0);
    put(script, "existing", 8);
    CHECK(!data_store_ready() && data_delete(script, 1) == DATA_READ_ONLY);
    CHECK(data_store_start() == DATA_OK && data_store_start() == DATA_OK);
    CHECK(!strcmp(data_store_reason(), "ok") && !strcmp(data_status_name(DATA_FULL), "full"));
    CHECK(file_size("state/j0.bin") == 4096 && file_size("state/j1.bin") == 4096);
    expect_flags(false, false);
    expect_file(script, "existing", 8);
    CHECK(data_write(script, "seed", 4, 1, true) == DATA_EXISTS);
    host_fail_allocation();
    CHECK(data_delete(script, 1) == DATA_BUSY);
    expect_file(script, "existing", 8);
    host_mount_fault(true);
    CHECK(!data_store_ready() && data_delete(script, 1) == DATA_READ_ONLY);
    expect_fault("storage_io_failed");
    host_mount_fault(false);
    CHECK(data_test_reboot() == DATA_OK);
    expect_file(script, "existing", 8);

    const char *init[] = {"allocate_j0", "allocate_j1"};
    for (size_t i = 0; i < COUNT(init); ++i) {
        empty_volume();
        fail_once(init[i], DATA_FULL);
        CHECK(data_test_reboot() == DATA_FULL && !cut && !data_store_ready());
        CHECK(data_test_reboot() == DATA_OK);
        CHECK(file_size("state/j0.bin") == 4096 && file_size("state/j1.bin") == 4096);
    }
    empty_volume();
    assert(make_dir(raw("state")) == 0);
    put("state/j0.bin", (char[20]){0}, 20);
    CHECK(data_test_reboot() == DATA_OK && file_size("state/j0.bin") == 4096);
    empty_volume();
    assert(make_dir(raw("profile")) == 0);
    put(profile, "legacy?", 7);
    expect_fault("journal_missing");
    CHECK(file_size(profile) == 7 && file_size("state/j0.bin") < 0);

    // Factory files have no prior transactions. Seed completion is explicit.
    empty_volume();
    assert(make_dir(raw("state")) == 0);
    put("state/j0.bin", (char[4096]){0}, 4096);
    put("state/j1.bin", (char[4096]){0}, 4096);
    put("state/seed.ok", "SEED1\n", 6);
    CHECK(data_test_reboot() == DATA_OK);
    expect_flags(true, false);
    put("state/seed.ok", "bad", 3);
    expect_fault("marker_invalid");
}

static void api_tests(void)
{
    fresh();
    const char *bad[] = {NULL, "", "/scripts/foo.lua", "../bad", "scripts/_/x.lua",
                         "scripts/../a.lua", "scripts/a..lua", "scripts/a.lua.bak",
                         "scripts/a.lua.del", "scripts/a.lua.new", "scripts/CON.lua",
                         "scripts/Com1.lua", "scripts/LPT0.lua", "scripts/a\\b.lua",
                         "scripts/123456789012345678901234567890123.lua",
                         "profile/else.json", "skills/a.lua", "state/seed.ok",
                         "state/j0.bin", "kv/0_61.bin", "scripts/lib/x/init.lua.bak"};
    for (size_t i = 0; i < COUNT(bad); ++i) {
        CHECK(data_write(bad[i], "x", 1, 1, false) == DATA_INVALID);
    }
    CHECK(data_write(script, upload, sizeof(upload) + 1, 1, false) == DATA_LIMIT);
    CHECK(data_write(script, NULL, 1, 1, false) == DATA_INVALID);
    CHECK(data_mark((data_marker_t)2) == DATA_INVALID);
    CHECK(data_marked(DATA_SEED_DONE, NULL) == DATA_INVALID);
    CHECK(data_write("scripts/lib/demo/init.lua", "lib", 3, 1, true) == DATA_OK);
    CHECK(data_write("skills/demo.json", "{}", 2, 1, true) == DATA_OK);
    CHECK(data_write(script, upload, sizeof(upload), 42, true) == DATA_OK);
    expect_file(script, upload, sizeof(upload));
    char buf[] = "unchanged";
    size_t len = 1;
    CHECK(data_read(script, buf, sizeof(buf), &len) == DATA_LIMIT && !len && !strcmp(buf, "unchanged"));
    CHECK(data_delete(script, 43) == DATA_OK && data_delete(script, 43) == DATA_NOT_FOUND);
    CHECK(data_write(script, "seed", 4, 44, true) == DATA_EXISTS);
    CHECK(data_mark(DATA_SEED_DONE) == DATA_OK);
    expect_flags(true, false);
    CHECK(data_write(profile, "profile", 7, 1, true) == DATA_OK);
    CHECK(data_mark(DATA_QRP1_DONE) == DATA_OK);
    unsigned before = prepares;
    CHECK(data_mark(DATA_SEED_DONE) == DATA_OK && data_mark(DATA_QRP1_DONE) == DATA_OK);
    CHECK(prepares == before && data_test_reboot() == DATA_OK);
    expect_flags(true, true);
    expect_file(script, NULL, 0);
    CHECK(file_size("scripts/demo.lua.del") > 0 && data_write(script, "seed", 4, 1, true) == DATA_EXISTS);
    CHECK(data_write(script, "manual", 6, 46, false) == DATA_OK);
    CHECK(data_test_reboot() == DATA_OK && file_size("scripts/demo.lua.del") < 0);
    expect_file(script, "manual", 6);
    expect_file("scripts/lib/demo/init.lua", "lib", 3);
    expect_file("skills/demo.json", "{}", 2);
    assert(!remove(raw("state/seed.ok")));
    expect_fault("marker_conflict");
    CHECK(file_size("state/seed.ok") < 0);
}

static void cut_tests(void)
{
    static const char *steps[] = {
        "before_data", "data_chunk", "after_data", "prepare_torn", "prepare_sync", "after_prepare",
        "after_backup", "after_publish", "after_verify", "commit_torn", "commit_sync",
        "after_commit", "after_cleanup"
    };
    for (size_t i = 0; i < COUNT(steps); ++i) {
        for (unsigned deleting = 0; deleting < 2; ++deleting) {
            if (deleting && !strcmp(steps[i], "data_chunk")) continue;
            fresh();
            CHECK(data_write(script, "old", 3, 8, true) == DATA_OK);
            fail_once(steps[i], DATA_IO);
            data_status_t rc = deleting ? data_delete(script, 9) :
                               data_write(script, upload, 12288, 9, false);
            CHECK(rc == DATA_IO && !cut);
            if (!strcmp(steps[i], "data_chunk")) CHECK(file_size("scripts/demo.lua.new") == 4096);
            for (unsigned reboot = 0; reboot < 2; ++reboot) {
                CHECK(data_test_reboot() == DATA_OK);
                if (i < 4) expect_file(script, "old", 3);
                else if (deleting) expect_file(script, NULL, 0);
                else expect_file(script, upload, 12288);
                CHECK(file_size("scripts/demo.lua.bak") < 0);
                CHECK(data_write(script, "default", 7, 1, true) == DATA_EXISTS);
            }
        }
    }

    // Every transition that can still happen on recovery can itself tear.
    for (size_t i = 6; i < COUNT(steps); ++i) {
        fresh();
        CHECK(data_write(profile, "old", 3, 1, true) == DATA_OK);
        fail_once("after_prepare", DATA_IO);
        CHECK(data_write(profile, "new", 3, 2, false) == DATA_IO && !cut);
        fail_once(steps[i], DATA_IO);
        CHECK(data_test_reboot() == DATA_IO && !cut);
        CHECK(data_test_reboot() == DATA_OK);
        expect_file(profile, "new", 3);
        CHECK(file_size("profile/people.json.bak") < 0);
        CHECK(data_test_reboot() == DATA_OK);
        expect_file(profile, "new", 3);
    }

    fresh();
    CHECK(data_write(script, "old", 3, 1, true) == DATA_OK);
    fail_once("data_chunk", DATA_FULL);
    CHECK(data_write(script, upload, 12288, 2, false) == DATA_FULL && !cut && data_store_ready());
    expect_file(script, "old", 3);
    CHECK(file_size("scripts/demo.lua.new") < 0);
    fail_once("after_backup", DATA_FULL);
    CHECK(data_write(script, upload, 12288, 2, false) == DATA_FULL && !cut && !data_store_ready());
    CHECK(data_test_reboot() == DATA_OK);
    expect_file(script, upload, 12288);
    fail_once("after_prepare", DATA_IO);
    CHECK(data_mark(DATA_QRP1_DONE) == DATA_IO && !cut);
    CHECK(data_test_reboot() == DATA_OK);
    expect_flags(false, true);
}

static void corruption_tests(void)
{
    empty_volume();
    assert(make_dir(raw("state")) == 0);
    put("state/seed.ok.bak", "SEED1\n", 6);
    expect_fault("journal_missing");
    CHECK(file_size("state/j0.bin") < 0);
    fresh();
    CHECK(data_mark(DATA_SEED_DONE) == DATA_OK);
    CHECK(data_write(script, "old", 3, 1, true) == DATA_OK);
    fail_once("after_prepare", DATA_IO);
    CHECK(data_write(script, "newer", 5, 2, false) == DATA_IO && !cut);
    assert(!remove(raw("state/seed.ok")));
    expect_fault("marker_conflict");
    CHECK(file_size(script) == 3 && file_size("scripts/demo.lua.new") == 5);
    fresh();
    CHECK(data_write(script, "old", 3, 1, true) == DATA_OK);
    fail_once("after_commit", DATA_IO);
    CHECK(data_write(script, "newer", 5, 2, false) == DATA_IO && !cut);
    put("scripts/demo.lua.new", "extra", 5);
    expect_fault("stage_conflict");
    CHECK(file_size(script) == 5 && file_size("scripts/demo.lua.bak") == 3);
    fresh();
    CHECK(data_write(script, "old", 3, 1, true) == DATA_OK);
    damage("state/j0.bin");
    CHECK(data_test_reboot() == DATA_OK);
    expect_file(script, "old", 3);
    damage("state/j1.bin");
    expect_fault("journal_corrupt");
    CHECK(file_size(script) == 3);
    fresh();
    CHECK(data_write(script, "old", 3, 1, true) == DATA_OK);
    damage("state/j1.bin");
    CHECK(data_test_reboot() == DATA_OK);
    expect_file(script, "old", 3);
    assert(!remove(raw("state/j0.bin")));
    expect_fault("journal_missing");
    fresh();
    CHECK(data_write(script, "old", 3, 1, true) == DATA_OK);
    fail_once("after_prepare", DATA_IO);
    CHECK(data_write(script, "new", 3, 2, false) == DATA_IO && !cut);
    damage("scripts/demo.lua.new");
    expect_fault("stage_conflict");
    CHECK(file_size(script) == 3 && file_size("scripts/demo.lua.new") == 3);
    fresh();
    CHECK(data_write(script, "old", 3, 1, true) == DATA_OK);
    fail_once("after_backup", DATA_IO);
    CHECK(data_delete(script, 2) == DATA_IO && !cut);
    damage("scripts/demo.lua.bak");
    expect_fault("backup_conflict");
    CHECK(file_size(script) < 0 && file_size("scripts/demo.lua.bak") == 3);
    fresh();
    CHECK(data_write(script, "old", 3, 1, true) == DATA_OK);
    CHECK(data_delete(script, 2) == DATA_OK);
    put(script, "old", 3);
    expect_fault("data_conflict");
    fresh();
    CHECK(data_mark(DATA_QRP1_DONE) == DATA_OK);
    CHECK(data_write(script, "old", 3, 1, true) == DATA_OK);
    assert(!remove(raw("state/qrp1.ok")));
    expect_fault("marker_conflict");
    fresh();
    put("state/seed.ok.del", "DELETED1\n", 9);
    expect_fault("marker_invalid");
}

static void kv_tests(void)
{
    fresh();
    char buf[DATA_KV_VALUE_MAX];
    size_t n;
    CHECK(data_kv_set(4, "s", "k", "v", 1) == DATA_INVALID);
    CHECK(data_kv_set(0, "", "k", "v", 1) == DATA_INVALID);
    CHECK(data_kv_set(0, "s", "", "v", 1) == DATA_INVALID);
    CHECK(data_kv_set(0, "../", "k", "v", 1) == DATA_INVALID);
    CHECK(data_kv_set(0, "s", "a/b", "v", 1) == DATA_INVALID);
    CHECK(data_kv_set(0, "s", "k", NULL, 1) == DATA_INVALID);
    CHECK(data_kv_set(0, "s", "k", upload, 1025) == DATA_LIMIT);
    CHECK(data_kv_set(0, "s", "123456789012345678901234567890123", "v", 1) == DATA_INVALID);
    CHECK(data_kv_get(0, "s", "k", buf, sizeof(buf), &n) == DATA_NOT_FOUND && !n);
    CHECK(data_kv_set(0, "s", "k", "v", 1) == DATA_OK);
    unsigned before = prepares;
    CHECK(data_kv_set(0, "s", "k", "v", 1) == DATA_OK && prepares == before);
    CHECK(data_kv_set(0, "s", "m", "v", 1) == DATA_RATE && prepares == before);
    CHECK(data_kv_set(1, "s", "k", "a", 1) == DATA_OK);
    CHECK(data_kv_set(0, "S", "k", "b", 1) == DATA_OK);
    CHECK(data_kv_get(1, "s", "k", buf, sizeof(buf), &n) == DATA_OK && n == 1 && *buf == 'a');
    CHECK(data_kv_get(0, "S", "k", buf, sizeof(buf), &n) == DATA_OK && n == 1 && *buf == 'b');
    CHECK(data_kv_get(0, "s", "k", buf, sizeof(buf), &n) == DATA_OK && n == 1 && *buf == 'v');
    host_advance(DS_RATE_MS * 1000 - 1);
    CHECK(data_kv_set(0, "s", "k", "2", 1) == DATA_RATE);
    host_advance(1);
    CHECK(data_kv_set(0, "s", "k", "2", 1) == DATA_OK);
    CHECK(data_kv_set(3, "empty", "key", NULL, 0) == DATA_OK);
    CHECK(data_kv_get(3, "empty", "key", buf, 0, &n) == DATA_OK && !n);

    const char *longest = "12345678901234567890123456789012";
    CHECK(data_kv_set(3, longest, longest, upload, 1024) == DATA_OK);
    CHECK(data_test_reboot() == DATA_OK);
    CHECK(data_kv_get(3, longest, longest, buf, 1023, &n) == DATA_LIMIT && !n);
    CHECK(data_kv_get(3, longest, longest, buf, 1024, &n) == DATA_OK &&
          n == 1024 && !memcmp(buf, upload, n));

    for (unsigned i = 0; i < 4; ++i) {
        char key[] = {(char)('a' + i), 0};
        host_advance(DS_RATE_MS * 1000);
        CHECK(data_kv_set(2, "full", key, upload + i, 1024) == DATA_OK);
    }
    CHECK(data_kv_set(2, "full", "e", "!", 1) == DATA_LIMIT);
    host_advance(DS_RATE_MS * 1000);
    CHECK(data_kv_set(2, "full", "b", "!", 1) == DATA_OK);
    host_advance(DS_RATE_MS * 1000);
    CHECK(data_kv_set(2, "full", "e", upload, 1023) == DATA_OK);
    CHECK(data_kv_set(2, "full", "b", "!!", 2) == DATA_LIMIT);
    CHECK(data_test_reboot() == DATA_OK);
    CHECK(data_kv_get(2, "full", "c", buf, 1024, &n) == DATA_OK &&
          n == 1024 && !memcmp(buf, upload + 2, n));
    CHECK(data_kv_get(2, "full", "e", buf, 1024, &n) == DATA_OK &&
          n == 1023 && !memcmp(buf, upload, n));
    for (unsigned i = 0; i < DATA_KV_KEYS; ++i) {
        char key[] = {(char)('A' + i), 0};
        host_advance(DS_RATE_MS * 1000);
        CHECK(data_kv_set(3, "sixteen", key, key, 1) == DATA_OK);
    }
    CHECK(data_kv_set(3, "sixteen", "Q", "x", 1) == DATA_LIMIT);
    host_advance(DS_RATE_MS * 1000);
    CHECK(data_kv_set(3, "sixteen", "A", "expanded", 8) == DATA_OK);
    CHECK(data_kv_get(3, "sixteen", "P", buf, 1, &n) == DATA_OK && n == 1 && *buf == 'P');
    // Both 0/S and 0/s keep independent files even on case-insensitive FAT.
    damage("kv/0_73.bin");
    CHECK(data_kv_get(0, "s", "k", buf, sizeof(buf), &n) == DATA_IO && !n);
    CHECK(data_kv_set(0, "s", "k", "v", 1) == DATA_IO);
    CHECK(data_kv_get(0, "S", "k", buf, sizeof(buf), &n) == DATA_OK && n == 1 && *buf == 'b');

    fresh();
    for (unsigned i = 0; i < 16; ++i) {
        char name[] = {(char)('A' + i), 0};
        CHECK(data_kv_set(0, name, "k", name, 1) == DATA_OK);
    }
    CHECK(data_kv_set(0, "Q", "k", "q", 1) == DATA_RATE);
    CHECK(data_kv_set(0, "A", "k", "new", 3) == DATA_RATE);
    host_advance(DS_RATE_MS * 1000);
    fail_once("after_backup", DATA_IO);
    CHECK(data_kv_set(0, "A", "k", "new", 3) == DATA_IO && !cut);
    CHECK(data_test_reboot() == DATA_OK);
    CHECK(data_kv_get(0, "A", "k", buf, sizeof(buf), &n) == DATA_OK &&
          n == 3 && !memcmp(buf, "new", 3));
}

// Stall the test callback, not the submitter. This makes the queue capacity,
// private snapshots and cancellation order deterministic on both host OSes.
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t change = PTHREAD_COND_INITIALIZER;
static bool reached, resume;
static unsigned completed;
static atomic_bool revoked;
static unsigned calls;
static bool results[10];
static char readback[16];

static bool current(uint64_t id)
{
    if (id == 3) return !revoked;
    if (id == 8) return ++calls < 3; // cancel between staging and PREPARE
    return true;
}

static void reply(uint64_t id, bool ok, const char *value, size_t n)
{
    bool flag;
    assert(data_marked(DATA_SEED_DONE, &flag) == DATA_BUSY); // no self-deadlock
    assert(id < COUNT(results));
    pthread_mutex_lock(&gate);
    assert(id == completed + 1);
    if (id == 1) {
        reached = true;
        pthread_cond_signal(&change);
        while (!resume) pthread_cond_wait(&change, &gate);
    }
    results[id] = ok;
    if (id == 4) {
        assert(ok && n < sizeof(readback));
        memcpy(readback, value, n);
    } else {
        assert(!n && !value);
    }
    ++completed;
    pthread_cond_signal(&change);
    pthread_mutex_unlock(&gate);
}

static void await_count(unsigned n)
{
    pthread_mutex_lock(&gate);
    while (completed < n) pthread_cond_wait(&change, &gate);
    pthread_mutex_unlock(&gate);
}

static void async_tests(void)
{
    fresh();
    data_kv_set_guard(current);
    CHECK(!data_kv_submit(1, 0, "a", "k", false, NULL, 0, NULL));
    CHECK(!data_kv_submit(1, 0, "a", "k", false, "x", 1, reply));
    CHECK(data_kv_submit(1, 0, "a", "k", false, NULL, 0, reply));
    pthread_mutex_lock(&gate);
    while (!reached) pthread_cond_wait(&change, &gate);
    pthread_mutex_unlock(&gate);
    char name[] = "source", key[] = "key", value[] = "snapshot";
    CHECK(data_kv_submit(2, 0, name, key, true, value, 8, reply));
    memset(name, 'a', 6);
    memset(key, 'b', 3);
    memset(value, 'c', 8);
    CHECK(data_kv_submit(3, 1, "killed", "k", true, "stale", 5, reply));
    CHECK(data_kv_submit(4, 0, "source", "key", false, NULL, 0, reply));
    for (int id = 5; id <= 7; ++id) {
        CHECK(data_kv_submit(id, 0, "missing", "key", false, NULL, 0, reply));
    }
    CHECK(!data_kv_submit(8, 0, "overflow", "k", true, "x", 1, reply));
    CHECK(data_write(script, "x", 1, 1, false) == DATA_BUSY);
    revoked = true;
    pthread_mutex_lock(&gate);
    resume = true;
    pthread_cond_signal(&change);
    pthread_mutex_unlock(&gate);
    await_count(7);
    CHECK(!results[1] && results[2] && !results[3] && results[4] && !strcmp(readback, "snapshot"));
    CHECK(!results[5] && !results[6] && !results[7]);
    unsigned before = prepares;
    CHECK(data_kv_submit(8, 0, "expired", "k", true, "stale", 5, reply));
    await_count(8);
    CHECK(calls == 3 && !results[8] && before == prepares);
    data_kv_set_guard(NULL);
    char buf[16];
    size_t n;
    CHECK(data_kv_get(1, "killed", "k", buf, sizeof(buf), &n) == DATA_NOT_FOUND);
    CHECK(data_kv_get(0, "expired", "k", buf, sizeof(buf), &n) == DATA_NOT_FOUND);
    CHECK(data_kv_get(0, "overflow", "k", buf, sizeof(buf), &n) == DATA_NOT_FOUND);
    CHECK(data_test_reboot() == DATA_OK);
    CHECK(data_kv_get(0, "source", "key", buf, sizeof(buf), &n) == DATA_OK &&
          n == 8 && !memcmp(buf, "snapshot", 8));
}

#include "catalog_tests.h"

int main(void)
{
    struct stat st;
    assert(!stat("isolated-store-test", &st));
    for (size_t i = 0; i < sizeof(upload); ++i) upload[i] = (char)(i * 17);
    CHECK(ds_crc32("123456789", 9) == UINT32_C(0xcbf43926));
    boot_tests();
    api_tests();
    cut_tests();
    corruption_tests();
    kv_tests();
    async_tests();
    catalog_tests();
    printf("store: %u/%u checks PASS\n", checks, checks);
    return 0;
}

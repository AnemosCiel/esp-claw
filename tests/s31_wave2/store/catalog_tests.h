// SPDX-License-Identifier: Apache-2.0
// Runs on the same real store + threaded RTOS shim as the Wave 2 cases.
static const char skill[] = "skills/demo.json";
static const char library[] = "scripts/lib/demo/init.lua";

static uint64_t expect_entry(const char *rel, const void *value, size_t size)
{
    data_catalog_entry_t entry;
    char bytes[DATA_FILE_MAX];
    data_status_t rc = data_catalog_read(rel, 0, bytes, sizeof(bytes), &entry);
    if (!value) {
        CHECK(rc == DATA_NOT_FOUND);
        return 0;
    }
    CHECK(rc == DATA_OK && !strcmp(entry.rel, rel) && entry.rev && entry.size == size &&
          entry.crc32 == ds_crc32(value, size) && !memcmp(bytes, value, size));
    return entry.rev;
}

static uint64_t create_pair(void)
{
    data_catalog_edit_t pair[] = {{script, "old", 3, 0, false}, {skill, "{}", 2, 0, false}};
    uint64_t revision;
    unsigned start = prepares;
    CHECK(data_catalog_seed(pair, 2, &revision) == DATA_OK && revision > 1);
    CHECK(prepares == start + 1 && data_catalog_seed(pair, 2, NULL) == DATA_EXISTS);
    return revision;
}

static bool cancel_second(void *ctx)
{
    unsigned *calls = ctx;
    return ++*calls == 1;
}

static void catalog_contract(void)
{
    fresh();
    data_catalog_entry_t files[4], info;
    size_t count;
    uint64_t revision, next;
    CHECK(data_store_volume_ready());
    CHECK(data_catalog_list(NULL, 0, &count, &revision) == DATA_OK && !count && revision == 1);
    CHECK(!strcmp(data_status_name(DATA_CONFLICT), "conflict"));
    CHECK(data_catalog_read(script, 0, NULL, 0, &info) == DATA_NOT_FOUND);
    CHECK(data_catalog_list(NULL, 1, &count, &revision) == DATA_INVALID);
    CHECK(data_catalog_apply(NULL, 1, NULL, NULL, NULL) == DATA_INVALID);
    CHECK(data_catalog_seed(NULL, 0, NULL) == DATA_INVALID);
    const char *bad[] = {NULL, "", "scripts/test.LUA", "scripts/../t.lua", "profile/people.json",
                         "scripts/demo.lua.del", "scripts/Demo.lua", "scripts/lib/X/init.lua",
                         "scripts/aux.lua", "skills/../../demo.json", "scripts/lib/x/../y/init.lua",
                         "scripts/a:b.lua", "scripts/123456789012345678901234567890123.lua"};
    for (size_t i = 0; i < COUNT(bad); ++i) {
        data_catalog_edit_t e = {bad[i], "x", 1, 0, false};
        CHECK(data_catalog_apply(&e, 1, NULL, NULL, NULL) == DATA_INVALID);
    }
    data_catalog_edit_t pair[] = {{script, "old", 3, 0, false}, {skill, "{}", 2, 0, false}};
    CHECK(data_catalog_apply(pair, 3, NULL, NULL, NULL) == DATA_INVALID);
    pair[1].rel = "skills/other.json";
    CHECK(data_catalog_apply(pair, 2, NULL, NULL, NULL) == DATA_INVALID);
    pair[1].rel = library;
    CHECK(data_catalog_apply(pair, 2, NULL, NULL, NULL) == DATA_INVALID);
    pair[1].rel = skill;
    pair[1].size = 1025;
    CHECK(data_catalog_apply(pair, 2, NULL, NULL, NULL) == DATA_LIMIT);
    pair[1].size = 2;
    data_catalog_edit_t lib = {library, upload, 12289, 0, false};
    CHECK(data_catalog_apply(&lib, 1, NULL, NULL, NULL) == DATA_LIMIT);
    lib.size = 12288;
    CHECK(data_catalog_apply(&lib, 1, NULL, NULL, &next) == DATA_OK && next > revision);
    CHECK(expect_entry(library, upload, lib.size) == next);
    revision = create_pair();
    CHECK(revision > next);
    CHECK(data_catalog_list(files, 2, &count, &next) == DATA_LIMIT && !count);
    CHECK(data_catalog_list(files, COUNT(files), &count, &next) == DATA_OK &&
          count == 3 && next == revision && !strcmp(files[0].rel, script) &&
          !strcmp(files[1].rel, library) && !strcmp(files[2].rel, skill));
    CHECK(data_catalog_read(script, revision, NULL, 0, &info) == DATA_OK && info.size == 3);
    char tiny[2] = "!";
    CHECK(data_catalog_read(script, revision, tiny, sizeof(tiny), &info) == DATA_LIMIT && *tiny == '!');
    CHECK(data_catalog_read(script, revision - 1, NULL, 0, &info) == DATA_CONFLICT);
    CHECK(data_catalog_apply(pair, 2, NULL, NULL, NULL) == DATA_CONFLICT);
    CHECK(data_catalog_apply(pair, 1, NULL, NULL, NULL) == DATA_CONFLICT);
    pair[0].expected_rev = revision;
    pair[1].expected_rev = revision - 1;
    unsigned start = prepares;
    CHECK(data_catalog_apply(pair, 2, NULL, NULL, NULL) == DATA_CONFLICT && prepares == start);
    pair[1].expected_rev = revision;
    unsigned calls = 0;
    CHECK(data_catalog_apply(pair, 2, cancel_second, &calls, NULL) == DATA_CANCELLED &&
          calls == 2 && prepares == start && file_size("scripts/demo.lua.new") < 0 &&
          file_size("skills/demo.json.new") < 0);
    CHECK(data_catalog_seed(pair, 2, NULL) == DATA_INVALID);
    CHECK(data_kv_set(0, "demo", "counter", "42", 2) == DATA_OK);
    CHECK(data_write(profile, "P", 1, 1, true) == DATA_OK && data_test_reboot() == DATA_OK);
    CHECK(data_catalog_list(files, COUNT(files), &count, &next) == DATA_OK && next == revision);
    CHECK(expect_entry(script, "old", 3) == revision && expect_entry(skill, "{}", 2) == revision);
    CHECK(data_catalog_apply(pair, 2, NULL, NULL, &next) == DATA_OK && next > revision);
    CHECK(data_catalog_apply(pair, 2, NULL, NULL, NULL) == DATA_CONFLICT);
    data_catalog_edit_t remove[] = {{skill, NULL, 0, next, true}, {script, NULL, 0, next, true}};
    CHECK(data_catalog_apply(remove, 2, NULL, NULL, &revision) == DATA_OK && revision > next);
    CHECK(data_test_reboot() == DATA_OK);
    CHECK(data_catalog_apply(remove, 2, NULL, NULL, NULL) == DATA_NOT_FOUND);
    pair[0].expected_rev = pair[1].expected_rev = 0;
    CHECK(data_catalog_seed(pair, 2, NULL) == DATA_EXISTS);
    CHECK(data_catalog_apply(pair, 2, NULL, NULL, &next) == DATA_OK && next > revision);
    CHECK(data_catalog_apply(remove, 2, NULL, NULL, NULL) == DATA_CONFLICT);
    CHECK(data_test_reboot() == DATA_OK && expect_entry(skill, "{}", 2) == next);
    CHECK(file_size("scripts/demo.lua.del") < 0 && file_size("skills/demo.json.del") < 0);
    CHECK(data_write(script, "raw", 3, 1, false) == DATA_OK);
    CHECK(expect_entry(script, "raw", 3) > next && expect_entry(skill, "{}", 2) == next);
    damage(skill);
    CHECK(data_catalog_read(skill, 0, NULL, 0, &info) == DATA_IO && data_store_ready());
    CHECK(data_catalog_list(files, COUNT(files), &count, &next) == DATA_OK && count == 2);
    CHECK(data_catalog_seed(pair + 1, 1, NULL) == DATA_EXISTS);
    host_mount_fault(true);
    CHECK(data_store_volume_ready() && !data_store_ready());
    CHECK(data_test_reboot() == DATA_READ_ONLY && !data_store_volume_ready());
    host_mount_fault(false);
}

static void catalog_legacy(void)
{
    empty_volume();
    assert(make_dir(raw("scripts")) == 0);
    put("scripts/Demo.lua", "before", 6);
    put("scripts/tiny.lua", "x", 1);
    put("scripts/invalid-name.lua", "x", 1);
    assert(make_dir(raw("scripts/bad.lua")) == 0);
    assert(make_dir(raw("scripts/lib")) == 0);
    assert(make_dir(raw("scripts/lib/Old")) == 0);
    put("scripts/lib/Old/init.lua", "L", 1);
    CHECK(data_test_reboot() == DATA_OK);
    data_catalog_entry_t entries[4], info;
    size_t count;
    uint64_t rev;
    CHECK(data_catalog_list(entries, 4, &count, &rev) == DATA_OK && count == 3 && rev == 1);
    CHECK(expect_entry("scripts/Demo.lua", "before", 6) == 1);
    CHECK(expect_entry("scripts/lib/Old/init.lua", "L", 1) == 1);
    CHECK(data_catalog_read(script, 0, NULL, 0, &info) == DATA_CONFLICT);
    CHECK(data_catalog_read("scripts/lib/old/init.lua", 0, NULL, 0, &info) == DATA_CONFLICT);
    data_catalog_edit_t pair[] = {{skill, "{}", 2, 0, false}, {script, "X", 1, 0, false}};
    CHECK(data_catalog_seed(pair, 2, NULL) == DATA_EXISTS && file_size(skill) < 0);
    CHECK(data_catalog_apply(pair, 2, NULL, NULL, NULL) == DATA_CONFLICT && file_size(skill) < 0);
    CHECK(data_delete(script, 1) == DATA_CONFLICT && data_write(script, "x", 1, 1, false) == DATA_CONFLICT);
    CHECK(data_write("scripts/OldAPI.lua", "y", 1, 9, true) == DATA_OK);
    pair[1] = (data_catalog_edit_t){script, NULL, 0, 1, true};
    CHECK(data_catalog_apply(pair + 1, 1, NULL, NULL, NULL) == DATA_CONFLICT);
    pair[1].rel = "scripts/tiny.lua";
    CHECK(data_catalog_apply(pair + 1, 1, NULL, NULL, &rev) == DATA_OK && rev > 1);
    pair[0].rel = "skills/tiny.json";
    pair[1] = (data_catalog_edit_t){"scripts/tiny.lua", "Y", 1, 0, false};
    CHECK(data_catalog_seed(pair, 2, NULL) == DATA_EXISTS && file_size(pair[0].rel) < 0);
    CHECK(data_catalog_apply(pair, 2, NULL, NULL, NULL) == DATA_OK);
    CHECK(data_test_reboot() == DATA_OK && expect_entry("scripts/Demo.lua", "before", 6) == 1);
}

static void catalog_cuts(void)
{
    const char *steps[] = {
        "before_data", "data_chunk", "after_data", "pair_before_data", "pair_after_data",
        "prepare_torn", "prepare_sync", "after_prepare", "after_backup", "after_publish",
        "after_verify", "pair_after_backup", "pair_after_publish", "pair_after_verify",
        "commit_torn", "commit_sync", "after_commit", "after_cleanup", "pair_after_cleanup"
    };
    for (size_t i = 0; i < COUNT(steps); ++i) {
        for (int deleting = 0; deleting <= 1; ++deleting) {
            if (deleting && !strcmp(steps[i], "data_chunk")) continue;
            fresh();
            uint64_t rev = create_pair();
            data_catalog_edit_t edits[] = {
                {script, deleting ? NULL : upload, deleting ? 0 : 12288, rev, deleting},
                {skill, deleting ? NULL : upload, deleting ? 0 : 1024, rev, deleting}
            };
            fail_once(steps[i], DATA_IO);
            CHECK(data_catalog_apply(edits, 2, NULL, NULL, NULL) == DATA_IO && !cut);
            for (int reboot = 0; reboot < 2; ++reboot) {
                CHECK(data_test_reboot() == DATA_OK && data_store_ready());
                if (i < 6) {
                    CHECK(expect_entry(script, "old", 3) == rev && expect_entry(skill, "{}", 2) == rev);
                } else if (deleting) {
                    expect_entry(script, NULL, 0);
                    expect_entry(skill, NULL, 0);
                    CHECK(file_size("scripts/demo.lua.del") == 9 && file_size("skills/demo.json.del") == 9);
                } else {
                    CHECK(expect_entry(script, upload, 12288) == rev + 1 &&
                          expect_entry(skill, upload, 1024) == rev + 1);
                }
                CHECK(file_size("scripts/demo.lua.bak") < 0 && file_size("skills/demo.json.bak") < 0);
            }
        }
    }
    // Interrupt a recovery itself, including the second rename and cleanup.
    for (size_t i = 8; i < COUNT(steps); ++i) {
        fresh();
        uint64_t rev = create_pair();
        data_catalog_edit_t edits[] = {{script, "new", 3, rev, false}, {skill, "[]", 2, rev, false}};
        fail_once("after_prepare", DATA_IO);
        CHECK(data_catalog_apply(edits, 2, NULL, NULL, NULL) == DATA_IO && !cut);
        fail_once(steps[i], DATA_IO);
        CHECK(data_test_reboot() == DATA_IO && !cut && !data_store_ready() && data_store_volume_ready());
        CHECK(data_test_reboot() == DATA_OK && expect_entry(script, "new", 3) == rev + 1 &&
              expect_entry(skill, "[]", 2) == rev + 1);
        CHECK(file_size("scripts/demo.lua.bak") < 0 && file_size("skills/demo.json.bak") < 0);
    }

    fresh();
    uint64_t rev = create_pair();
    data_catalog_edit_t edits[] = {{script, "new", 3, rev, false}, {skill, "[]", 2, rev, false}};
    fail_once("pair_after_data", DATA_FULL);
    CHECK(data_catalog_apply(edits, 2, NULL, NULL, NULL) == DATA_FULL && !cut && data_store_ready());
    CHECK(file_size("scripts/demo.lua.new") < 0 && file_size("skills/demo.json.new") < 0);
    CHECK(expect_entry(script, "old", 3) == rev && expect_entry(skill, "{}", 2) == rev);
    fail_once("after_prepare", DATA_IO);
    CHECK(data_catalog_apply(edits, 2, NULL, NULL, NULL) == DATA_IO && !cut);
    damage("skills/demo.json.new");
    expect_fault("stage_conflict");
    CHECK(data_store_volume_ready() && file_size("scripts/demo.lua.bak") < 0 &&
          file_size("scripts/demo.lua.new") == 3);

    fresh();
    rev = create_pair();
    edits[0].expected_rev = edits[1].expected_rev = rev;
    fail_once("pair_after_backup", DATA_IO);
    CHECK(data_catalog_apply(edits, 2, NULL, NULL, NULL) == DATA_IO && !cut);
    damage("skills/demo.json.bak");
    expect_fault("backup_conflict");
    CHECK(file_size("skills/demo.json.new") == 2 && file_size("scripts/demo.lua.bak") == 3);
}

static void catalog_first_write(void)
{
    data_catalog_edit_t pair[] = {{script, "new", 3, 0, false}, {skill, "{}", 2, 0, false}};
    const char *steps[] = {"baseline_torn", "baseline_sync", "prepare_torn", "prepare_sync",
                           "after_publish", "commit_torn"};
    for (size_t i = 0; i < COUNT(steps); ++i) {
        fresh();
        if (i % 2) {
            put("state/seed.ok", "SEED1\n", 6);
            CHECK(data_test_reboot() == DATA_OK);
        }
        fail_once(steps[i], DATA_IO);
        CHECK(data_catalog_apply(pair, 2, NULL, NULL, NULL) == DATA_IO && !cut && !data_store_ready());
        if (!i) {
            expect_fault("journal_corrupt");
            expect_fault("journal_corrupt");
            CHECK(file_size(script) < 0 && file_size(skill) < 0);
            continue;
        }
        CHECK(data_test_reboot() == DATA_OK);
        expect_flags(i % 2, false);
        if (i < 3) {
            expect_entry(script, NULL, 0);
            expect_entry(skill, NULL, 0);
            CHECK(data_test_reboot() == DATA_OK);
            CHECK(data_catalog_seed(pair, 2, NULL) == DATA_OK);
        }
        CHECK(expect_entry(script, "new", 3) == 2 && expect_entry(skill, "{}", 2) == 2);
        CHECK(data_test_reboot() == DATA_OK && data_catalog_seed(pair, 2, NULL) == DATA_EXISTS);
    }
    fresh();
    damage("state/j0.bin");
    expect_fault("journal_corrupt");  // A zero J1 is not a verified baseline.

    // Model a genuine Wave 2 page: the entire tail following its 144-byte
    // primary edit is reserved zero padding, covered by the original CRC.
    fresh();
    CHECK(data_write(script, "old", 3, 999, true) == DATA_OK);
    for (size_t i = 0; i < 2; ++i) {
        const char *slot = i ? "state/j1.bin" : "state/j0.bin";
        unsigned char page[DS_JOURNAL_SIZE];
        FILE *fp = fopen(raw(slot), "rb");
        assert(fp && fread(page, 1, sizeof(page), fp) == sizeof(page) && !fclose(fp));
        CHECK(!memcmp(page, "DSJ1", 4));
        memset(page + 152, 0, sizeof(page) - 152);
        uint32_t crc = ds_crc32(page, sizeof(page) - 4);
        memcpy(page + sizeof(page) - 4, &crc, 4);
        put(slot, page, sizeof(page));
    }
    CHECK(data_test_reboot() == DATA_OK && expect_entry(script, "old", 3) == 1);
    pair[0].expected_rev = 1;
    CHECK(data_catalog_apply(pair, 2, NULL, NULL, NULL) == DATA_OK);
    CHECK(data_test_reboot() == DATA_OK && expect_entry(script, "new", 3) == 2 &&
          expect_entry(skill, "{}", 2) == 2);
}

static void catalog_limits(void)
{
    fresh();
    assert(!make_dir(raw("scripts")));
    put("scripts/lib", "preserve", 8);
    put("scripts/broken.lua.del", "bad", 3);
    put("scripts/other.lua.bak", "old", 3);
    data_catalog_entry_t entries[DATA_CATALOG_MAX], info;
    size_t n;
    uint64_t rev;
    CHECK(data_catalog_read("scripts/broken.lua", 0, NULL, 0, &info) == DATA_IO);
    CHECK(data_catalog_read("scripts/other.lua", 0, NULL, 0, &info) == DATA_IO);
    CHECK(data_catalog_list(entries, COUNT(entries), &n, &rev) == DATA_OK && !n);
    CHECK(data_store_ready() && file_size("scripts/lib") == 8);
    char rel[DATA_CATALOG_PATH];
    for (size_t i = 0; i < COUNT(entries); ++i) {
        snprintf(rel, sizeof(rel), "scripts/item%u.lua", (unsigned)i);
        CHECK(data_write(rel, "x", 1, 0, true) == DATA_OK);
    }
    CHECK(data_test_reboot() == DATA_OK &&
          data_catalog_list(entries, COUNT(entries), &n, &rev) == DATA_OK && n == COUNT(entries));
    data_catalog_edit_t e = {script, "new", 3, 0, false};
    CHECK(data_catalog_apply(&e, 1, NULL, NULL, NULL) == DATA_LIMIT && file_size(script) < 0);
    data_catalog_edit_t drop = {entries[0].rel, NULL, 0, entries[0].rev, true};
    CHECK(data_catalog_apply(&drop, 1, NULL, NULL, NULL) == DATA_OK);
    CHECK(data_catalog_apply(&e, 1, NULL, NULL, NULL) == DATA_OK);
    CHECK(data_test_reboot() == DATA_OK && expect_entry(script, "new", 3) > rev);
}

static void catalog_tests(void)
{
    catalog_contract();
    catalog_legacy();
    catalog_cuts();
    catalog_first_write();
    catalog_limits();
}

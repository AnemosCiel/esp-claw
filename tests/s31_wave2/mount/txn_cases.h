// SPDX-License-Identifier: Apache-2.0
// Included by the NOR fixture. Only inspect FatFs after a synchronous store
// reply, with no queued requests. run.py starts a fresh process for each step.
#pragma once

unsigned txn_syncs(void);
void txn_profile_migrate(void);
void txn_profile_verify(void);
void txn_profile_recreate(void);
unsigned txn_profile_check(bool deleted);
unsigned txn_profile_nvs_reads(void);

#define SCRIPT "scripts/duration.lua"
static uint8_t script[SECTOR + 37];

static void check_script(void)
{
    uint8_t value[sizeof(script)];
    size_t len;
    CHECK(data_read(SCRIPT, value, sizeof(value), &len) == DATA_OK);
    CHECK(len == sizeof(script) && !memcmp(value, script, len));
}

static unsigned check_markers(bool migrated)
{
    unsigned w = writes, e = erases;
    bool seed, qrp1;
    CHECK(data_marked(DATA_SEED_DONE, &seed) == DATA_OK && seed);
    CHECK(data_marked(DATA_QRP1_DONE, &qrp1) == DATA_OK && qrp1 == migrated);
    CHECK(data_mark(DATA_SEED_DONE) == DATA_OK);
    if (migrated) {
        txn_profile_verify();
        CHECK(data_mark(DATA_QRP1_DONE) == DATA_OK);
    }
    CHECK(w == writes && e == erases);
    return (unsigned)seed | ((unsigned)qrp1 << 1);
}

static void check_journals(unsigned prepare, unsigned commit)
{
    uint8_t pages[2][SECTOR];
    unsigned clusters[2];
    CHECK(fs.csize == 1);
    for (unsigned i = 0; i < 2; ++i) {
        FIL f = {0};
        UINT n;
        CHECK(f_open(&f, i ? "0:/state/j1.bin" : "0:/state/j0.bin", FA_READ) == FR_OK);
        CHECK(f_size(&f) == SECTOR && f.obj.sclust >= 2 && f.obj.sclust < fs.n_fatent);
        clusters[i] = f.obj.sclust;
        CHECK(f_read(&f, pages[i], SECTOR, &n) == FR_OK && n == SECTOR);
        CHECK(f_close(&f) == FR_OK);
        unsigned expected = i ? commit : prepare;
        uint64_t seq;
        memcpy(&seq, pages[i] + 8, sizeof(seq));
        CHECK(seq == expected);
        if (!expected) {
            for (unsigned j = 0; j < SECTOR; ++j) CHECK(!pages[i][j]);
        } else {
            uint32_t phase, crc;
            memcpy(&phase, pages[i] + 4, sizeof(phase));
            memcpy(&crc, pages[i] + SECTOR - 4, sizeof(crc));
            CHECK(!memcmp(pages[i], "DSJ1", 4) && phase == i);
            CHECK(crc == esp_rom_crc32_le(0, pages[i], SECTOR - 4));
        }
        printf(" j%u_cluster=%u j%u_seq=%u", i, clusters[i], i, (unsigned)seq);
    }
    CHECK(clusters[0] != clusters[1]);
    if (prepare == commit) CHECK(!memcmp(pages[0] + 8, pages[1] + 8, SECTOR - 12));
}

static void check_profile_files(bool deleted)
{
    CHECK(f_stat("0:/profile/people.json", NULL) == (deleted ? FR_NO_FILE : FR_OK));
    CHECK(f_stat("0:/profile/people.json.del", NULL) == (deleted ? FR_OK : FR_NO_FILE));
    CHECK(f_stat("0:/profile/people.json.new", NULL) == FR_NO_FILE);
    CHECK(f_stat("0:/profile/people.json.bak", NULL) == FR_NO_FILE);
}

static unsigned profile_lifecycle(void)
{
    bool deleting = CASE("profile_delete");
    if (deleting) {
        txn_profile_verify();
        CHECK(!writes && !erases);
        CHECK(data_delete("profile/people.json", UINT64_C(4294967296)) == DATA_OK);
    } else if (CASE("profile_recreate")) {
        // Re-running boot migration must neither restore the old record nor
        // remove the tombstone. Only the explicit edit may write again.
        CHECK(txn_profile_check(true) == 0);
        check_profile_files(true);
        CHECK(!writes && !erases && !txn_syncs());
        txn_profile_recreate();
    } else {
        CHECK(CASE("profile_final"));
    }
    unsigned w = writes, e = erases;
    unsigned revision = txn_profile_check(deleting);
    check_profile_files(deleting);
    CHECK(w == writes && e == erases);
    CHECK(f_stat("0:/" SCRIPT ".del", NULL) == FR_OK);
    CHECK(f_stat("0:/" SCRIPT, NULL) == FR_NO_FILE);
    check_journals(deleting ? 6 : 7, deleting ? 6 : 7);
    printf(" profile_tombstone=%u revision=%u nvs_reads=%u",
           (unsigned)deleting, revision, txn_profile_nvs_reads());
    if (CASE("profile_final")) CHECK(!writes && !erases);
    return CASE("profile_final") ? 0 : 3;
}

static void transaction(void)
{
    CHECK(data_store_start() == DATA_OK && data_store_ready() && published == 1);
    if (!CASE("txn_recover")) CHECK(!writes && !erases);
    bool fresh = CASE("txn_factory") || CASE("txn_edit");
    bool lifecycle = !strncmp(scenario, "profile_", 8);
    unsigned markers = 0;
    if (!lifecycle) markers = check_markers(!fresh);
    memset(script, 'A', sizeof(script));
    unsigned syncs = 0;
    if (lifecycle) {
        syncs = profile_lifecycle();
        bool seed, qrp1;
        CHECK(data_marked(DATA_SEED_DONE, &seed) == DATA_OK && seed);
        CHECK(data_marked(DATA_QRP1_DONE, &qrp1) == DATA_OK && qrp1);
        markers = (unsigned)seed | ((unsigned)qrp1 << 1);
    } else if (CASE("txn_factory")) {
        verify_image();
        check_journals(0, 0);
    } else if (CASE("txn_edit")) {
        txn_profile_migrate();
        CHECK(txn_syncs() == 6);
        markers = check_markers(true);
        CHECK(data_write(SCRIPT, script, sizeof(script), 2, true) == DATA_EXISTS);
        CHECK(data_write(SCRIPT, script, sizeof(script), 2, false) == DATA_OK);
        check_script();
        check_journals(3, 3);
        syncs = 9;
    } else if (CASE("txn_cut")) {
        check_script();
        memset(script, 'B', sizeof(script));
        CHECK(data_write(SCRIPT, script, sizeof(script), 3, false) == DATA_IO);
        CHECK(injected == 1 && !data_store_ready() && !strcmp(data_store_reason(), "transaction_pending"));
        unsigned w = writes, e = erases;
        CHECK(data_delete(SCRIPT, 4) == DATA_READ_ONLY && w == writes && e == erases);
        CHECK(f_stat("0:/" SCRIPT, NULL) == FR_NO_FILE);
        CHECK(f_stat("0:/" SCRIPT ".bak", NULL) == FR_OK);
        CHECK(f_stat("0:/" SCRIPT ".new", NULL) == FR_OK);
        check_journals(4, 3);
        syncs = 2;
    } else {
        memset(script, 'B', sizeof(script));
        if (CASE("txn_recover")) {
            check_script();
            check_journals(4, 4);
            syncs = 1;
        } else {
            if (CASE("txn_delete")) {
                check_script();
                CHECK(data_delete(SCRIPT, 4) == DATA_OK);
                syncs = 3;
            } else {
                CHECK(CASE("txn_final"));
            }
            size_t len;
            CHECK(data_read(SCRIPT, script, sizeof(script), &len) == DATA_NOT_FOUND);
            CHECK(data_write(SCRIPT, script, sizeof(script), 5, true) == DATA_EXISTS);
            CHECK(f_stat("0:/" SCRIPT, NULL) == FR_NO_FILE);
            CHECK(f_stat("0:/" SCRIPT ".del", NULL) == FR_OK);
            CHECK(f_stat("0:/skills/duration.json", NULL) == FR_OK);
            check_journals(5, 5);
        }
    }
    if (!CASE("txn_cut")) {
        CHECK(f_stat("0:/" SCRIPT ".bak", NULL) == FR_NO_FILE);
        CHECK(f_stat("0:/" SCRIPT ".new", NULL) == FR_NO_FILE);
        CHECK(data_store_ready());
    }
    CHECK(txn_syncs() == syncs);
    printf(" seed=%u qrp1=%u tombstone=%u", markers & 1, markers >> 1,
           (unsigned)(f_stat("0:/" SCRIPT ".del", NULL) == FR_OK));
    printf(" fsyncs=%u programmed=%u store_reason=%s", txn_syncs(), programmed, data_store_reason());
    unsigned w = writes, e = erases;
    CHECK(data_mount_close() == ESP_OK && !data_mount_ready());
    CHECK(w == writes && e == erases);
}

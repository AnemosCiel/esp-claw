// SPDX-License-Identifier: Apache-2.0
// Reuse the original NOR, WL, diskio, FatFs and restart harness. The
// original txn_cut callback interrupts the first member after backup.
#define main wave2_mount_main
#include "test_mount.c"
#undef main
#include "data_catalog.h"

static unsigned checks;
#define VERIFY(expr) do { CHECK(expr); ++checks; } while (0)
static const char source_path[] = "scripts/abc.lua";
static const char manifest_path[] = "skills/abc.json";

static void check_factory(size_t extra, uint64_t rev)
{
    data_catalog_entry_t entries[DATA_CATALOG_MAX], info;
    size_t n;
    uint64_t snapshot;
    VERIFY(data_catalog_list(entries, DATA_CATALOG_MAX, &n, &snapshot) == DATA_OK);
    VERIFY(snapshot == rev && n == 18 + extra);
    for (size_t i = 0; i < n; ++i) {
        VERIFY(!i || strcmp(entries[i - 1].rel, entries[i].rel) < 0);
        VERIFY(data_catalog_read(entries[i].rel, entries[i].rev, NULL, 0, &info) == DATA_OK &&
               info.crc32 == entries[i].crc32 && info.size == entries[i].size);
    }
    FILE *reference = fopen("factory.bin", "rb");
    VERIFY(reference);
    char path[DATA_CATALOG_PATH];
    unsigned found = 0;
    while (fgets(path, sizeof(path), reference)) {
        path[strcspn(path, "\n")] = 0;
        uint32_t len;
        uint8_t expected[DATA_CATALOG_SOURCE_MAX], actual[DATA_CATALOG_SOURCE_MAX];
        VERIFY(fread(&len, sizeof(len), 1, reference) == 1 && len <= sizeof(expected));
        VERIFY(fread(expected, 1, len, reference) == len);
        VERIFY(data_catalog_read(path, 1, actual, sizeof(actual), &info) == DATA_OK);
        VERIFY(!strcmp(info.rel, path) && info.size == len && !memcmp(actual, expected, len) &&
               info.crc32 == esp_rom_crc32_le(0, expected, len));
        ++found;
    }
    VERIFY(feof(reference) && found == 18 && fclose(reference) == 0);
}

static void verify_journal(unsigned prepare, unsigned commit)
{
    unsigned clusters[2];
    for (unsigned i = 0; i < 2; ++i) {
        FIL f = {0};
        uint8_t page[SECTOR];
        UINT bytes;
        VERIFY(f_open(&f, i ? "0:/state/j1.bin" : "0:/state/j0.bin", FA_READ) == FR_OK);
        clusters[i] = f.obj.sclust;
        VERIFY(f_size(&f) == SECTOR && clusters[i] >= 2 && clusters[i] < fs.n_fatent);
        VERIFY(f_read(&f, page, SECTOR, &bytes) == FR_OK && bytes == SECTOR);
        VERIFY(f_close(&f) == FR_OK);
        uint32_t phase, crc;
        uint64_t seq;
        memcpy(&phase, page + 4, sizeof(phase));
        memcpy(&seq, page + 8, sizeof(seq));
        memcpy(&crc, page + SECTOR - 4, sizeof(crc));
        VERIFY(!memcmp(page, "DSJ2", 4) && phase == i && seq == (i ? commit : prepare));
        VERIFY(crc == esp_rom_crc32_le(0, page, SECTOR - 4));
    }
    VERIFY(clusters[0] != clusters[1]);
    printf("clusters=%u,%u ", clusters[0], clusters[1]);
}

static void verify_pair(uint64_t rev, char first, const char *manifest)
{
    data_catalog_entry_t info;
    char buf[4];
    VERIFY(data_catalog_read(source_path, rev, buf, sizeof(buf), &info) == DATA_OK &&
           info.size == 1 && buf[0] == first);
    VERIFY(data_catalog_read(manifest_path, rev, buf, sizeof(buf), &info) == DATA_OK &&
           info.size == 2 && !memcmp(buf, manifest, 2));
}

static void catalog_boot(void)
{
    VERIFY(data_store_start() == DATA_OK && data_store_volume_ready() && data_store_ready());
    data_catalog_entry_t info;
    data_catalog_edit_t pair[] = {
        {source_path, "A", 1, 0, false}, {manifest_path, "{}", 2, 0, false}
    };
    uint64_t rev;
    if (CASE("create")) {
        check_factory(0, 1);
        VERIFY(!writes && !erases);
        VERIFY(data_catalog_seed(pair, 2, &rev) == DATA_OK && rev == 2);
        VERIFY(data_write("scripts/LateCase.lua", "xx", 2, 10, true) == DATA_OK);
        VERIFY(data_catalog_read("scripts/latecase.lua", 0, NULL, 0, &info) == DATA_CONFLICT);
        VERIFY(data_catalog_read("scripts/LateCase.lua", 0, NULL, 0, &info) == DATA_OK);
        VERIFY(data_catalog_seed(pair, 2, NULL) == DATA_EXISTS);
        VERIFY(txn_syncs() == 8 && !injected); // First baseline + two stages + J0/J1 + legacy write.
        verify_journal(2, 2);
    } else if (CASE("txn_cut")) {
        check_factory(3, 3);
        verify_pair(2, 'A', "{}");
        pair[0].expected_rev = pair[1].expected_rev = 2;
        pair[0].data = "B";
        pair[1].data = "[]";
        VERIFY(data_catalog_apply(pair, 2, NULL, NULL, NULL) == DATA_IO && injected == 1);
        VERIFY(!data_store_ready() && data_store_volume_ready() && txn_syncs() == 3);
        VERIFY(f_stat("0:/scripts/abc.lua.bak", NULL) == FR_OK);
        VERIFY(f_stat("0:/scripts/abc.lua", NULL) == FR_NO_FILE);
        VERIFY(f_stat("0:/skills/abc.json", NULL) == FR_OK);
        VERIFY(f_stat("0:/skills/abc.json.new", NULL) == FR_OK);
        verify_journal(3, 2);
    } else if (CASE("recover")) {
        check_factory(3, 4);
        verify_pair(4, 'B', "[]");
        VERIFY(txn_syncs() == 1 && !injected);
        VERIFY(f_stat("0:/scripts/abc.lua.bak", NULL) == FR_NO_FILE);
        VERIFY(f_stat("0:/skills/abc.json.bak", NULL) == FR_NO_FILE);
        pair[0] = (data_catalog_edit_t){source_path, NULL, 0, 4, true};
        pair[1] = (data_catalog_edit_t){manifest_path, NULL, 0, 4, true};
        VERIFY(data_catalog_apply(pair, 2, NULL, NULL, &rev) == DATA_OK && rev == 5);
        VERIFY(txn_syncs() == 5);
        verify_journal(4, 4);
    } else {
        VERIFY(CASE("deleted"));
        check_factory(1, 5);
        VERIFY(data_catalog_seed(pair, 2, NULL) == DATA_EXISTS);
        VERIFY(data_catalog_read(source_path, 0, NULL, 0, &info) == DATA_NOT_FOUND);
        VERIFY(data_catalog_read(manifest_path, 0, NULL, 0, &info) == DATA_NOT_FOUND);
        VERIFY(f_stat("0:/scripts/abc.lua.del", NULL) == FR_OK);
        VERIFY(f_stat("0:/skills/abc.json.del", NULL) == FR_OK);
        VERIFY(!writes && !erases && !txn_syncs() && !injected);
        verify_journal(4, 4);
    }
    VERIFY(data_mount_close() == ESP_OK);
    VERIFY(!registered && !raw && !wl && !mounted && releases);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    scenario = argv[1];
    FILE *fp = fopen("case.bin", "rb");
    VERIFY(fp && fread(flash, 1, SIZE, fp) == SIZE && fgetc(fp) == EOF && !fclose(fp));
    catalog_boot();
    fp = fopen("after.bin", "wb");
    VERIFY(fp && fwrite(flash, 1, SIZE, fp) == SIZE && !fclose(fp));
    printf("checks=%u\n", checks);
    return 0;
}

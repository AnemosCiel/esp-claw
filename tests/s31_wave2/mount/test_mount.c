// SPDX-License-Identifier: Apache-2.0
// White-box access only for fault injection. No test hooks in product code.
#include "wear_levelling.h"
static esp_err_t test_wl_get_blockdev(esp_blockdev_handle_t bottom, esp_blockdev_handle_t *out);
#define wl_get_blockdev test_wl_get_blockdev
#include "data_mount.c"
#undef wl_get_blockdev
#include <stdio.h>
#include "diskio_impl.h"
#include "diskio_wl.h"
#include "store_priv.h"

static const char *scenario;
#define CASE(s) (strcmp(scenario, s) == 0)
#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d: %s (reason=%s)\n", scenario, __LINE__, #c, data_mount_reason()); \
    exit(1); \
} } while (0)

static uint8_t flash[SIZE];
void *esp_flash_default_chip = flash;
static esp_partition_t partition = {flash, 0xcaa000, sizeof(flash), 4096, false, false};
static unsigned erases, writes, programmed, read_a, releases, published, injected, fat_reads;
static FATFS fs;
static bool registered;

// Fail the logical read before it reaches guarded_read. The lower proxy
// cannot set MOUNT_IO on behalf of the logical layer in this case.
static esp_err_t fail_bpb(esp_blockdev_handle_t dev, uint8_t *dst, size_t cap,
                          uint64_t off, size_t len)
{
    CHECK(dev == wl && dst && cap >= len && !off && len == 36);
    CHECK(status == MOUNT_INVALID_FAT && !registered && !injected);
    ++injected;
    return ESP_FAIL;
}

static esp_err_t test_wl_get_blockdev(esp_blockdev_handle_t bottom, esp_blockdev_handle_t *out)
{
    esp_err_t rc = wl_get_blockdev(bottom, out);
    if (rc == ESP_OK && CASE("logical_read")) {
        static esp_blockdev_ops_t fault_ops;
        fault_ops = *(*out)->ops;
        fault_ops.read = fail_bpb;
        (*out)->ops = &fault_ops;
    }
    return rc;
}

uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len)
{
    crc = ~crc;
    while (len--) {
        crc ^= *buf++;
        for (unsigned i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return ~crc;
}

const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label)
{
    CHECK(type == ESP_PARTITION_TYPE_DATA && subtype == ESP_PARTITION_SUBTYPE_DATA_FAT);
    CHECK(strcmp(label, "storage") == 0);
    return &partition;
}

esp_err_t esp_partition_read(const esp_partition_t *p, size_t off, void *dst, size_t len)
{
    CHECK(p == &partition && off <= SIZE && len <= SIZE - off);
    if (off == STATE_A) ++read_a;
    if (registered) ++fat_reads;
    if (!injected && ((CASE("first_read") && off == STATE_A && read_a == 2) ||
                      (CASE("fat_read") && registered) || (CASE("runtime_read") && data_mount_ready()))) {
        ++injected;
        return ESP_FAIL;
    }
    memcpy(dst, flash + off, len);
    return ESP_OK;
}

esp_err_t esp_partition_write(const esp_partition_t *p, size_t off, const void *src, size_t len)
{
    CHECK(p == &partition && off <= SIZE && len <= SIZE - off);
    ++writes;
    programmed += len;
    for (size_t i = 0; i < len; ++i) flash[off + i] &= ((const uint8_t *)src)[i];
    return ESP_OK;
}

esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t len)
{
    CHECK(p == &partition && off <= SIZE && len <= SIZE - off && !(off % SECTOR) && !(len % SECTOR));
    erases += len / SECTOR;
    memset(flash + off, 0xff, len);
    return ESP_OK;
}

static esp_err_t read_raw(esp_blockdev_handle_t d, uint8_t *dst, size_t cap, uint64_t off, size_t len)
{
    CHECK(cap >= len);
    return esp_partition_read(d->ctx, off, dst, len);
}

static esp_err_t write_raw(esp_blockdev_handle_t d, const uint8_t *src, uint64_t off, size_t len)
{
    return esp_partition_write(d->ctx, off, src, len);
}

static esp_err_t erase_raw(esp_blockdev_handle_t d, uint64_t off, size_t len)
{
    return esp_partition_erase_range(d->ctx, off, len);
}

static esp_err_t release_raw(esp_blockdev_handle_t d)
{
    CHECK(d->ctx == &partition && !data_mount_ready());
    CHECK(!wl && !registered);
    ++releases;
    return ESP_OK;
}

esp_err_t esp_partition_ptr_get_blockdev(const esp_partition_t *p, esp_blockdev_handle_t *out)
{
    static const esp_blockdev_ops_t raw_ops = {
        .read = read_raw, .write = write_raw, .erase = erase_raw, .release = release_raw,
    };
    static esp_blockdev_t device;
    CHECK(p == &partition);
    device.ctx = &partition;
    device.ops = &raw_ops;
    ESP_BLOCKDEV_FLAGS_INST_CONFIG_DEFAULT(device.device_flags);
    device.geometry.read_size = device.geometry.write_size = 1;
    device.geometry.erase_size = SECTOR;
    device.geometry.disk_size = SIZE;
    *out = &device;
    return ESP_OK;
}

void *ff_memalloc(UINT size) { return calloc(1, size); }
void ff_memfree(void *ptr) { free(ptr); }
int ff_mutex_create(int vol) { (void)vol; return 1; }
void ff_mutex_delete(int vol) { (void)vol; }
int ff_mutex_take(int vol) { (void)vol; return 1; }
void ff_mutex_give(int vol) { (void)vol; }

esp_err_t esp_vfs_fat_register(const esp_vfs_fat_conf_t *conf, FATFS **out)
{
    CHECK(!registered && !strcmp(conf->base_path, "/lua_data") && !strcmp(conf->fat_drive, "0:"));
    CHECK(!data_mount_ready());
    registered = true;
    memset(&fs, 0, sizeof(fs));
    *out = &fs;
    if (CASE("mutators")) {
        CHECK(proxy.ops->write(&proxy, flash, 0, 1) == ESP_ERR_NOT_ALLOWED);
        CHECK(proxy.ops->erase(&proxy, 0, SECTOR) == ESP_ERR_NOT_ALLOWED);
        CHECK(proxy.ops->ioctl(&proxy, ESP_BLOCKDEV_CMD_MARK_DELETED, NULL) == ESP_ERR_NOT_ALLOWED);
        CHECK(proxy.ops->ioctl(&proxy, 0xff, NULL) == ESP_ERR_NOT_ALLOWED);
        ++injected;
    }
    return ESP_OK;
}

esp_err_t esp_vfs_fat_unregister_path(const char *path)
{
    CHECK(registered && !strcmp(path, "/lua_data") && !data_mount_ready());
    registered = false;
    if (CASE("unmount") || CASE("close_unmount")) {
        ++injected;
        return CASE("unmount") ? ESP_FAIL : ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t esp_vfs_set_readonly_flag(const char *path)
{
    (void)path;
    CHECK(false);
    return ESP_FAIL;
}

esp_err_t real_paths_set(claw_path_root_t root, const char *path);

esp_err_t claw_paths_set(claw_path_root_t root, const char *path)
{
    CHECK(root == CLAW_PATH_DATA && !strcmp(path, "/lua_data") && !data_mount_ready() && registered);
    if (CASE("unmount") || CASE("publish")) return ESP_FAIL;
    ++published;
    return real_paths_set(root, path);
}

data_status_t data_test_cut(const char *stage)
{
    if (CASE("txn_cut") && !injected && !strcmp(stage, "after_backup")) {
        ++injected;
        return DATA_IO;
    }
    return DATA_OK;
}

static void verify_image(void)
{
    FILE *expected = fopen("expected.bin", "rb");
    CHECK(expected);
    char path[128];
    uint8_t ref[SECTOR], data[SECTOR];
    unsigned files = 0;
    while (fgets(path, sizeof(path), expected)) {
        path[strcspn(path, "\n")] = 0;
        uint32_t len;
        CHECK(fread(&len, sizeof(len), 1, expected) == 1 && len <= sizeof(ref));
        CHECK(fread(ref, 1, len, expected) == len);
        FILINFO info;
        CHECK(f_stat(path, &info) == FR_OK && info.fsize == len);
        CHECK(!strcmp(info.fname, strrchr(path, '/') + 1));
        FIL file = {0};
        UINT got;
        CHECK(f_open(&file, path, FA_READ) == FR_OK);
        CHECK(f_read(&file, data, sizeof(data), &got) == FR_OK && got == len);
        CHECK(!memcmp(ref, data, len) && f_close(&file) == FR_OK);
        ++files;
    }
    CHECK(feof(expected) && files == 25 && fclose(expected) == 0);
    CHECK(f_stat("0:/state/qrp1.ok", NULL) == FR_NO_FILE);
}

static void write_sector(FIL *file, uint8_t byte)
{
    uint8_t data[SECTOR];
    memset(data, byte, sizeof(data));
    UINT n;
    CHECK(f_lseek(file, 0) == FR_OK);
    CHECK(f_write(file, data, sizeof(data), &n) == FR_OK && n == sizeof(data));
    CHECK(f_sync(file) == FR_OK);
}

static void check_sector(const char *path, uint8_t byte)
{
    FIL file = {0};
    UINT n;
    uint8_t data[SECTOR];
    CHECK(f_open(&file, path, FA_READ) == FR_OK);
    CHECK(f_read(&file, data, SECTOR, &n) == FR_OK && n == SECTOR);
    CHECK(f_close(&file) == FR_OK);
    for (unsigned i = 0; i < SECTOR; ++i) CHECK(data[i] == byte);
}

static void measure(bool legacy)
{
    FIL file = {0};
    CHECK(f_open(&file, "0:/test.bin", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    write_sector(&file, 0);
    unsigned sync = 0, dirty = 0, sync_bytes = 0, dirty_bytes = 0;
    for (unsigned i = 1; i <= 32; ++i) {
        unsigned base = erases, bytes = programmed;
        CHECK(disk_ioctl(0, CTRL_SYNC, NULL) == RES_OK);
        sync += erases - base;
        sync_bytes += programmed - bytes;
        base = erases;
        bytes = programmed;
        write_sector(&file, i);
        dirty += erases - base;
        dirty_bytes += programmed - bytes;
    }
    CHECK(f_close(&file) == FR_OK);
    // With no wrap, each file commit rewrites data + directory. Legacy WL
    // rotates every 16 erases. BDL forces one rotation per sync instead.
    CHECK(sync == (legacy ? 0u : 32u) && dirty == (legacy ? 68u : 96u));
    const char *mode = legacy ? "old" : "bdl";
    printf(" %s_sync=%u %s_file=%u %s_sync_bytes=%u %s_file_bytes=%u",
           mode, sync, mode, dirty, mode, sync_bytes, mode, dirty_bytes);
}

static void old_volume(void)
{
    // Run the old WL and diskio code on a newly formatted FAT superfloppy.
    // Start from real 32-bit WL headers, since size_t in the host WL_Config is 64-bit.
    wl_handle_t handle;
    CHECK(wl_mount(&partition, &handle) == ESP_OK);
    CHECK(wl_size(handle) == LOGICAL && ff_diskio_register_wl_partition(0, handle) == ESP_OK);
    uint8_t work[SECTOR];
    const MKFS_PARM mkfs = {.fmt = FM_ANY | FM_SFD, .n_fat = 2, .au_size = SECTOR};
    CHECK(f_mkfs("0:", &mkfs, work, sizeof(work)) == FR_OK);
    CHECK(f_mount(&fs, "0:", 1) == FR_OK);
    measure(true);
    CHECK(f_mount(NULL, "0:", 0) == FR_OK);
    ff_diskio_unregister(0);
    ff_diskio_clear_pdrv_wl(handle);
    CHECK(wl_unmount(handle) == ESP_OK);
    CHECK(data_mount_open() == ESP_OK && data_mount_ready());
    check_sector("0:/test.bin", 32);
    measure(false);
    CHECK(data_mount_close() == ESP_OK && data_mount_open() == ESP_OK);
    check_sector("0:/test.bin", 32);
    CHECK(data_mount_close() == ESP_OK);
}

#include "txn_cases.h"

static void exercise(void)
{
    if (!strncmp(scenario, "txn_", 4) || !strncmp(scenario, "profile_", 8)) {
        transaction();
        return;
    }
    if (CASE("legacy")) {
        old_volume();
        return;
    }
    if (CASE("geometry")) partition.address += SECTOR;
    esp_err_t rc = data_mount_open();
    if (CASE("close_unmount")) {
        CHECK(rc == ESP_OK && data_mount_ready() && published == 1);
        CHECK(data_mount_close() != ESP_OK && !data_mount_ready() && injected == 1);
        CHECK(data_mount_open() != ESP_OK && !strcmp(data_mount_reason(), "storage_cleanup_failed"));
    } else if (CASE("factory") || CASE("writable") || CASE("wrap") || CASE("runtime_read")) {
        CHECK(rc == ESP_OK && data_mount_ready() && published == 1);
        CHECK(data_mount_open() != ESP_OK);
        if (CASE("runtime_read")) {
            uint8_t data[SECTOR];
            CHECK(disk_read(0, data, 0, 1) != RES_OK && injected && !data_mount_ready());
            CHECK(disk_write(0, data, 0, 1) != RES_OK);
        } else {
            verify_image();
        }
        if (CASE("writable") || CASE("wrap")) {
            const char *paths[] = {"0:/state/test.ok", "0:/scripts/custom.lua", "0:/skills/custom.json"};
            for (unsigned i = 0; i < 3; ++i) {
                FIL file = {0};
                CHECK(f_open(&file, paths[i], FA_WRITE | FA_CREATE_NEW) == FR_OK);
                write_sector(&file, i + 1);
                CHECK(f_close(&file) == FR_OK);
            }
            if (CASE("wrap")) {
                unsigned base = erases;
                for (unsigned i = 0; i < POSITIONS; ++i) CHECK(disk_ioctl(0, CTRL_SYNC, NULL) == RES_OK);
                // One revolution also erases both four-sector WL state areas.
                CHECK(erases - base == POSITIONS + 8);
                printf(" wrap_erases=%u", erases - base);
            }
            CHECK(data_mount_close() == ESP_OK && data_mount_open() == ESP_OK);
            verify_image();
            for (unsigned i = 0; i < 3; ++i) check_sector(paths[i], i + 1);
            CHECK(f_rename(paths[1], "0:/scripts/renamed.lua") == FR_OK);
            CHECK(f_unlink("0:/scripts/renamed.lua") == FR_OK && data_mount_ready());
            CHECK(data_mount_close() == ESP_OK && data_mount_open() == ESP_OK);
            CHECK(f_stat("0:/scripts/renamed.lua", NULL) == FR_NO_FILE);
            verify_image();
        }
        CHECK(data_mount_close() == ESP_OK && !data_mount_ready());
    } else {
        CHECK(rc != ESP_OK && !data_mount_ready() && !published);
        CHECK(data_mount_open() != ESP_OK);
        if (CASE("first_read") || CASE("fat_read") || CASE("unmount") || CASE("mutators")) {
            CHECK(injected == 1);
        }
        if (CASE("unmount")) CHECK(!strcmp(data_mount_reason(), "storage_cleanup_failed"));
        if (CASE("bad_fat") || CASE("fat_read")) CHECK(fat_reads > 0);
        if (CASE("bad_bpb")) {
            CHECK(rc == ESP_ERR_INVALID_SIZE && !fat_reads && !strcmp(data_mount_reason(), "storage_mount_failed"));
        }
        if (CASE("logical_read")) {
            CHECK(rc == ESP_FAIL && injected == 1 && !fat_reads && !strcmp(data_mount_reason(), "storage_io_failed"));
        }
        if (CASE("first_read")) CHECK(read_a >= 2 && !fat_reads);
    }
    if (!CASE("writable") && !CASE("wrap")) CHECK(!writes && !erases);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    scenario = argv[1];
    FILE *input = fopen("case.bin", "rb");
    CHECK(input && fread(flash, 1, SIZE, input) == SIZE && fgetc(input) == EOF && fclose(input) == 0);
    printf("%s", scenario);
    exercise();
    BYTE drive;
    CHECK(ff_diskio_get_drive(&drive) == ESP_OK && drive == 0);
    CHECK(!registered && !raw && !wl && !mounted && (CASE("geometry") || releases));
    FILE *output = fopen(!strncmp(scenario, "profile_", 8) ? "profile_after.bin" : "after.bin", "wb");
    CHECK(output && fwrite(flash, 1, SIZE, output) == SIZE && fclose(output) == 0);
    printf(" reason=%s erases=%u writes=%u injected=%u\n", data_mount_reason(), erases, writes, injected);
    return 0;
}

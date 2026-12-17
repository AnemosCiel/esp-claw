// SPDX-License-Identifier: Apache-2.0
#include "qr_cache_storage.h"
#include "qr_profile.h"
#include "sdkconfig.h"

#if CONFIG_QWEN_REALTIME_ONLY
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "claw_paths.h"
#include "esp_idf_version.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_vfs_fat.h"

static const char mount_path[] = "/data";
static const char label[] = "storage";

// Mounting unrecognised media is destructive even with FAT formatting off:
// IDF's WL_Flash::init may initialise, migrate or repair its own metadata.
// Only accept the known IDF 6.1 WL v2 geometry and two matching clean journals.
enum { SECTOR = 4096, RECORD = 16, STATE = 64 };
static unsigned le16(const uint8_t *p)
{
    return p[0] | (unsigned)p[1] << 8;
}

static bool known_fat12(const esp_partition_t *p, size_t boot, unsigned sectors)
{
    // Match FatFs check_fs() for an unpartitioned FAT12 volume. Do not
    // permit probing MBR/GPT entries when the boot sector is malformed.
    uint8_t bpb[36], tail[4];
    if (esp_partition_read(p, boot, bpb, sizeof(bpb)) != ESP_OK ||
        esp_partition_read(p, boot + 508, tail, sizeof(tail)) != ESP_OK ||
        le16(tail + 2) != 0xaa55 || memcmp(bpb, "\xeb\xfe\x90", 3) ||
        le16(bpb + 11) != SECTOR || le16(bpb + 19) != sectors ||
        le16(bpb + 32) || le16(bpb + 34)) return false;
    unsigned cluster = bpb[13], reserved = le16(bpb + 14), tables = bpb[16];
    unsigned entries = le16(bpb + 17), table_size = le16(bpb + 22);
    if (!cluster || (cluster & (cluster - 1)) || cluster * SECTOR > QR_CACHE_BANK ||
        !reserved || !tables || tables > 2 || !entries || entries % (SECTOR / 32) ||
        !table_size) return false;
    unsigned overhead = reserved + tables * table_size + entries / (SECTOR / 32);
    if (overhead + cluster > sectors) return false;
    unsigned clusters = (sectors - overhead) / cluster;
    return (clusters + 2) * 3 <= table_size * SECTOR * 2;
}

static bool known_media(const esp_partition_t *p)
{
    if (ESP_IDF_VERSION_MAJOR != 6 || ESP_IDF_VERSION_MINOR != 1 ||
        CONFIG_WL_SECTOR_SIZE != SECTOR || !p || p->readonly ||
        p->subtype != ESP_PARTITION_SUBTYPE_DATA_FAT ||
        p->size != 3 * 1024 * 1024) return false;
    const size_t sectors = p->size / SECTOR;
    const size_t span = (STATE + sectors * RECORD + SECTOR - 1) / SECTOR * SECTOR;
    const size_t first = p->size - SECTOR - 2 * span;
    const unsigned pages = first / SECTOR;
    uint32_t cfg[9], a[16], b[16];
    const uint32_t expected[] = {0, p->size, SECTOR, SECTOR, 16, RECORD, 2, 32};
    if (esp_partition_read(p, p->size - SECTOR, cfg, sizeof(cfg)) != ESP_OK ||
        memcmp(cfg, expected, sizeof(expected)) ||
        cfg[8] != esp_rom_crc32_le(UINT32_MAX, (const uint8_t *)cfg, sizeof(expected)) ||
        esp_partition_read(p, first, a, sizeof(a)) != ESP_OK ||
        esp_partition_read(p, first + span, b, sizeof(b)) != ESP_OK ||
        memcmp(a, b, sizeof(a)) ||
        a[15] != esp_rom_crc32_le(UINT32_MAX, (const uint8_t *)a, STATE - 4) ||
        a[0] || a[1] != pages || a[2] >= pages - 1 || a[3] >= 16 ||
        a[4] != 16 || a[5] != SECTOR || a[6] != 2) return false;

    // Each complete position record is four CRCs keyed by the WL device ID.
    // A partial write or any non-empty record after a gap is unsafe to mount.
    unsigned dummy = 0;
    for (unsigned i = 0; i < pages; i += 4) {
        unsigned n = pages - i < 4 ? pages - i : 4;
        size_t offset = first + STATE + i * RECORD;
        uint32_t rows[16];
        if (esp_partition_read(p, offset, rows, n * RECORD) != ESP_OK ||
            esp_partition_read(p, offset + span, b, n * RECORD) != ESP_OK ||
            memcmp(rows, b, n * RECORD)) return false;
        for (unsigned j = 0; j < n; ++j) {
            const uint32_t *r = rows + 4 * j;
            if ((r[0] & r[1] & r[2] & r[3]) == UINT32_MAX) continue;
            if (dummy != i + j) return false;
            for (unsigned k = 0; k < 4; ++k) {
                uint32_t value = a[7] + dummy * 4 + k;
                if (r[k] != esp_rom_crc32_le(UINT32_MAX, (const uint8_t *)&value, 4)) return false;
            }
            ++dummy;
        }
    }
    if (dummy == pages) return false;
    // WL_Flash::calcAddr(0), skipping the dummy page. Reject unknown BPBs
    // and allocation units that could round a 64 KiB bank above its budget.
    unsigned boot = (pages - 1 - a[2]) % (pages - 1);
    if (boot >= dummy) ++boot;
    return known_fat12(p, boot * SECTOR, pages - 1);
}

static esp_err_t space(void *ctx, uint64_t *total, uint64_t *remaining)
{
    (void)ctx;
    return esp_vfs_fat_info(mount_path, total, remaining);
}

static bool mount_data(void)
{
    if (claw_paths_get(CLAW_PATH_DATA)) return false;
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                        ESP_PARTITION_SUBTYPE_ANY, label);
    if (!known_media(p)) return false;
    const esp_vfs_fat_mount_config_t config = {.max_files = 6, .format_if_mount_failed = false};
    static wl_handle_t handle = WL_INVALID_HANDLE;
    if (esp_vfs_fat_spiflash_mount_rw_wl(mount_path, label, &config, &handle) != ESP_OK) return false;
    return claw_paths_set(CLAW_PATH_DATA, mount_path) == ESP_OK &&
           claw_paths_set_space_provider(CLAW_PATH_DATA, space, NULL) == ESP_OK;
}

bool qr_cache_storage_init(void)
{
    // Boot owner runs before RX. Do not retry a failed mount: wl_unmount()
    // itself flushes a position update, even after a FAT mount failure.
    static atomic_bool started, ready;
    if (!atomic_exchange(&started, true)) atomic_store(&ready, mount_data());
    return atomic_load(&ready);
}

static bool bank_path(unsigned voice, char path[64])
{
    if (voice >= QR_STYLE_COUNT || !qr_cache_storage_init()) return false;
    char name[16];
    snprintf(name, sizeof(name), "QRACK%u.BIN", voice);
    return claw_paths_join(CLAW_PATH_DATA, name, path, 64) == ESP_OK;
}

size_t qr_cache_read_bank(unsigned voice, void *bank)
{
    char path[64];
    if (!bank || !bank_path(voice, path)) return 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size <= QR_CACHE_BANK &&
              read(fd, bank, st.st_size) == st.st_size;
    if (close(fd) != 0) return 0;
    return ok ? (size_t)st.st_size : 0;
}

bool qr_cache_write_slot(unsigned voice, const uint8_t *bank,
                         size_t offset, size_t bytes, size_t entry, size_t entry_size)
{
    char path[64];
    uint64_t total, remaining;
    if (!bank || !bank_path(voice, path) || offset > QR_CACHE_BANK || bytes > QR_CACHE_BANK - offset ||
        entry < 8 || entry > offset || entry_size > offset - entry ||
        claw_paths_get_space(CLAW_PATH_DATA, &total, &remaining) != ESP_OK ||
        remaining < QR_CACHE_BANK) return false;
    int fd = open(path, O_RDWR);
    if (fd < 0 && errno == ENOENT) {
        fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
        if (fd < 0) return false;
        if (write(fd, bank, 8) != 8) {
            close(fd);
            return false;
        }
    }
    if (fd < 0) return false;
    // Never truncate, remove, or repurpose an unrelated file at this path.
    struct stat st;
    uint8_t magic[8];
    bool ok = fstat(fd, &st) == 0 && st.st_size >= 8 && st.st_size <= QR_CACHE_BANK &&
              lseek(fd, 0, SEEK_SET) == 0 && read(fd, magic, sizeof(magic)) == sizeof(magic) &&
              !memcmp(magic, bank, sizeof(magic));
    // FatFs does not zero-fill gaps on seek. Initialise the unused directory
    // and any missing data explicitly so no stale flash bytes become visible.
    static const uint8_t zeros[256];
    if (ok && (size_t)st.st_size < offset) {
        ok = lseek(fd, st.st_size, SEEK_SET) == st.st_size;
        size_t gap = offset - st.st_size;
        while (ok && gap) {
            size_t n = gap < sizeof(zeros) ? gap : sizeof(zeros);
            ok = write(fd, zeros, n) == (ssize_t)n;
            gap -= n;
        }
    }
    ok = ok && lseek(fd, offset, SEEK_SET) == (off_t)offset &&
         write(fd, bank + offset, bytes) == (ssize_t)bytes && fsync(fd) == 0 &&
         lseek(fd, entry, SEEK_SET) == (off_t)entry &&
         write(fd, bank + entry, entry_size) == (ssize_t)entry_size && fsync(fd) == 0;
    return close(fd) == 0 && ok;
}
#else
bool qr_cache_storage_init(void) { return false; }
#endif

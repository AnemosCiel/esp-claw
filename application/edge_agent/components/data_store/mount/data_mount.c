// SPDX-License-Identifier: Apache-2.0
// S31 16 MiB layout only. Requalify on changes to partition, WL or FAT code.
#include "data_mount.h"

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include "claw_paths.h"
#include "diskio_bdl.h"
#include "esp_blockdev.h"
#include "esp_flash.h"
#include "esp_idf_version.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_vfs_fat.h"
#include "wear_levelling.h"

#define DATA_ROOT "/lua_data"
#define TRY(expr) do { esp_err_t e_ = (expr); if (e_ != ESP_OK) return e_; } while (0)

enum {
    BASE = 0xcaa000, SECTOR = 4096, SIZE = 768 * SECTOR,
    // WL v2: 64-byte header and 768 16-byte records rounded up to four sectors.
    CFG = SIZE - SECTOR, STATE_B = CFG - 4 * SECTOR, STATE_A = STATE_B - 4 * SECTOR,
    POSITIONS = STATE_A / SECTOR, LOGICAL = STATE_A - SECTOR, // exclude dummy
};
_Static_assert(ESP_IDF_VERSION == ESP_IDF_VERSION_VAL(6, 1, 1), "Requalify S31 DATA mount");
_Static_assert(CONFIG_WL_SECTOR_SIZE == SECTOR && FF_MAX_SS == SECTOR, "S31 requires 4K sectors");

// Only the DATA owner changes the lifecycle. Health is also queried off-task.
// MOUNT_PROBING and MOUNT_CLOSING deny mutation even if IDF calls a repairing initializer
// or an implicit flush. A failed I/O revokes write access immediately.
enum {
    MOUNT_CLOSED, MOUNT_PROBING, MOUNT_READY, MOUNT_CLOSING, MOUNT_PARTITION,
    MOUNT_INVALID_WL, MOUNT_INVALID_FAT, MOUNT_IO, MOUNT_CLEANUP,
};
static atomic_int status;
static esp_blockdev_t proxy;
static esp_blockdev_handle_t raw, wl;
static bool mounted;

bool data_mount_ready(void)
{
    return status == MOUNT_READY;
}

int data_mount_drive(void)
{
    return data_mount_ready() ? ff_diskio_get_pdrv_bdl(wl) : -1;
}

// The sole DATA owner runs the one-time layout change before accepting
// requests. FatFs builds its own directory entries and FAT12 chains, but
// nothing makes them reachable until the migration record is durable.
static const esp_blockdev_ops_t *direct;
static uint32_t staged_sector[3];
static uint8_t *staged_pages;

static uint8_t *staged(uint64_t off)
{
    for (unsigned i = 0; i < 3; ++i)
        if (off == staged_sector[i] * SECTOR) return staged_pages + i * SECTOR;
    return NULL;
}

static esp_err_t stage_read(esp_blockdev_handle_t dev, uint8_t *dst, size_t cap, uint64_t off, size_t len)
{
    if (len != SECTOR || cap < len) return ESP_ERR_INVALID_SIZE;
    uint8_t *page = staged(off);
    if (!page) return direct->read(dev, dst, cap, off, len);
    memcpy(dst, page, len);
    return ESP_OK;
}

static esp_err_t stage_erase(esp_blockdev_handle_t dev, uint64_t off, size_t len)
{
    if (len != SECTOR) return ESP_ERR_INVALID_SIZE;
    return staged(off) ? ESP_OK : direct->erase(dev, off, len);
}

static esp_err_t stage_write(esp_blockdev_handle_t dev, const uint8_t *src, uint64_t off, size_t len)
{
    if (len != SECTOR) return ESP_ERR_INVALID_SIZE;
    uint8_t *page = staged(off);
    if (!page) return direct->write(dev, src, off, len);
    memcpy(page, src, len);
    return ESP_OK;
}

void data_mount_stage(uint32_t fat, uint32_t parent, uint8_t *pages)
{
    static esp_blockdev_ops_t ops;
    if (!pages) {
        wl->ops = direct;
        staged_pages = NULL;
        return;
    }
    staged_pages = pages;
    staged_sector[0] = fat;
    staged_sector[1] = fat + 1;
    staged_sector[2] = parent;
    direct = wl->ops;
    ops = *direct;
    ops.read = stage_read;
    ops.erase = stage_erase;
    ops.write = stage_write;
    wl->ops = &ops;
}

const char *data_mount_reason(void)
{
    static const char *const reasons[] = {
        "storage_closed", "storage_probing", "ok", "storage_closing", "storage_unavailable",
        "storage_invalid_or_uninitialized", "storage_mount_failed", "storage_io_failed",
        "storage_cleanup_failed",
    };
    return reasons[atomic_load(&status)];
}

static esp_err_t io_result(esp_err_t result)
{
    if (result != ESP_OK) status = MOUNT_IO;
    return result;
}

static esp_err_t guarded_read(esp_blockdev_handle_t dev, uint8_t *dst, size_t cap,
                              uint64_t off, size_t len)
{
    if (dev != &proxy || !dst || cap < len || off > SIZE || len > SIZE - off) {
        return io_result(ESP_ERR_INVALID_ARG);
    }
    esp_err_t rc = raw->ops->read(raw, dst, cap, off, len);
    // WL_Flash::init may ignore a failed first read and inspect its destination.
    if (rc != ESP_OK) memset(dst, 0, len);
    return io_result(rc);
}

static esp_err_t guarded_write(esp_blockdev_handle_t dev, const uint8_t *src,
                               uint64_t off, size_t len)
{
    if (dev != &proxy || !data_mount_ready() || !src || off > SIZE || len > SIZE - off) {
        return io_result(ESP_ERR_NOT_ALLOWED);
    }
    return io_result(raw->ops->write(raw, src, off, len));
}

static esp_err_t guarded_erase(esp_blockdev_handle_t dev, uint64_t off, size_t len)
{
    if (dev != &proxy || !data_mount_ready() || off > SIZE || len > SIZE - off ||
        off % SECTOR || len % SECTOR) {
        return io_result(ESP_ERR_NOT_ALLOWED);
    }
    return io_result(raw->ops->erase(raw, off, len));
}

static esp_err_t guarded_ioctl(esp_blockdev_handle_t dev, uint8_t cmd, void *args)
{
    (void)args;
    // FatFs sends advisory TRIM on truncate/unlink. The partition BDL has no
    // ioctl and WL passes sector addresses through untranslated. Never forward.
    if (dev == &proxy && data_mount_ready() && cmd == ESP_BLOCKDEV_CMD_MARK_DELETED) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return io_result(ESP_ERR_NOT_ALLOWED);
}

static const esp_blockdev_ops_t ops = {
    .read = guarded_read, .write = guarded_write, .erase = guarded_erase, .ioctl = guarded_ioctl,
};

static uint32_t crc(const void *data, size_t len)
{
    return esp_rom_crc32_le(UINT32_MAX, data, len);
}

// recoverPos() trusts A and stops at the first invalid record. Require the
// same valid prefix and erased tail on both copies, including across sectors.
static esp_err_t check_positions(uint32_t device)
{
    uint32_t a[64], b[64];
    bool tail = false;
    for (unsigned i = 0; i < POSITIONS; i += 16) {
        unsigned count = POSITIONS - i < 16 ? POSITIONS - i : 16;
        unsigned off = 64 + 16 * i, len = 16 * count;
        TRY(guarded_read(&proxy, (uint8_t *)a, sizeof(a), STATE_A + off, len));
        TRY(guarded_read(&proxy, (uint8_t *)b, sizeof(b), STATE_B + off, len));
        if (memcmp(a, b, len)) return ESP_ERR_INVALID_CRC;
        for (unsigned j = 0; j < 4 * count; j += 4) {
            if ((a[j] & a[j + 1] & a[j + 2] & a[j + 3]) == UINT32_MAX) {
                tail = true;
                continue;
            }
            if (tail) return ESP_ERR_INVALID_CRC;
            for (unsigned k = 0; k < 4; ++k) {
                uint32_t n = device + 4 * i + j + k;
                if (a[j + k] != crc(&n, sizeof(n))) return ESP_ERR_INVALID_CRC;
            }
        }
    }
    return tail ? ESP_OK : ESP_ERR_INVALID_STATE; // incomplete wrap
}

static esp_err_t check_wl(void)
{
    // wl_get_blockdev derives a fresh config and can ignore a corrupt stored one.
    const uint32_t expected[] = {0, SIZE, SECTOR, SECTOR, 16, 16, 2, 32};
    uint32_t cfg[9], a[16], b[16];
    TRY(guarded_read(&proxy, (uint8_t *)cfg, sizeof(cfg), CFG, sizeof(cfg)));
    TRY(guarded_read(&proxy, (uint8_t *)a, sizeof(a), STATE_A, sizeof(a)));
    TRY(guarded_read(&proxy, (uint8_t *)b, sizeof(b), STATE_B, sizeof(b)));
    if (memcmp(cfg, expected, sizeof(expected)) || cfg[8] != crc(cfg, sizeof(expected)) ||
        memcmp(a, b, sizeof(a)) || a[15] != crc(a, 60) || a[0] != 0 || a[1] != POSITIONS ||
        a[2] >= POSITIONS - 1 || a[3] >= 16 || a[4] != 16 || a[5] != SECTOR || a[6] != 2 ||
        memcmp(a + 8, (uint32_t[7]){0}, 28)) return ESP_ERR_INVALID_CRC;
    return check_positions(a[7]);
}

static esp_err_t probe(void)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                       ESP_PARTITION_SUBTYPE_DATA_FAT, "storage");
    if (!p || p->flash_chip != esp_flash_default_chip || p->address != BASE || p->size != SIZE ||
        p->erase_size != SECTOR || p->readonly || p->encrypted) return ESP_ERR_INVALID_STATE;
    TRY(esp_partition_ptr_get_blockdev(p, &raw));
    if (raw->geometry.disk_size != SIZE || raw->geometry.erase_size != SECTOR ||
        raw->geometry.read_size != 1 || raw->geometry.write_size != 1 ||
        raw->device_flags.read_only || !raw->device_flags.erase_before_write) {
        return ESP_ERR_INVALID_SIZE;
    }

    proxy = *raw;
    proxy.ctx = NULL;
    proxy.ops = &ops;
    status = MOUNT_INVALID_WL;
    TRY(check_wl());
    TRY(wl_get_blockdev(&proxy, &wl));
    if (status == MOUNT_IO || wl->geometry.disk_size != LOGICAL || wl->geometry.erase_size != SECTOR) {
        return ESP_ERR_INVALID_STATE;
    }

    // IDF 6.1.1 with 4 KiB WL writes through to the partition. Its optional
    // CTRL_SYNC hook only forces an extra dummy-sector move (128 programs)
    // per FatFs sync. Keep f_sync/sync_fs and the normal erase-driven moves.
    static esp_blockdev_ops_t fat_ops;
    fat_ops = *wl->ops;
    fat_ops.sync = NULL;
    wl->ops = &fat_ops;

    status = MOUNT_INVALID_FAT;
    // Production uses a superfloppy. Reject a BPB extending beyond the logical
    // partition before FatFs sees it (WL maps logical addresses modulo size).
    uint8_t boot[36];
    TRY(io_result(wl->ops->read(wl, boot, sizeof(boot), 0, sizeof(boot))));
    uint16_t bytes, sectors;
    uint32_t large;
    memcpy(&bytes, boot + 11, sizeof(bytes));
    memcpy(&sectors, boot + 19, sizeof(sectors));
    memcpy(&large, boot + 32, sizeof(large));
    if (bytes != SECTOR || (sectors ? sectors : large) != LOGICAL / SECTOR) {
        return ESP_ERR_INVALID_SIZE;
    }

    const esp_vfs_fat_mount_config_t config = {
        .format_if_mount_failed = false, .max_files = 4, .allocation_unit_size = SECTOR,
    };
    esp_err_t rc = esp_vfs_fat_bdl_mount(DATA_ROOT, wl, &config);
    if (rc != ESP_OK) {
        // IDF 6.1.1 removes diskio but retains the BDL lookup slot on failure.
        ff_diskio_clear_pdrv_bdl(wl);
        return rc;
    }
    mounted = true;
    if (status == MOUNT_IO) return ESP_ERR_INVALID_STATE;
    TRY(claw_paths_set(CLAW_PATH_DATA, DATA_ROOT));
    return status == MOUNT_IO ? ESP_ERR_INVALID_STATE : ESP_OK;
}

static esp_err_t detach(void)
{
    esp_err_t rc = ESP_OK;
    if (mounted) {
        if (ff_diskio_get_pdrv_bdl(wl) == 0xff) return ESP_ERR_INVALID_STATE;
        rc = esp_vfs_fat_bdl_unmount(DATA_ROOT, wl);
        // IDF removes the slot before the final VFS unregister, which can
        // itself fail. Only release if this call really detached the drive.
        if (ff_diskio_get_pdrv_bdl(wl) != 0xff) return ESP_ERR_INVALID_STATE;
        mounted = false;
    }
    if (wl) {
        // No dirty cache in WL 6.1.1. Its release-time flush moves the dummy
        // sector even on a clean probe and ignores errors. Suppress that flush.
        proxy.device_flags.read_only = 1;
        TRY(wl->ops->release(wl));
        wl = NULL;
    }
    if (raw) {
        TRY(raw->ops->release(raw));
        raw = NULL;
    }
    return rc;
}

esp_err_t data_mount_open(void)
{
    if (status != MOUNT_CLOSED) return ESP_ERR_INVALID_STATE;
    status = MOUNT_PROBING;
    esp_err_t rc = probe();
    if (rc == ESP_OK) {
        status = MOUNT_READY;
    } else if (detach() != ESP_OK) {
        status = MOUNT_CLEANUP;
    } else if (status == MOUNT_PROBING) {
        status = MOUNT_PARTITION;
    }
    return rc;
}

esp_err_t data_mount_close(void)
{
    if (!mounted || status == MOUNT_CLEANUP) return ESP_ERR_INVALID_STATE;
    status = MOUNT_CLOSING;
    esp_err_t rc = detach();
    status = rc == ESP_OK ? MOUNT_CLOSED : MOUNT_CLEANUP;
    return rc;
}

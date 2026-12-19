// SPDX-License-Identifier: Apache-2.0
// Standalone IDF 6.1.1 fixture. Never link its flash hooks into the product.
#include "w1_bdl.h"

#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include "diskio.h"
#include "diskio_bdl.h"
#include "diskio_wl.h"
#include "esp_blockdev.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "w1_log.h"

#define LABEL "w1scratch"
#define MOUNT "/w1fat"
#define FILE_NAME MOUNT "/TEST.BIN"
#define TRY(call) do { esp_err_t err_ = (call); if (err_ != ESP_OK) return err_; } while (0)

enum {
    BASE = 0xfb0000, SIZE = 0x40000, SECTOR = 4096, SAMPLES = 32,
    // 64 raw sectors: 60 logical, one dummy, two state sectors, one config.
    CFG = SIZE - SECTOR, STATE_B = CFG - SECTOR, STATE_A = STATE_B - SECTOR,
    LOGICAL = STATE_A - SECTOR,
};
_Static_assert(CONFIG_WL_SECTOR_SIZE == SECTOR && FF_MAX_SS == SECTOR,
               "Wave 1 requires 4096-byte WL and FAT sectors");

// Single writer. Counters include legacy WL calls that bypass the BDL proxy.
static unsigned s_erases, s_writes, s_violations;

static bool in_scratch(const esp_partition_t *p, size_t off, size_t len)
{
    return p && p->flash_chip == esp_flash_default_chip && p->address == BASE &&
           p->size == SIZE && p->erase_size == SECTOR && !p->encrypted && !p->readonly &&
           p->type == ESP_PARTITION_TYPE_DATA && p->subtype == ESP_PARTITION_SUBTYPE_DATA_FAT &&
           strcmp(p->label, LABEL) == 0 && off <= SIZE && len <= SIZE - off;
}

esp_err_t __real_esp_partition_erase_range(const esp_partition_t *, size_t, size_t);
esp_err_t __real_esp_partition_write(const esp_partition_t *, size_t, const void *, size_t);

esp_err_t __wrap_esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t len)
{
    if (!in_scratch(p, off, len) || off % SECTOR || len % SECTOR) {
        ++s_violations;
        return ESP_ERR_NOT_ALLOWED;
    }
    TRY(__real_esp_partition_erase_range(p, off, len));
    s_erases += len / SECTOR;
    return ESP_OK;
}

esp_err_t __wrap_esp_partition_write(const esp_partition_t *p, size_t off, const void *src, size_t len)
{
    if (!in_scratch(p, off, len)) {
        ++s_violations;
        return ESP_ERR_NOT_ALLOWED;
    }
    TRY(__real_esp_partition_write(p, off, src, len));
    ++s_writes;
    return ESP_OK;
}

typedef enum {
    NORMAL, BLANK, BAD_CFG, BAD_A, BAD_B, BOTH, VERSION, FIRST_READ, FAT_READ, UNMOUNT, MUTATORS
} fault_t;

typedef struct {
    esp_blockdev_t proxy;
    esp_blockdev_handle_t raw, wl;
    fault_t fault;
    bool writable, mounted, read_error, in_fat, injected;
    bool saw_fault, fat_read, unexpected_io;
    esp_err_t unmount_rc, write_error;
    unsigned blocked, erased, written, release_blocked, release_erased;
    const char *stage;
} gate_t;

// A refusal is evidence only once the stack has actually inspected the
// synthesized defect. Match the bytes changed by inject_fixture(), including
// either copy when both states carry the same fault.
static bool reads_fault(fault_t fault, uint64_t off, size_t len)
{
    if (fault == BLANK) {
        return len != 0;
    }
    if (fault == BAD_CFG) {
        return off <= CFG + 32 && off + len > CFG + 32;
    }
    if (fault < BAD_A || fault > VERSION) {
        return false;
    }
    unsigned field = fault == VERSION ? 24 : 60;
    return (fault != BAD_B && off <= STATE_A + field && off + len > STATE_A + field) ||
           (fault != BAD_A && off <= STATE_B + field && off + len > STATE_B + field);
}

static esp_err_t proxy_read(esp_blockdev_handle_t dev, uint8_t *dst, size_t cap,
                            uint64_t off, size_t len)
{
    gate_t *g = dev->ctx;
    esp_err_t rc = ESP_FAIL;
    bool inject = !g->read_error && ((g->fault == FIRST_READ && off == STATE_A && !g->in_fat) ||
                                     (g->fault == FAT_READ && g->in_fat));
    if (inject) {
        // WL 6.1.1 may ignore the first state read error. Give it deterministic bytes.
        g->injected = true;
        memset(dst, 0, cap < len ? cap : len);
    } else if (off <= SIZE && len <= SIZE - off) {
        rc = g->raw->ops->read(g->raw, dst, cap, off, len);
    }
    if (rc != ESP_OK) {
        g->unexpected_io |= !inject;
        g->read_error = true;
        g->writable = false;
    } else if (g->fault != NORMAL) {
        g->saw_fault |= reads_fault(g->fault, off, len);
        g->fat_read |= g->in_fat && len != 0;
    }
    return rc;
}

static esp_err_t deny(gate_t *g)
{
    ++g->blocked;
    g->writable = false;
    return ESP_ERR_NOT_ALLOWED;
}

static esp_err_t proxy_write(esp_blockdev_handle_t dev, const uint8_t *src, uint64_t off, size_t len)
{
    gate_t *g = dev->ctx;
    if (!g->writable || off > SIZE || len > SIZE - off) {
        return deny(g);
    }
    esp_err_t rc = g->raw->ops->write(g->raw, src, off, len);
    if (rc != ESP_OK) {
        g->writable = false;
        g->write_error = rc;
        return rc;
    }
    ++g->written;
    return ESP_OK;
}

static esp_err_t proxy_erase(esp_blockdev_handle_t dev, uint64_t off, size_t len)
{
    gate_t *g = dev->ctx;
    if (!g->writable || off > SIZE || len > SIZE - off || off % SECTOR || len % SECTOR) {
        return deny(g);
    }
    esp_err_t rc = g->raw->ops->erase(g->raw, off, len);
    if (rc != ESP_OK) {
        g->writable = false;
        g->write_error = rc;
        return rc;
    }
    g->erased += len / SECTOR;
    return ESP_OK;
}

static esp_err_t proxy_ioctl(esp_blockdev_handle_t dev, uint8_t cmd, void *args)
{
    (void)cmd;
    (void)args;
    // Partition BDL has no query ioctls. Never forward TRIM, ERASE or unknowns.
    return deny(dev->ctx);
}

static const esp_blockdev_ops_t s_proxy_ops = {
    .read = proxy_read, .write = proxy_write, .erase = proxy_erase, .ioctl = proxy_ioctl,
};

static const esp_vfs_fat_mount_config_t s_mount = {
    .format_if_mount_failed = false, .max_files = 2, .allocation_unit_size = SECTOR,
};

// WL 6.1.1 derives its working config without reading the stored config CRC.
// This test is deliberately pinned to the synthetic 256 KiB layout.
static esp_err_t check_headers(gate_t *g)
{
    const uint32_t expected[] = {0, SIZE, SECTOR, SECTOR, 16, 16, 2, 32};
    uint32_t cfg[9], a[16], b[16];
    TRY(proxy_read(&g->proxy, (uint8_t *)cfg, sizeof(cfg), CFG, sizeof(cfg)));
    TRY(proxy_read(&g->proxy, (uint8_t *)a, sizeof(a), STATE_A, sizeof(a)));
    TRY(proxy_read(&g->proxy, (uint8_t *)b, sizeof(b), STATE_B, sizeof(b)));
    if (memcmp(cfg, expected, sizeof(expected)) ||
        cfg[8] != esp_rom_crc32_le(UINT32_MAX, (uint8_t *)cfg, sizeof(expected)) ||
        memcmp(a, b, sizeof(a)) || a[1] != STATE_A / SECTOR || a[4] != 16 ||
        a[5] != SECTOR || a[6] != 2 ||
        a[15] != esp_rom_crc32_le(UINT32_MAX, (uint8_t *)a, 60)) {
        return ESP_ERR_INVALID_CRC;
    }
    return ESP_OK;
}

static esp_err_t probe_mount(gate_t *g, const esp_partition_t *p)
{
    g->stage = "partition";
    TRY(esp_partition_ptr_get_blockdev(p, &g->raw));
    g->proxy = *g->raw;
    g->proxy.ctx = g;
    g->proxy.ops = &s_proxy_ops;
    // Exercise actual repair attempts under the deny gate. Do not propagate a
    // read_only flag that would prevent promotion on the same clean instance.
    g->stage = "wl_init";
    TRY(wl_get_blockdev(&g->proxy, &g->wl));
    if (g->wl->geometry.disk_size != LOGICAL) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (g->read_error || g->blocked) {
        return ESP_ERR_INVALID_STATE;
    }
    g->stage = "headers";
    TRY(check_headers(g));
    g->stage = "fat_mount";
    g->in_fat = true;
    esp_err_t rc = esp_vfs_fat_bdl_mount(MOUNT, g->wl, &s_mount);
    if (rc != ESP_OK) {
        // IDF unregisters diskio on error but leaves its BDL lookup slot populated.
        ff_diskio_clear_pdrv_bdl(g->wl);
        return rc;
    }
    g->mounted = true;
    return (g->read_error || g->blocked) ? ESP_ERR_INVALID_STATE : ESP_OK;
}

static esp_err_t probe_close(gate_t *g)
{
    esp_err_t rc = ESP_OK;
    if (g->mounted) {
        if (g->fault == UNMOUNT) {
            // Trigger an actual final VFS unregister failure. IDF 6.1.1 has
            // already detached FatFs and diskio, so only the real VFS path remains.
            g->unmount_rc = esp_vfs_fat_bdl_unmount("/w1absent", g->wl);
            rc = esp_vfs_fat_unregister_path(MOUNT);
        } else {
            rc = esp_vfs_fat_bdl_unmount(MOUNT, g->wl);
        }
        if (rc != ESP_OK) {
            g->writable = false;
        }
    }
    // WL release calls flush even on a read-only inspection and ignores its
    // return value. Keep the gate alive until the last possible mutation.
    if (g->wl) {
        unsigned blocked = g->blocked, erased = g->erased;
        esp_err_t released = g->wl->ops->release(g->wl);
        g->release_blocked = g->blocked - blocked;
        g->release_erased = g->erased - erased;
        if (released != ESP_OK) {
            rc = released;
        }
    }
    if (g->raw && g->raw->ops->release(g->raw) != ESP_OK) {
        rc = ESP_FAIL;
    }
    return g->write_error != ESP_OK ? g->write_error : rc;
}

static void log_hash(const char *name, const char *phase, const uint8_t hash[32])
{
    static const char hex[] = "0123456789abcdef";
    char buf[65];
    for (size_t i = 0; i < 32; ++i) {
        buf[2 * i] = hex[hash[i] >> 4];
        buf[2 * i + 1] = hex[hash[i] & 15];
    }
    buf[64] = 0;
    w1_log("W1 bdl case=%s %s=%s", name, phase, buf);
}

typedef struct {
    uint8_t *image;
    size_t offset, length, attempted;
    uint8_t original[32];
    bool digest_ready;
} fixture_t;

// Copy all affected sectors before the first erase. A failing erase/write
// can leave a partial sector, so mark it for recovery before starting it.
static esp_err_t inject_fixture(const esp_partition_t *p, uint32_t *page, fault_t fault,
                                fixture_t *fixture)
{
    fixture->offset = fault == BAD_CFG ? CFG : (fault == BAD_B ? STATE_B : STATE_A);
    fixture->length = (fault == BOTH || fault == VERSION) ? 2 * SECTOR : SECTOR;
    TRY(esp_partition_get_sha256(p, fixture->original));
    fixture->digest_ready = true;
    fixture->image = heap_caps_malloc(fixture->length, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!fixture->image) {
        return ESP_ERR_NO_MEM;
    }
    TRY(esp_partition_read(p, fixture->offset, fixture->image, fixture->length));
    for (size_t pos = 0; pos < fixture->length; pos += SECTOR) {
        size_t off = fixture->offset + pos;
        memcpy(page, fixture->image + pos, SECTOR);
        if (fault == VERSION) {
            page[6] ^= 1;
            page[15] = esp_rom_crc32_le(UINT32_MAX, (uint8_t *)page, 60);
        } else {
            page[fault == BAD_CFG ? 8 : 15] ^= 1;
        }
        fixture->attempted = pos + SECTOR;
        TRY(esp_partition_erase_range(p, off, SECTOR));
        TRY(esp_partition_write(p, off, page, SECTOR));
    }
    return ESP_OK;
}

static esp_err_t restore_fixture(const esp_partition_t *p, const fixture_t *fixture)
{
    esp_err_t result = ESP_OK;
    // Even when the first sector cannot be recovered, try the second and
    // independently check the entire partition against its original digest.
    for (size_t pos = 0; pos < fixture->attempted; pos += SECTOR) {
        size_t off = fixture->offset + pos;
        esp_err_t rc = esp_partition_erase_range(p, off, SECTOR);
        if (rc == ESP_OK) {
            rc = esp_partition_write(p, off, fixture->image + pos, SECTOR);
        }
        if (rc != ESP_OK) {
            result = rc;
        }
    }
    uint8_t restored[32];
    esp_err_t hash_rc = esp_partition_get_sha256(p, restored);
    if (hash_rc != ESP_OK) {
        return hash_rc;
    }
    return memcmp(fixture->original, restored, sizeof(restored)) ? ESP_ERR_INVALID_CRC : result;
}

static bool test_denials(gate_t *g)
{
    esp_blockdev_t *dev = &g->proxy;
    uint8_t dummy = 0;
    esp_blockdev_cmd_arg_erase_t range = {.erase_len = SECTOR};
    return dev->ops->write(dev, &dummy, 0, 1) == ESP_ERR_NOT_ALLOWED &&
           dev->ops->erase(dev, 0, SECTOR) == ESP_ERR_NOT_ALLOWED &&
           dev->ops->ioctl(dev, ESP_BLOCKDEV_CMD_MARK_DELETED, &range) == ESP_ERR_NOT_ALLOWED &&
           dev->ops->ioctl(dev, ESP_BLOCKDEV_CMD_ERASE_CONTENTS, &range) == ESP_ERR_NOT_ALLOWED &&
           dev->ops->ioctl(dev, 0xff, NULL) == ESP_ERR_NOT_ALLOWED;
}

static bool media_rejected(const gate_t *g, esp_err_t rc)
{
    // A clean rejection may precede any repair attempt. Do not credit a
    // partition/open failure, malformed test geometry, OOM or raw I/O error.
    if (!g->saw_fault || g->read_error || g->mounted || (g->in_fat && !g->fat_read)) {
        return false;
    }
    switch (rc) {
    case ESP_ERR_NOT_ALLOWED:
    case ESP_ERR_INVALID_CRC:
    case ESP_ERR_INVALID_VERSION:
    case ESP_ERR_INVALID_STATE:
    case ESP_FAIL: // IDF maps f_mount failures to ESP_FAIL, including FR_NO_FILESYSTEM.
        return true;
    case ESP_ERR_NOT_SUPPORTED:
        return g->fault == VERSION;
    default:
        return false;
    }
}

static esp_err_t rejection(const esp_partition_t *p, uint32_t *page, fault_t fault, const char *name)
{
    uint8_t before[32], after[32];
    fixture_t fixture = {0};
    gate_t g = {.fault = fault, .stage = "partition"};
    esp_err_t rc, hash_rc, cleanup = ESP_OK;
    unsigned erases, writes;
    bool pass = false, expected = false, media = false, had_wl;
    bool corrupt = fault >= BAD_CFG && fault <= VERSION;
    if (corrupt) {
        rc = inject_fixture(p, page, fault, &fixture);
        if (rc != ESP_OK) {
            goto restore;
        }
    }
    rc = esp_partition_get_sha256(p, before);
    if (rc != ESP_OK) {
        goto restore;
    }
    log_hash(name, "before", before);
    erases = s_erases;
    writes = s_writes;
    rc = probe_mount(&g, p);
    switch (fault) {
    case BLANK:
    case BAD_A:
    case BAD_B:
    case BOTH:
    case VERSION:
        media = true;
        expected = media_rejected(&g, rc);
        break;
    case BAD_CFG:
        expected = g.saw_fault && rc == ESP_ERR_INVALID_CRC;
        break;
    case FIRST_READ:
    case FAT_READ:
        expected = rc != ESP_OK && rc != ESP_ERR_NO_MEM && g.injected && g.read_error;
        break;
    case UNMOUNT:
        expected = rc == ESP_OK && g.mounted;
        break;
    case MUTATORS:
        expected = rc == ESP_OK && test_denials(&g) && g.blocked == 5;
        break;
    case NORMAL:
        break;
    }
    had_wl = g.wl != NULL;
    cleanup = probe_close(&g);
    // A private probe mounted before a teardown fault is never published.
    if (fault == UNMOUNT) {
        expected = expected && g.unmount_rc == ESP_ERR_INVALID_STATE && g.release_blocked == 1;
        rc = g.unmount_rc;
    } else if (fault == MUTATORS && expected) {
        rc = ESP_ERR_NOT_ALLOWED;
    }
    hash_rc = esp_partition_get_sha256(p, after);
    if (hash_rc != ESP_OK) {
        rc = hash_rc;
        goto restore;
    }
    log_hash(name, "after", after);
    pass = expected && rc != ESP_OK && cleanup == ESP_OK && !g.writable && !s_violations &&
           !g.unexpected_io && (media || (had_wl ? g.release_blocked == 1 : g.blocked > 0)) &&
           !g.erased && !g.written && s_erases == erases && s_writes == writes &&
           !memcmp(before, after, sizeof(before)) &&
           (!corrupt || memcmp(fixture.original, before, sizeof(before)));

restore:
    if (fixture.digest_ready) {
        esp_err_t restored = restore_fixture(p, &fixture);
        if (restored != ESP_OK) {
            cleanup = restored;
            pass = false;
        }
    }
    heap_caps_free(fixture.image);
    w1_log("W1 bdl case=%s stage=%s cleanup=%x release_blocked=%u injected=%d",
           name, g.stage, (unsigned)cleanup, g.release_blocked, g.injected);
    w1_log("W1 bdl case=%s rc=%x blocked=%u writes=%u erases=%u pass=%d",
           name, (unsigned)rc, g.blocked, g.written, g.erased, pass);
    return pass ? ESP_OK : ESP_FAIL;
}

static esp_err_t check_file(uint8_t *buf, uint8_t pattern)
{
    int fd = open(FILE_NAME, O_RDONLY);
    if (fd < 0) {
        return ESP_FAIL;
    }
    uint8_t extra;
    bool ok = read(fd, buf, SECTOR) == SECTOR && read(fd, &extra, 1) == 0;
    if (close(fd) != 0 || !ok) {
        return ESP_FAIL;
    }
    for (size_t i = 0; i < SECTOR; ++i) {
        if (buf[i] != pattern) {
            return ESP_ERR_INVALID_CRC;
        }
    }
    return ESP_OK;
}

static esp_err_t seed_file(uint8_t *buf, uint8_t pattern)
{
    int fd = open(FILE_NAME, O_WRONLY | O_CREAT, 0600);
    if (fd < 0) {
        return ESP_FAIL;
    }
    memset(buf, pattern, SECTOR);
    bool ok = write(fd, buf, SECTOR) == SECTOR && fsync(fd) == 0;
    if (close(fd) != 0 || !ok) {
        return ESP_FAIL;
    }
    return check_file(buf, pattern);
}

// Separate a bare diskio CTRL_SYNC from the cost of an actual dirty file
// commit. Both paths overwrite an allocated file of exactly one sector.
static esp_err_t measure(BYTE drive, bool bdl, uint8_t *buf, uint8_t first)
{
    if (drive >= FF_VOLUMES) {
        return ESP_ERR_INVALID_STATE;
    }
    int fd = open(FILE_NAME, O_RDWR);
    if (fd < 0) {
        return ESP_FAIL;
    }
    unsigned sync_e = 0, file_e = 0, sync_max = 0, file_max = 0, done = 0;
    const char *path = bdl ? "bdl" : "wl";
    for (unsigned i = 0; i < SAMPLES; ++i) {
        unsigned base = s_erases;
        int64_t start = esp_timer_get_time();
        if (disk_ioctl(drive, CTRL_SYNC, NULL) != RES_OK) {
            break;
        }
        unsigned us = (unsigned)(esp_timer_get_time() - start);
        unsigned e = s_erases - base;
        memset(buf, first + i, SECTOR);
        base = s_erases;
        start = esp_timer_get_time();
        if (lseek(fd, 0, SEEK_SET) != 0 || write(fd, buf, SECTOR) != SECTOR || fsync(fd) != 0) {
            break;
        }
        unsigned file_us = (unsigned)(esp_timer_get_time() - start);
        unsigned fe = s_erases - base;
        w1_log("W1 sync path=%s i=%u us=%u e=%u file_us=%u fe=%u", path, i, us, e, file_us, fe);
        if ((bdl ? e == 0 : e != 0) || !fe) {
            break;
        }
        ++done;
        sync_e += e;
        file_e += fe;
        if (us > sync_max) {
            sync_max = us;
        }
        if (file_us > file_max) {
            file_max = file_us;
        }
        vTaskDelay(1);
    }
    int closed = close(fd);
    w1_log("W1 sync_summary path=%s n=%u e=%u max_us=%u fe=%u file_max_us=%u",
           path, done, sync_e, sync_max, file_e, file_max);
    if (done != SAMPLES || closed != 0) {
        return ESP_FAIL;
    }
    return check_file(buf, first + SAMPLES - 1);
}

static esp_err_t blank_fixture(const esp_partition_t *p, uint32_t *page, bool reuse)
{
    for (size_t off = 0; off < SIZE; off += SECTOR) {
        TRY(esp_partition_read(p, off, page, SECTOR));
        for (size_t i = 0; i < SECTOR / sizeof(*page); ++i) {
            if (page[i] == UINT32_MAX) {
                continue;
            }
            // Only reclaim our own synthetic legacy fixture after its tests.
            if (!reuse) {
                return ESP_ERR_INVALID_STATE;
            }
            TRY(esp_partition_erase_range(p, off, SECTOR));
            break;
        }
    }
    return ESP_OK;
}

enum { OLD_FIRST = 0x10, BDL_FIRST = 0x40, NEW_SEED = 0xa5, NEW_CHANGED = 0x5a };

// These two builders alone may format, after proving scratch is blank.
// The path under test always uses format_if_mount_failed=false.
static esp_err_t build_legacy(uint8_t *buf)
{
    esp_vfs_fat_mount_config_t mkfs = s_mount;
    mkfs.format_if_mount_failed = true;
    wl_handle_t h = WL_INVALID_HANDLE;
    esp_err_t rc = esp_vfs_fat_spiflash_mount_rw_wl(MOUNT, LABEL, &mkfs, &h);
    if (rc != ESP_OK) {
        if (h != WL_INVALID_HANDLE) {
            ff_diskio_clear_pdrv_wl(h);
            wl_unmount(h);
        }
        w1_log("W1 bdl stage=legacy_mount rc=%x", (unsigned)rc);
        return rc;
    }
    rc = seed_file(buf, 0);
    if (rc == ESP_OK) {
        rc = measure(ff_diskio_get_pdrv_wl(h), false, buf, OLD_FIRST);
    }
    esp_err_t closed = esp_vfs_fat_spiflash_unmount_rw_wl(MOUNT, h);
    w1_log("W1 bdl stage=legacy_build rc=%x close=%x", (unsigned)rc, (unsigned)closed);
    return rc == ESP_OK ? closed : rc;
}

static esp_err_t build_fresh(const esp_partition_t *p, uint8_t *buf)
{
    esp_vfs_fat_mount_config_t mkfs = s_mount;
    mkfs.format_if_mount_failed = true;
    esp_blockdev_handle_t raw = NULL, wl = NULL;
    TRY(esp_partition_ptr_get_blockdev(p, &raw));
    const char *stage = "fresh_wl";
    esp_err_t rc = wl_get_blockdev(raw, &wl);
    if (rc == ESP_OK) {
        stage = "fresh_mount";
        rc = esp_vfs_fat_bdl_mount(MOUNT, wl, &mkfs);
        if (rc == ESP_OK) {
            stage = "fresh_seed";
            rc = seed_file(buf, NEW_SEED);
            if (esp_vfs_fat_bdl_unmount(MOUNT, wl) != ESP_OK) {
                stage = "fresh_unmount";
                rc = ESP_FAIL;
            }
        } else {
            ff_diskio_clear_pdrv_bdl(wl);
        }
        if (wl->ops->release(wl) != ESP_OK) {
            stage = "fresh_wl_release";
            rc = ESP_FAIL;
        }
    }
    if (raw->ops->release(raw) != ESP_OK) {
        stage = "fresh_raw_release";
        rc = ESP_FAIL;
    }
    w1_log("W1 bdl stage=%s rc=%x", stage, (unsigned)rc);
    return rc;
}

static esp_err_t round_trip(const esp_partition_t *p, uint8_t *buf, bool legacy)
{
    const char *volume = legacy ? "legacy" : "fresh";
    const uint8_t expected = legacy ? OLD_FIRST + SAMPLES - 1 : NEW_SEED;
    const uint8_t changed = legacy ? BDL_FIRST + SAMPLES - 1 : NEW_CHANGED;
    gate_t rw = {0};
    unsigned erases = s_erases, writes = s_writes;
    esp_err_t rc = probe_mount(&rw, p);
    if (rc == ESP_OK) {
        rw.stage = "verify_seed";
        rc = check_file(buf, expected);
    }
    if (rc == ESP_OK && !rw.blocked && !rw.read_error) {
        rw.stage = "write";
        rw.writable = true;
        rc = legacy ? measure(ff_diskio_get_pdrv_bdl(rw.wl), true, buf, BDL_FIRST)
                    : seed_file(buf, changed);
    }
    esp_err_t closed = probe_close(&rw);
    w1_log("W1 bdl vol=%s stage=%s rc=%x close=%x blocked=%u release_e=%u",
           volume, rw.stage, (unsigned)rc, (unsigned)closed, rw.blocked, rw.release_erased);
    if (closed != ESP_OK || rc != ESP_OK || !rw.writable || rw.blocked || !rw.release_erased ||
        !rw.erased || !rw.written || rw.erased != s_erases - erases ||
        rw.written != s_writes - writes) {
        w1_log("W1 bdl vol=%s proxy_e=%u hook_e=%u proxy_w=%u hook_w=%u read_err=%d",
               volume, rw.erased, s_erases - erases, rw.written, s_writes - writes, rw.read_error);
        return ESP_FAIL;
    }
    // Confirm a fresh WL + FAT instance sees the committed bytes. During this
    // read-only verification, WL release must be stopped by the proxy.
    gate_t ro = {0};
    rc = probe_mount(&ro, p);
    if (rc == ESP_OK) {
        ro.stage = "verify_changed";
        rc = check_file(buf, changed);
    }
    closed = probe_close(&ro);
    w1_log("W1 bdl vol=%s remount=%s rc=%x close=%x blocked=%u release_blocked=%u",
           volume, ro.stage, (unsigned)rc, (unsigned)closed, ro.blocked, ro.release_blocked);
    if (closed != ESP_OK || ro.read_error || ro.blocked != 1 || ro.release_blocked != 1 ||
        ro.erased || ro.written || rc != ESP_OK) {
        return ESP_FAIL;
    }
    w1_log("W1 bdl volume=%s pass=1", volume);
    return ESP_OK;
}

static esp_err_t run_cases(const esp_partition_t *p, uint32_t *page)
{
    static const struct {
        fault_t fault;
        const char *name;
    } cases[] = {
        {BAD_CFG, "config"}, {BAD_A, "state_a"}, {BAD_B, "state_b"}, {BOTH, "both"},
        {VERSION, "version"}, {FIRST_READ, "first_io"}, {FAT_READ, "fat_io"},
        {UNMOUNT, "unmount"}, {MUTATORS, "mutators"},
    };
    uint8_t *buf = (uint8_t *)page;
    TRY(blank_fixture(p, page, false));
    TRY(rejection(p, page, BLANK, "blank"));
    TRY(build_legacy(buf));
    TRY(round_trip(p, buf, true));
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        vTaskDelay(1);
        TRY(rejection(p, page, cases[i].fault, cases[i].name));
    }
    TRY(blank_fixture(p, page, true));
    TRY(blank_fixture(p, page, false));
    TRY(build_fresh(p, buf));
    return round_trip(p, buf, false);
}

esp_err_t w1_bdl_run(const esp_partition_t *scratch)
{
    unsigned erases = s_erases, writes = s_writes;
    esp_err_t rc = ESP_ERR_NOT_ALLOWED;
    // Match the legacy mount's exact lookup before invoking it with a label.
    if (!in_scratch(scratch, 0, SIZE) || esp_partition_verify(scratch) != scratch ||
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, LABEL) != scratch ||
        s_violations) {
        w1_log("W1 bdl stage=partition_guard rc=%x", (unsigned)rc);
    } else {
        uint32_t *page = heap_caps_malloc(SECTOR, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        rc = page ? run_cases(scratch, page) : ESP_ERR_NO_MEM;
        heap_caps_free(page);
    }
    if (s_violations) {
        rc = ESP_ERR_NOT_ALLOWED;
    }
    w1_log("W1 bdl result=%s rc=%x erases=%u writes=%u violations=%u",
           rc == ESP_OK ? "PASS" : "FAIL", (unsigned)rc, s_erases - erases,
           s_writes - writes, s_violations);
    return rc;
}

// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32) && !defined(ESP_PLATFORM) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "io.h"
#include "claw_paths.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(DATA_STORE_TEST) && defined(ESP_PLATFORM) && defined(FF_DEFINED)
#define DS_HOST_FATFS 1
#else
#include <dirent.h>
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <io.h>
#define DS_BINARY _O_BINARY
#define ds_sync _commit
#else
#define DS_BINARY 0
#define ds_sync fsync
#endif

#ifdef ESP_PLATFORM
#include "data_mount.h"
#include "diskio.h"
#include "esp_rom_crc.h"
#endif

static uint32_t extend_crc(uint32_t crc, const uint8_t *bytes, size_t size)
{
#ifdef ESP_PLATFORM
    return esp_rom_crc32_le(crc, bytes, (uint32_t)size);
#else
    crc = ~crc;
    while (size--) {
        crc ^= *bytes++;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
        }
    }
    return ~crc;
#endif
}

uint32_t ds_crc32(const void *data, size_t len)
{
    return extend_crc(0, data, len);
}

static data_status_t io_error(void)
{
    return errno == ENOSPC ? DATA_FULL : DATA_IO;
}

ds_type_t ds_type(const char *path)
{
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? DS_ABSENT : DS_BAD;
    }
    if (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) return DS_BAD;
    return attrs & FILE_ATTRIBUTE_DIRECTORY ? DS_DIRECTORY : DS_REGULAR;
#else
    struct stat st;
#ifdef ESP_PLATFORM
    int rc = stat(path, &st);  // No symbolic links on the target FAT volume.
#else
    int rc = lstat(path, &st);
#endif
    if (rc != 0) return errno == ENOENT ? DS_ABSENT : DS_BAD;
    return S_ISREG(st.st_mode) ? DS_REGULAR : S_ISDIR(st.st_mode) ? DS_DIRECTORY : DS_BAD;
#endif
}

data_status_t ds_path(const char *rel, char *path, bool create)
{
    const char *root = claw_paths_get(CLAW_PATH_DATA);
    if (!root || !*root || strlen(root) >= 32 ||
        claw_paths_join(CLAW_PATH_DATA, rel, path, DS_PATH_CAP) != ESP_OK) return DATA_INVALID;
    for (char *p = path + strlen(root) + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = 0;
        ds_type_t type = ds_type(path);
        if (type == DS_ABSENT) {
            if (!create) return DATA_NOT_FOUND;
#ifdef _WIN32
            if (_mkdir(path) != 0) return io_error();
#else
            if (mkdir(path, 0700) != 0) return io_error();
#endif
        } else if (type != DS_DIRECTORY) {
            return DATA_IO;
        }
        *p = '/';
    }
    return DATA_OK;
}

// An old installation may lack any of the catalog directories. An I/O
// failure while enumerating an existing one must not masquerade as EOF.
data_status_t ds_visit(const char *rel, ds_visitor_t visitor, void *ctx)
{
    char path[DS_PATH_CAP];
    data_status_t rc = DATA_OK;
    if (!*rel) {
        if (claw_paths_join(CLAW_PATH_DATA, "", path, sizeof(path) - 1) != ESP_OK) return DATA_IO;
        strcat(path, "/");
    } else {
        rc = ds_path(rel, path, false);
        if (rc == DATA_NOT_FOUND) return DATA_OK;
        if (rc != DATA_OK) return rc;
        ds_type_t type = ds_type(path);
        if (type == DS_ABSENT) return DATA_OK;
        if (type != DS_DIRECTORY) return DATA_IO;
    }
#ifdef DS_HOST_FATFS
    FF_DIR dir;
    FILINFO file;
    char dst[DS_PATH_CAP];
    if (f_opendir(&dir, fat_path(path, dst)) != FR_OK) return DATA_IO;
    while (rc == DATA_OK) {
        if (f_readdir(&dir, &file) != FR_OK) {
            rc = DATA_IO;
            break;
        }
        if (!*file.fname) break;
        rc = visitor(file.fname, ctx);
    }
    if (f_closedir(&dir) != FR_OK) rc = DATA_IO;
#else
    DIR *dir = opendir(path);
    if (!dir) return DATA_IO;
    while (rc == DATA_OK) {
        errno = 0;
        struct dirent *file = readdir(dir);
        if (!file) {
            if (errno) rc = DATA_IO;
            break;
        }
        rc = visitor(file->d_name, ctx);
    }
    if (closedir(dir) != 0) rc = DATA_IO;
#endif
    return rc;
}

// Detect an incomplete read or a value larger than the caller's buffer. An
// I/O failure must never be interpreted as an absent file during migration.
data_status_t ds_file_read(const char *path, void *buf, size_t cap, size_t *len)
{
    *len = 0;
    ds_type_t kind = ds_type(path);
    if (kind == DS_ABSENT) return DATA_NOT_FOUND;
    if (kind != DS_REGULAR) return DATA_IO;
    int fd = open(path, O_RDONLY | DS_BINARY);
    if (fd < 0) return DATA_IO;
    data_status_t rc = DATA_OK;
    uint8_t extra;
    size_t used = 0;
    for (;;) {
        size_t want = cap - used;
        if (want > 4096) want = 4096;
        int count = read(fd, want ? (uint8_t *)buf + used : &extra, want ? want : 1);
        if (count <= 0) {
            if (count < 0) rc = DATA_IO;
            break;
        }
        if (!want) {
            rc = DATA_LIMIT;
            break;
        }
        used += (size_t)count;
    }
    if (close(fd) != 0) rc = DATA_IO;
    if (rc == DATA_OK) *len = used;
    return rc;
}

data_status_t ds_file_sum(const char *path, ds_sum_t *sum, bool *exists)
{
    *sum = (ds_sum_t){0};
    *exists = false;
    ds_type_t kind = ds_type(path);
    if (kind == DS_ABSENT) return DATA_OK;
    if (kind != DS_REGULAR) return DATA_IO;
    int fd = open(path, O_RDONLY | DS_BINARY);
    if (fd < 0) return DATA_IO;
    data_status_t rc = DATA_OK;
    uint8_t part[512];
    for (;;) {
        int n = read(fd, part, sizeof(part));
        if (n <= 0) {
            if (n < 0) rc = DATA_IO;
            break;
        }
        if ((unsigned)n > DATA_FILE_MAX - sum->size) {
            rc = DATA_LIMIT;
            break;
        }
        sum->size += (unsigned)n;
        sum->crc = extend_crc(sum->crc, part, (unsigned)n);
    }
    if (close(fd) != 0) rc = DATA_IO;
    if (rc == DATA_OK) *exists = true;
    return rc;
}

// Only data, PREPARE and COMMIT have explicit syncs. FatFs f_rename and
// f_unlink synchronize directory/FAT metadata before returning success.
data_status_t ds_file_write(const char *path, const void *buf, size_t n, bool exclusive)
{
    int flags = O_WRONLY | DS_BINARY;
    if (exclusive) flags |= O_CREAT | O_EXCL;
    else if (ds_type(path) != DS_REGULAR) return DATA_IO;
    int fd = open(path, flags, 0600);
    if (fd < 0) return io_error();
    data_status_t rc = DATA_OK;
    size_t off = 0;
    while (off < n) {
        size_t chunk = n - off > 4096 ? 4096 : n - off;
        int count = write(fd, (const uint8_t *)buf + off, chunk);
        if (count <= 0) {
            rc = count ? io_error() : DATA_FULL;
            break;
        }
        off += (size_t)count;
        if (off < n && (rc = DS_CUT("data_chunk")) != DATA_OK) break;
    }
    if (rc == DATA_OK && ds_sync(fd) != 0) rc = io_error();
    if (close(fd) != 0 && rc == DATA_OK) rc = io_error();
    return rc;
}

data_status_t ds_move(const char *from, const char *to)
{
    // POSIX rename can replace an existing file. Hold the same invariant as
    // FatFs even on the host. The store is the sole writer.
    if (ds_type(to) != DS_ABSENT || ds_type(from) != DS_REGULAR) return DATA_IO;
    return rename(from, to) == 0 ? DATA_OK : io_error();
}

data_status_t ds_unlink(const char *path)
{
    if (ds_type(path) != DS_REGULAR) return DATA_IO;
    return unlink(path) == 0 ? DATA_OK : io_error();
}

static data_status_t install_slots(const char *const *legacy, const char *const *slots, unsigned missing)
{
    for (unsigned i = 0; i < 2; ++i) {
        bool create = missing & (1u << i);
        if (!legacy && !create) continue;
        char from[DS_PATH_CAP], to[DS_PATH_CAP];
        DS_TRY(ds_path(slots[i], to, true));
        if (create) {
            void *zero = ds_alloc(DS_JOURNAL_SIZE);
            if (!zero) return DATA_BUSY;
            data_status_t rc = ds_file_write(to, zero, DS_JOURNAL_SIZE, true);
            ds_free(zero, DS_JOURNAL_SIZE);
            DS_TRY(rc);
        } else {
            DS_TRY(ds_path(legacy[i], from, false));
            DS_TRY(ds_move(from, to));
        }
    }
    return DATA_OK;
}

#ifdef ESP_PLATFORM
// The S31 DATA volume is FAT12, with one sector per FAT and per cluster.
// Build the new directories with FatFs while both FATs and state/ are held
// in RAM. Only newly allocated clusters reach disk until publish_layout().
enum { PAGE = DS_JOURNAL_SIZE, FAT_BYTES = 1152 };
typedef struct {
    uint8_t fat[FAT_BYTES];
    char tag[8];
    uint32_t parent;
    uint8_t dir[PAGE - FAT_BYTES - 16];
    uint32_t crc;
} split_t;
_Static_assert(sizeof(split_t) == PAGE, "one DATA sector");

typedef struct {
    FATFS *fs;
    DWORD parent;
    uint8_t buf[PAGE];
    split_t split;
} layout_t;

static data_status_t directory(const char *name, FATFS **fs, DWORD *cl)
{
    int drive = data_mount_drive();
    if (drive < 0 || drive > 9) return DATA_IO;
    char path[24];
    snprintf(path, sizeof(path), "%d:/%s", drive, name);
    FF_DIR dir;
    FRESULT fr = f_opendir(&dir, path);
    if (fr != FR_OK) return fr == FR_NO_PATH || fr == FR_NO_FILE ? DATA_NOT_FOUND : DATA_IO;
    *fs = dir.obj.fs;
    *cl = dir.obj.sclust;
    if (f_closedir(&dir) != FR_OK || *cl < 2 || *cl >= (*fs)->n_fatent) return DATA_IO;
    return DATA_OK;
}

static data_status_t layout_open(layout_t *l)
{
    DS_TRY(directory("state", &l->fs, &l->parent));
    FATFS *fs = l->fs;
    if (fs->wflag || fs->fs_type != FS_FAT12 || fs->csize != 1 || fs->fsize != 1 ||
        fs->n_fats != 2 || fs->n_fatent * 3 > FAT_BYTES * 2) return ds_fault("journal_layout");
    return DATA_OK;
}

static data_status_t put_block(layout_t *l, DWORD sector, const void *src)
{
    FATFS *fs = l->fs;
    if (fs->wflag) return DATA_IO;
    fs->winsect = (LBA_t)-1;
    if (disk_write(fs->pdrv, src, sector, 1) != RES_OK ||
        disk_read(fs->pdrv, l->buf, sector, 1) != RES_OK ||
        memcmp(src, l->buf, PAGE)) return DATA_IO;
    return DATA_OK;
}

// FAT2 holds a complete valid FAT plus the small state/ after-image in
// otherwise zero padding. Until its CRC verifies FAT1 and state/ are old.
// Publish FAT1 and state/ before clearing the record. Replay is idempotent.
static data_status_t publish_layout(layout_t *l)
{
    FATFS *fs = l->fs;
    const split_t *s = &l->split;
    uint8_t *block = ds_alloc(PAGE);
    if (!block) return DATA_BUSY;
    memcpy(block, s->fat, FAT_BYTES);
    data_status_t rc = put_block(l, fs->fatbase, block);
    memset(block, 0, PAGE);
    memcpy(block, s->dir, sizeof(s->dir));
    if (rc == DATA_OK) rc = put_block(l, fs->database + l->parent - 2, block);
    memset(block, 0, PAGE);
    memcpy(block, s->fat, FAT_BYTES);
    if (rc == DATA_OK) rc = put_block(l, fs->fatbase + 1, block);
    ds_free(block, PAGE);
    return rc;
}

static data_status_t resume_layout(layout_t *l, bool *mirror)
{
    FATFS *fs = l->fs;
    split_t *s = &l->split;
    if (disk_read(fs->pdrv, (void *)s, fs->fatbase + 1, 1) != RES_OK) return DATA_IO;
    if (!memcmp(s->tag, "DS-SPLIT", 8) && s->crc == ds_crc32(s, PAGE - 4)) {
        if (s->parent != l->parent) return ds_fault("journal_layout");
        return publish_layout(l);
    }
    if (disk_read(fs->pdrv, l->buf, fs->fatbase, 1) != RES_OK) return DATA_IO;
    *mirror = memcmp(l->buf, s, PAGE) != 0;
    memcpy(s->fat, l->buf, FAT_BYTES);
    return DATA_OK;
}

// A complete directory-sector erase otherwise orphans the preallocated
// payload. Remember only the immutable 8.3 layout (dot, dotdot, file), never
// a journal generation. Consult it only after validating the surviving slot.
typedef struct {
    uint8_t entries[2][96];
    uint32_t fat_crc, crc;
} slot_map_t;

static unsigned cluster(const uint8_t *entry)
{
    return entry[26] | (entry[27] << 8);
}

static unsigned fat12(const uint8_t *fat, unsigned cl)
{
    unsigned off = cl + cl / 2;
    return ((fat[off] | (fat[off + 1] << 8)) >> (cl % 2 * 4)) & 0xfff;
}

// A torn directory can still match the short name, but point FatFs at an
// erased cluster number or length. Classify it before opening the file.
// Never treat a block read error as a missing directory.
static data_status_t map_dirs(layout_t *l, slot_map_t *map, const uint8_t *fat, unsigned *torn)
{
    DWORD cl[2] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        FATFS *fs;
        data_status_t rc = directory(i ? "state/s1" : "state/s0", &fs, &cl[i]);
        if (torn && rc == DATA_NOT_FOUND) continue;
        DS_TRY(rc);
        if (fs != l->fs || cl[i] == l->parent || (i && cl[i] == cl[0]) ||
            fat12(fat, cl[i]) < 0xff8) return ds_fault("journal_layout");
        uint8_t *e = map->entries[i];
        if (disk_read(fs->pdrv, l->buf, fs->database + cl[i] - 2, 1) != RES_OK) return DATA_IO;
        memcpy(e, l->buf, 96);
        unsigned file = cluster(e + 64);
        uint32_t size;
        memcpy(&size, e + 92, sizeof(size)); // Third 8.3 entry, little-endian on S31.
        if (cluster(e) != cl[i] || cluster(e + 32) != l->parent ||
            memcmp(e + 64, i ? "J1      BIN" : "J0      BIN", 11) ||
            e[75] != AM_ARC || size != PAGE ||
            file < 2 || file >= fs->n_fatent || l->buf[96] == 0xff) {
            if (!torn) return ds_fault("journal_layout");
            *torn |= 1u << i;
        }
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (!cl[i] || (torn && (*torn & (1u << i)))) continue;
        unsigned file = cluster(map->entries[i] + 64);
        if (file == cl[0] || file == cl[1] || file == l->parent || fat12(fat, file) < 0xff8 ||
            file == cluster(map->entries[1 - i] + 64))
            return ds_fault("journal_layout");
    }
    return DATA_OK;
}

static data_status_t read_map(const char *path, slot_map_t *map)
{
    size_t n;
    DS_TRY(ds_file_read(path, map, sizeof(*map), &n));
    if (n != sizeof(*map) || map->crc != ds_crc32(map, offsetof(slot_map_t, crc)))
        return ds_fault("journal_layout");
    return DATA_OK;
}

static data_status_t repair_dir(layout_t *l, const slot_map_t *map, unsigned missing)
{
    const uint8_t *e = map->entries[missing == 1 ? 0 : 1];
    DWORD base = l->fs->database - 2;
    // Do not expose an uncommitted, previously unreachable page on a
    // second reset. record() reconstructs it from the verified survivor.
    memset(&l->split, 0, PAGE);
    DS_TRY(put_block(l, base + cluster(e + 64), &l->split));
    memcpy(&l->split, e, 96);
    return put_block(l, base + cluster(e), &l->split);
}

static data_status_t save_map(layout_t *l, const char *path, bool replace, const uint8_t *fat)
{
    slot_map_t map = {0};
    DS_TRY(map_dirs(l, &map, fat, NULL));
    char temp[DS_PATH_CAP];
    DS_TRY(ds_path("state/slots.tmp", temp, false));
    DS_TRY(ds_file_write(replace ? temp : path, &map, sizeof(map), true));
    if (replace) {
        DS_TRY(ds_unlink(path));
        DS_TRY(ds_move(temp, path));
    }
    // Seal the final allocation, including this file. If power fails during
    // the last FAT2 erase, only this exact FAT1 may repair the mirror.
    map.fat_crc = ds_crc32(fat, PAGE);
    map.crc = ds_crc32(&map, offsetof(slot_map_t, crc));
    return ds_file_write(path, &map, sizeof(map), false);
}

static data_status_t build_layout(layout_t *l, const char *const *legacy, const char *const *slots,
                                  unsigned missing, uint8_t *pages)
{
    FATFS *fs = l->fs;
    DWORD parent = fs->database + l->parent - 2;
    char path[DS_PATH_CAP];
    DS_TRY(ds_path("state/slots.bin", path, false));
    if (disk_read(fs->pdrv, pages, fs->fatbase, 1) != RES_OK ||
        disk_read(fs->pdrv, pages + 2 * PAGE, parent, 1) != RES_OK) return DATA_IO;
    if (fat12(pages, l->parent) < 0xff8 || fat12(pages, 1) != 0xfff)
        return ds_fault("journal_fat");
    bool replace = ds_type(path) == DS_REGULAR;
    if (replace) {
        if (legacy || missing == 3) return ds_fault("journal_ambiguous");
        slot_map_t map;
        DS_TRY(read_map(path, &map));
        if (!missing) {
            if (map.fat_crc != ds_crc32(pages, PAGE)) return ds_fault("journal_fat");
            return put_block(l, fs->fatbase + 1, pages);
        }
        char dir[DS_PATH_CAP];
        DS_TRY(ds_path(missing == 1 ? "state/s0" : "state/s1", dir, false));
        if (ds_type(dir) == DS_DIRECTORY) {
            const uint8_t *e = map.entries[missing == 1 ? 0 : 1];
            unsigned file = cluster(e + 64);
            FATFS *owner;
            DWORD cl;
            DS_TRY(directory(missing == 1 ? "state/s0" : "state/s1", &owner, &cl));
            if (owner != fs || cl != cluster(e) || file < 2 || file >= fs->n_fatent)
                return ds_fault("journal_layout");
            if (disk_read(fs->pdrv, l->buf, fs->database + cl - 2, 1) != RES_OK) return DATA_IO;
            // After a real unlink FatFs may have reused the old cluster.
            // Recreate a deleted entry through FatFs, never via the saved address.
            if (l->buf[64] != 0xe5 && (l->buf[0] != '.' || l->buf[64])) {
                if (fat12(pages, file) < 0xff8) return ds_fault("journal_fat");
                return repair_dir(l, &map, missing);
            }
        }
    }
    memcpy(pages + PAGE, pages, PAGE);
    data_mount_stage(fs->fatbase, parent, pages);
    data_status_t rc = install_slots(legacy, slots, missing);
    if (rc == DATA_OK) rc = save_map(l, path, replace, pages);
    data_mount_stage(0, 0, NULL);
    fs->wflag = 0;
    fs->winsect = (LBA_t)-1;
    if (rc != DATA_OK) return rc;
    split_t *s = &l->split;
    if (memcmp(pages, pages + PAGE, PAGE)) return ds_fault("journal_fat");
    for (size_t i = FAT_BYTES; i < PAGE; ++i) if (pages[i]) return ds_fault("journal_fat");
    for (size_t i = sizeof(s->dir); i < PAGE; ++i)
        if (pages[2 * PAGE + i]) return ds_fault("journal_layout");
    memcpy(s->fat, pages, FAT_BYTES);
    memcpy(s->tag, "DS-SPLIT", 8);
    s->parent = l->parent;
    memcpy(s->dir, pages + 2 * PAGE, sizeof(s->dir));
    s->crc = ds_crc32(s, PAGE - 4);
    DS_TRY(put_block(l, fs->fatbase + 1, s));
    return publish_layout(l);
}
#endif

data_status_t ds_slot_resume(bool *mirror, unsigned *torn)
{
    *mirror = false;
    *torn = 0;
#ifdef ESP_PLATFORM
    layout_t *l = ds_alloc(sizeof(*l));
    if (!l) return DATA_BUSY;
    data_status_t rc = layout_open(l);
    if (rc == DATA_OK) rc = resume_layout(l, mirror);
    slot_map_t current = {0};
    if (rc == DATA_OK) rc = map_dirs(l, &current, l->split.fat, torn);
    ds_free(l, sizeof(*l));
    return rc;
#else
    return DATA_OK;
#endif
}

data_status_t ds_slot_provision(const char *const *legacy, const char *const *slots, unsigned missing)
{
#ifdef ESP_PLATFORM
    layout_t *l = ds_alloc(sizeof(*l));
    uint8_t *pages = ds_alloc(3 * PAGE);
    data_status_t rc = l && pages ? layout_open(l) : DATA_BUSY;
    if (rc == DATA_OK) rc = build_layout(l, legacy, slots, missing, pages);
    ds_free(pages, 3 * PAGE);
    ds_free(l, sizeof(*l));
    return rc;
#else
    return install_slots(legacy, slots, missing);
#endif
}

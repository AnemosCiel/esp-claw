// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32) && !defined(ESP_PLATFORM) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "io.h"
#include "claw_paths.h"

#include <errno.h>
#include <fcntl.h>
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

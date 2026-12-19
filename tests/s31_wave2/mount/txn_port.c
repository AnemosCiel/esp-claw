// SPDX-License-Identifier: Apache-2.0
// Only the POSIX calls made by txn/io.c. Keep the target's path/stat branch,
// all transaction decisions, FatFs buffering, sync and disk I/O intact.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "ff.h"
#include "txn/io.h"
#include "claw_paths.h"

static FIL file;
static bool opened;
static unsigned syncs;

unsigned txn_syncs(void)
{
    assert(!opened);
    return syncs;
}

static const char *fat_path(const char *path, char *dst)
{
    const char *root = claw_paths_get(CLAW_PATH_DATA);
    assert(root && !strcmp(root, "/lua_data"));
    assert(!strncmp(path, root, strlen(root)) && path[strlen(root)] == '/');
    int n = snprintf(dst, DS_PATH_CAP, "0:%s", path + strlen(root));
    assert(n > 0 && n < DS_PATH_CAP);
    return dst;
}

static int result(FRESULT rc)
{
    if (rc == FR_OK) return 0;
    errno = (rc == FR_NO_FILE || rc == FR_NO_PATH) ? ENOENT : rc == FR_EXIST ? EEXIST : EIO;
    return -1;
}

struct fat_stat { int st_mode; };

static int fat_stat(const char *path, struct fat_stat *out)
{
    char dst[DS_PATH_CAP];
    FILINFO info;
    if (result(f_stat(fat_path(path, dst), &info))) return -1;
    out->st_mode = (info.fattrib & AM_DIR) ? S_IFDIR : S_IFREG;
    return 0;
}

static int fat_open(const char *path, int flags, ...)
{
    char dst[DS_PATH_CAP];
    // The sole store owner serializes these calls and closes each file
    // before inspecting the next one.
    assert(!opened);
    assert(flags == O_RDONLY || flags == O_WRONLY || flags == (O_WRONLY | O_CREAT | O_EXCL));
    BYTE mode = flags == O_RDONLY ? FA_READ : FA_WRITE;
    if (flags & O_EXCL) mode |= FA_CREATE_NEW;
    memset(&file, 0, sizeof(file));
    if (result(f_open(&file, fat_path(path, dst), mode))) return -1;
    opened = true;
    return 3;
}

static int fat_read(int fd, void *buf, size_t count)
{
    assert(opened && fd == 3 && count <= 4096);
    UINT n;
    return result(f_read(&file, buf, count, &n)) ? -1 : (int)n;
}

static int fat_write(int fd, const void *buf, size_t count)
{
    assert(opened && fd == 3 && count <= 4096);
    UINT n;
    return result(f_write(&file, buf, count, &n)) ? -1 : (int)n;
}

static int fat_sync(int fd)
{
    assert(opened && fd == 3);
    ++syncs;
    return result(f_sync(&file));
}

static int fat_close(int fd)
{
    assert(opened && fd == 3);
    opened = false;
    return result(f_close(&file));
}

static int fat_mkdir(const char *path, int mode)
{
    assert(mode == 0700);
    char dst[DS_PATH_CAP];
    return result(f_mkdir(fat_path(path, dst)));
}

static int fat_unlink(const char *path)
{
    char dst[DS_PATH_CAP];
    return result(f_unlink(fat_path(path, dst)));
}

static int fat_rename(const char *from, const char *to)
{
    char a[DS_PATH_CAP], b[DS_PATH_CAP];
    return result(f_rename(fat_path(from, a), fat_path(to, b)));
}

#undef _WIN32
#define ESP_PLATFORM 1
#undef stat
#define stat fat_stat
#define open fat_open
#define read fat_read
#define write fat_write
#define fsync fat_sync
#define close fat_close
#define mkdir fat_mkdir
#define unlink fat_unlink
#define rename fat_rename
#include "txn/io.c"

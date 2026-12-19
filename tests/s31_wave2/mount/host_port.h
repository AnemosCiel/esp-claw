// SPDX-License-Identifier: Apache-2.0
// Single-threaded host port for the unmodified ESP-IDF 6.1.1 sources in run.py.
#pragma once

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CONFIG_IDF_TARGET_LINUX 1
#define CONFIG_WL_SECTOR_SIZE 4096
#define CONFIG_FATFS_CODEPAGE 437
#define CONFIG_FATFS_VOLUME_COUNT 3
#define CONFIG_FATFS_LFN_HEAP 1
#define CONFIG_FATFS_MAX_LFN 255
#define CONFIG_FATFS_FS_LOCK 0
#define CONFIG_FATFS_TIMEOUT_MS 10000
#define CONFIG_FATFS_PER_FILE_CACHE 1
#define CONFIG_FATFS_USE_DYN_BUFFERS 1
#define portTICK_PERIOD_MS 1
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define MAX(a,b) ((a) > (b) ? (a) : (b))
#define unlikely(x) (x)
#define ESP_LOGE(...)
#define ESP_LOGD(...)
#define ESP_LOGI(...)
#define ESP_LOGW(...)
#define ESP_LOGV(...)
#define ESP_RETURN_ON_FALSE(c, e, ...) do { if (!(c)) return (e); } while (0)
#define ESP_GOTO_ON_ERROR(expr, label, ...) do { ret = (expr); if (ret) goto label; } while (0)
#define ESP_GOTO_ON_FALSE(c, e, label, ...) do { if (!(c)) { ret = (e); goto label; } } while (0)

typedef int _lock_t;
#define _lock_init(x) ((void)(x))
#define _lock_close(x) ((void)(x))
#define _lock_acquire(x) ((void)(x))
#define _lock_release(x) ((void)(x))

typedef int esp_err_t;
enum {
    ESP_OK = 0, ESP_FAIL = -1, ESP_ERR_NO_MEM = 0x101, ESP_ERR_INVALID_ARG,
    ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_SIZE, ESP_ERR_NOT_FOUND, ESP_ERR_NOT_SUPPORTED,
    ESP_ERR_INVALID_CRC, ESP_ERR_NOT_ALLOWED,
};

#include "esp_blockdev.h"
#if defined(_WIN32) && !defined(__cplusplus)
// Use the same C99 disk types as the target instead of FatFs's Win32 ABI.
#pragma push_macro("_WIN32")
#undef _WIN32
#include "ff.h"
#pragma pop_macro("_WIN32")
#define localtime_r(t, out) localtime_s(out, t)
#endif

#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    void *flash_chip;
    size_t address, size, erase_size;
    bool readonly, encrypted;
} esp_partition_t;
enum { ESP_PARTITION_TYPE_DATA = 1, ESP_PARTITION_SUBTYPE_DATA_FAT = 0x81 };
extern void *esp_flash_default_chip;
const esp_partition_t *esp_partition_find_first(int, int, const char *);
esp_err_t esp_partition_ptr_get_blockdev(const esp_partition_t *, esp_blockdev_handle_t *);
esp_err_t esp_partition_read(const esp_partition_t *, size_t, void *, size_t);
esp_err_t esp_partition_write(const esp_partition_t *, size_t, const void *, size_t);
esp_err_t esp_partition_erase_range(const esp_partition_t *, size_t, size_t);
uint32_t esp_rom_crc32_le(uint32_t, const uint8_t *, uint32_t);
static inline uint32_t esp_random(void) { return 0xaabcd234; }
#ifdef __cplusplus
}
#endif

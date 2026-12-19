// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "wear_levelling.h"
#include "ff.h"

typedef struct {
    bool format_if_mount_failed, use_one_fat;
    size_t max_files, allocation_unit_size;
} esp_vfs_fat_mount_config_t;

typedef struct {
    const char *base_path, *fat_drive;
    size_t max_files;
} esp_vfs_fat_conf_t;

typedef unsigned vfs_fat_x_ctx_flags_t;
enum { FORMATTED_DURING_LAST_MOUNT = 1 };
esp_err_t esp_vfs_fat_bdl_mount(const char *, esp_blockdev_handle_t, const esp_vfs_fat_mount_config_t *);
esp_err_t esp_vfs_fat_bdl_unmount(const char *, esp_blockdev_handle_t);
esp_err_t esp_vfs_fat_register(const esp_vfs_fat_conf_t *, FATFS **);
esp_err_t esp_vfs_fat_unregister_path(const char *);
esp_err_t esp_vfs_set_readonly_flag(const char *);

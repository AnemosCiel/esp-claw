// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Private to the single DATA owner. Serialize open/close with all DATA users.
// Open publishes CLAW_PATH_DATA only after probing. Close requires no live
// files or directories. A previously published path alone never implies health.
esp_err_t data_mount_open(void);
esp_err_t data_mount_close(void);
bool data_mount_ready(void);
int data_mount_drive(void); // FatFs drive of the mounted DATA volume, or -1.
// During journal migration only, defer both FAT copies and the parent
// directory to three caller-owned sectors. NULL restores write-through.
void data_mount_stage(uint32_t fat, uint32_t parent, uint8_t *pages);
const char *data_mount_reason(void);  // Static diagnostic, no path or content.

#ifdef __cplusplus
}
#endif

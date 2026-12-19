// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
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
const char *data_mount_reason(void);  // Static diagnostic, no path or content.

#ifdef __cplusplus
}
#endif

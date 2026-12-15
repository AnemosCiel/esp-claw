/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stddef.h>
#include "esp_err.h"

typedef int nvs_handle_t;
enum { NVS_READONLY, NVS_READWRITE };

esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *out);
esp_err_t nvs_get_blob(nvs_handle_t handle, const char *name, void *out, size_t *size);
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *name, const void *data, size_t size);
esp_err_t nvs_commit(nvs_handle_t handle);
void nvs_close(nvs_handle_t handle);

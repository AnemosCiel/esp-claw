/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stddef.h>

typedef int esp_err_t;
typedef unsigned nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
enum {
    ESP_OK, ESP_FAIL, ESP_ERR_NVS_NOT_FOUND, ESP_ERR_NVS_INVALID_LENGTH, ESP_ERR_NVS_TYPE_MISMATCH
};

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out);
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *dst, size_t *size);
esp_err_t nvs_get_used_entry_count(nvs_handle_t h, size_t *used);
void nvs_close(nvs_handle_t h);

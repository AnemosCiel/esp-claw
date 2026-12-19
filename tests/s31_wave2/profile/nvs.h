/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "../../qwen_realtime/profile_mocks/nvs.h"

/* Only the generic backend is allowed to link the write API. */
typedef struct { size_t available_entries; } nvs_stats_t;
esp_err_t nvs_get_stats(const char *partition, nvs_stats_t *stats);
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *src, size_t size);
esp_err_t nvs_commit(nvs_handle_t h);

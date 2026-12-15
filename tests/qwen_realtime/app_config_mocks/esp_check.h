/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stddef.h>
#include "esp_err.h"
#define ESP_RETURN_ON_ERROR(call, tag, ...) do { \
    (void)(tag); \
    esp_err_t result_ = (call); \
    if (result_ != ESP_OK) return result_; \
} while (0)
#define strlcpy host_strlcpy
size_t host_strlcpy(char *dest, const char *src, size_t limit);

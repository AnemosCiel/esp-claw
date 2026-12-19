// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"
#include <string.h>

#define ESP_RETURN_ON_FALSE(cond, code, tag, ...) do { (void)(tag); if (!(cond)) return (code); } while (0)
static inline size_t host_copy(char *dst, const char *src, size_t capacity)
{
    size_t n = strlen(src);
    if (capacity) {
        size_t count = n < capacity ? n : capacity - 1;
        memcpy(dst, src, count);
        dst[count] = 0;
    }
    return n;
}
#define strlcpy host_copy

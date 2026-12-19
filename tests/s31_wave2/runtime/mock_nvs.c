// SPDX-License-Identifier: Apache-2.0
// The mounted fixture already has a migration marker. With no DATA volume
// profile access must fail closed, without looking up legacy personal data.
#include "nvs.h"
#include <stdlib.h>

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out)
{
    (void)name; (void)mode; (void)out;
    abort();
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *dst, size_t *size)
{
    (void)h; (void)key; (void)dst; (void)size;
    abort();
}

esp_err_t nvs_get_used_entry_count(nvs_handle_t h, size_t *used)
{
    (void)h; (void)used;
    abort();
}

void nvs_close(nvs_handle_t h) { (void)h; abort(); }

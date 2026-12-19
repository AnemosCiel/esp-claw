// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "esp_err.h"
#include <stdint.h>
#include <string.h>
static inline esp_err_t esp_efuse_mac_get_default(uint8_t *mac)
{
    memset(mac, 0, 6);
    return ESP_OK;
}

/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

typedef enum { WIFI_AUTH_OPEN, WIFI_AUTH_WPA2_PSK } wifi_auth_mode_t;
typedef struct {
    char ssid[33];
    int8_t rssi;
    uint8_t primary;
    wifi_auth_mode_t authmode;
} wifi_manager_scan_record_t;

esp_err_t wifi_manager_scan_aps(wifi_manager_scan_record_t *records, uint16_t max_records, uint16_t *out_count);

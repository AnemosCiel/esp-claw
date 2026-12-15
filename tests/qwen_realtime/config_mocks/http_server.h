/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "esp_err.h"

typedef struct {
    char wifi_ssid[320];
    char wifi_password[320];
    char llm_api_key[320];
} app_config_t;

esp_err_t app_config_validate_wifi(const app_config_t *config, const char **message);
typedef struct {
    esp_err_t (*load_config)(app_config_t *config);
    esp_err_t (*save_config)(const app_config_t *config);
} http_server_services_t;

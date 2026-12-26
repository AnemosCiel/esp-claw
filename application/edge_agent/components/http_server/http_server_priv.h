/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "http_server.h"

#define HTTP_SERVER_CTRL_PORT         32769
#define HTTP_SERVER_SCRATCH_SIZE      4096
typedef struct {
    bool storage_readonly;
    httpd_handle_t server;
    bool http_ready;
    char boot_id[17];
    http_server_services_t services;
} http_server_ctx_t;

http_server_ctx_t *http_server_ctx(void);

esp_err_t http_server_send_embedded_file(httpd_req_t *req,
                                         const uint8_t *start,
                                         const uint8_t *end,
                                         const char *content_type);
void http_server_json_add_string(cJSON *root, const char *key, const char *value);
esp_err_t http_server_send_json_response(httpd_req_t *req, cJSON *root);
esp_err_t http_server_register_assets_routes(httpd_handle_t server);
esp_err_t http_server_register_status_routes(httpd_handle_t server);
bool http_server_config_try_lock(void);
void http_server_config_unlock(void);
cJSON *http_server_receive_json(httpd_req_t *req, size_t max_size, unsigned max_depth, bool integers);
#define HTTP_SERVER_TLS_CLIENTS 5
esp_err_t http_server_register_cli_routes(httpd_handle_t server);
void http_server_cli_stop(void);
esp_err_t http_server_register_skill_routes(httpd_handle_t server);
esp_err_t http_server_register_qwen_routes(httpd_handle_t server);
esp_err_t http_server_qwen_tls_start(void);
esp_err_t http_server_qwen_tls_stop(void);
bool http_server_qwen_tls_ready(void);
esp_err_t http_server_captive_404_handler(httpd_req_t *req, httpd_err_code_t error);

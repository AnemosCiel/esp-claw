/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"
#include "esp_random.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

static const char *TAG = "http_server";

static http_server_ctx_t s_ctx;

http_server_ctx_t *http_server_ctx(void)
{
    return &s_ctx;
}

esp_err_t http_server_captive_404_handler(httpd_req_t *req, httpd_err_code_t error)
{
    http_server_wifi_status_t status = {0};
    esp_err_t err = s_ctx.services.get_wifi_status ? s_ctx.services.get_wifi_status(&status) : ESP_ERR_INVALID_STATE;
    if (err != ESP_OK || !status.ap_active) {
        return httpd_resp_send_err(req, error, NULL);
    }

    const char *ap_ip = (status.ap_ip && status.ap_ip[0]) ? status.ap_ip : "192.168.4.1";
    char location[40];
    snprintf(location, sizeof(location), "http://%s/", ap_ip);

    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", location);
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_send(req, NULL, 0);
}

esp_err_t http_server_init(const http_server_config_t *config)
{
    // A failed stop retains the handle and services for a later cleanup.
    if (s_ctx.server) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!config || !config->services.get_wifi_status) {
        return ESP_ERR_INVALID_ARG;
    }
#if CONFIG_QWEN_REALTIME_ONLY
    if (config->readonly_reason) {
        // Do not retain any read/write service or caller-provided diagnostic text.
        s_ctx = (http_server_ctx_t){
            .storage_readonly = true,
            .services.get_wifi_status = config->services.get_wifi_status,
        };
    } else {
        if (!config->services.load_config || !config->services.save_config || !config->services.restart_device) {
            return ESP_ERR_INVALID_ARG;
        }
        s_ctx = (http_server_ctx_t){.services = config->services};
    }
#else
    if (!config->storage_base_path || config->storage_base_path[0] != '/' ||
        !config->services.load_config || !config->services.save_config) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(&s_ctx, 0, sizeof(s_ctx));
    strlcpy(s_ctx.storage_base_path, config->storage_base_path, sizeof(s_ctx.storage_base_path));
    s_ctx.services = config->services;
#endif
    // Identify this server lifetime without persisting state in NVS.
    snprintf(s_ctx.boot_id, sizeof(s_ctx.boot_id), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    return ESP_OK;
}

#if !CONFIG_QWEN_REALTIME_ONLY
static void http_server_close_fn(httpd_handle_t hd, int sockfd)
{
    (void)hd;
    http_server_webim_ws_fd_remove(sockfd);
    close(sockfd);
}
#endif

static esp_err_t register_http_routes(void)
{
    ESP_RETURN_ON_ERROR(http_server_register_assets_routes(s_ctx.server), TAG, "Failed to register assets routes");
    ESP_RETURN_ON_ERROR(http_server_register_status_routes(s_ctx.server), TAG, "Failed to register status routes");
#if !CONFIG_QWEN_REALTIME_ONLY
    ESP_RETURN_ON_ERROR(http_server_register_capabilities_routes(s_ctx.server), TAG, "Failed to register capability routes");
    ESP_RETURN_ON_ERROR(http_server_register_lua_modules_routes(s_ctx.server), TAG, "Failed to register Lua module routes");
    ESP_RETURN_ON_ERROR(http_server_register_config_routes(s_ctx.server), TAG, "Failed to register config routes");
    ESP_RETURN_ON_ERROR(http_server_register_files_routes(s_ctx.server), TAG, "Failed to register files routes");
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP_SERVER
    ESP_RETURN_ON_ERROR(http_server_register_lua_app_routes(s_ctx.server), TAG, "Failed to register Lua app routes");
#endif
    ESP_RETURN_ON_ERROR(http_server_register_wechat_routes(s_ctx.server), TAG, "Failed to register WeChat routes");
    ESP_RETURN_ON_ERROR(http_server_register_webim_routes(s_ctx.server), TAG, "Failed to register Web IM routes");
    ESP_RETURN_ON_ERROR(http_server_register_webim_session_routes(s_ctx.server), TAG, "Failed to register session routes");
#endif
    ESP_RETURN_ON_ERROR(httpd_register_err_handler(s_ctx.server, HTTPD_404_NOT_FOUND, http_server_captive_404_handler),
                        TAG, "Failed to register captive 404 handler");
    return ESP_OK;
}

esp_err_t http_server_start(void)
{
    if (s_ctx.server) {
        return s_ctx.http_ready ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    if (!s_ctx.services.get_wifi_status) {
        return ESP_ERR_INVALID_STATE;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.ctrl_port = HTTP_SERVER_CTRL_PORT;
#if CONFIG_QWEN_REALTIME_ONLY
    // HTTP is read-only: the three assets and device status. Writes use TLS.
    config.max_uri_handlers = 4;
    config.stack_size = 5120;
    config.max_open_sockets = 4;
#else
    config.max_uri_handlers = 48;
    config.stack_size = 8192;
    config.max_open_sockets = 12;
#endif
    config.lru_purge_enable = true;

    uint32_t task_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    // The dedicated HTTP task only serves assets and live status. Keep the
    // NVS-writing HTTPS task (and the generic Qwen HTTP portal) internal.
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM && (!CONFIG_QWEN_REALTIME || CONFIG_QWEN_REALTIME_ONLY)
    if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >= config.stack_size) {
        task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    }
#endif
    config.task_caps = task_caps;

#if !CONFIG_QWEN_REALTIME_ONLY
    config.close_fn = http_server_close_fn;
    config.uri_match_fn = httpd_uri_match_wildcard;
#endif

    ESP_RETURN_ON_ERROR(httpd_start(&s_ctx.server, &config), TAG, "Failed to start HTTP server");
    esp_err_t err = register_http_routes();
    if (err != ESP_OK) {
        ESP_RETURN_ON_ERROR(http_server_stop(), TAG, "Failed to unwind HTTP startup");
        return err;
    }
    s_ctx.http_ready = true;
#if CONFIG_QWEN_REALTIME
#if CONFIG_QWEN_REALTIME_ONLY
    if (s_ctx.storage_readonly) {
        // TLS identity creation would touch NVS. Keep recovery entirely read-only.
        return ESP_OK;
    }
#endif
    // Start HTTPS after the status portal is fully operational.
    if (http_server_qwen_tls_start() != ESP_OK) {
        ESP_LOGE(TAG, "HTTPS unavailable. Qwen settings disabled. HTTP status remains available");
    }
#endif

    return ESP_OK;
}

esp_err_t http_server_stop(void)
{
    s_ctx.http_ready = false;
#if CONFIG_QWEN_REALTIME
    // Both servers use s_ctx.services. Join TLS first and retain its handle
    // on failure so a subsequent stop can safely retry.
    ESP_RETURN_ON_ERROR(http_server_qwen_tls_stop(), TAG, "Failed to stop Qwen HTTPS");
#endif
    if (!s_ctx.server) {
        return ESP_OK;
    }

#if !CONFIG_QWEN_REALTIME_ONLY
    http_server_webim_stop();
#endif
    esp_err_t err = httpd_stop(s_ctx.server);
    if (err == ESP_OK) {
        s_ctx.server = NULL;
    }
    return err;
}

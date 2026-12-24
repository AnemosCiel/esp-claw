/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"
#if CONFIG_QWEN_REALTIME
#include "qwen_realtime.h"
#endif

#if CONFIG_QWEN_REALTIME_ONLY
#include "esp_heap_caps.h"

static bool add_heap(cJSON *memory, const char *name, uint32_t caps)
{
    multi_heap_info_t stats = {0};
    heap_caps_get_info(&stats, caps);
    cJSON *heap = cJSON_AddObjectToObject(memory, name);
    return heap && cJSON_AddNumberToObject(heap, "total", heap_caps_get_total_size(caps)) &&
           cJSON_AddNumberToObject(heap, "free", stats.total_free_bytes) &&
           cJSON_AddNumberToObject(heap, "min_free", stats.minimum_free_bytes) &&
           cJSON_AddNumberToObject(heap, "largest", stats.largest_free_block);
}
#endif

static esp_err_t status_handler(httpd_req_t *req)
{
    http_server_ctx_t *ctx = http_server_ctx();
    http_server_wifi_status_t status = {0};
    esp_err_t err = ctx->services.get_wifi_status(&status);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to read Wi-Fi status");
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    http_server_json_add_string(root, "boot_id", ctx->boot_id);
    cJSON_AddBoolToObject(root, "wifi_connected", status.wifi_connected);
    http_server_json_add_string(root, "ip", status.ip);
#if CONFIG_QWEN_REALTIME_ONLY
    if (!ctx->storage_readonly && httpd_get_global_transport_ctx(req->handle)) {
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        qr_settings_status_t running;
        qr_service_settings(NULL, &running);
        if (!cJSON_AddStringToObject(root, "qwen_voice", running.voice) ||
            !cJSON_AddStringToObject(root, "qwen_custom_voice", running.custom_voice)) {
            cJSON_Delete(root);
            return httpd_resp_send_500(req);
        }
#endif
        cJSON *memory = cJSON_AddObjectToObject(root, "memory");
        if (!memory || !add_heap(memory, "internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) ||
            !add_heap(memory, "psram", MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) {
            cJSON_Delete(root);
            return httpd_resp_send_500(req);
        }
    }
#else
    http_server_json_add_string(root, "storage_base_path", ctx->storage_base_path);
#endif
    cJSON_AddBoolToObject(root, "ap_active", status.ap_active);
    http_server_json_add_string(root, "ap_ssid", status.ap_ssid);
    http_server_json_add_string(root, "ap_ip", status.ap_ip);
    http_server_json_add_string(root, "wifi_mode", status.wifi_mode);
#if CONFIG_QWEN_REALTIME
#if CONFIG_QWEN_REALTIME_ONLY
    if (ctx->storage_readonly) {
        cJSON_AddBoolToObject(root, "qwen_https", false);
        http_server_json_add_string(root, "readonly_reason", "storage");
        return http_server_send_json_response(req, root);
    }
#endif
    cJSON_AddBoolToObject(root, "qwen_https", http_server_qwen_tls_ready());
    char state[24], reason[128];
    const char *model = qr_status_get(state, sizeof(state), reason, sizeof(reason));
    http_server_json_add_string(root, "qwen_state", state);
    http_server_json_add_string(root, "qwen_reason", reason);
    if (httpd_get_global_transport_ctx(req->handle) &&
        (!cJSON_AddStringToObject(root, "qwen_model", model) ||
         !cJSON_AddBoolToObject(root, "qwen_wifi_modes", true))) {
        cJSON_Delete(root);
        return httpd_resp_send_500(req);
    }
#endif
    return http_server_send_json_response(req, root);
}

static esp_err_t restart_handler(httpd_req_t *req)
{
    http_server_ctx_t *ctx = http_server_ctx();
    esp_err_t err = ctx->services.restart_device ? ctx->services.restart_device() : ESP_ERR_NOT_SUPPORTED;
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to restart device");
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddBoolToObject(root, "ok", true);
    http_server_json_add_string(root, "message", "device restart scheduled");
    return http_server_send_json_response(req, root);
}

esp_err_t http_server_register_status_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        { .uri = "/api/status", .method = HTTP_GET, .handler = status_handler },
        { .uri = "/api/restart", .method = HTTP_POST, .handler = restart_handler },
    };

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); i++) {
#if CONFIG_QWEN_REALTIME_ONLY
        if (handlers[i].method != HTTP_GET &&
            (http_server_ctx()->storage_readonly || !httpd_get_global_transport_ctx(server))) {
            continue;
        }
#endif
        esp_err_t err = httpd_register_uri_handler(server, &handlers[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdlib.h>

esp_err_t http_server_send_embedded_file(httpd_req_t *req,
                                         const uint8_t *start,
                                         const uint8_t *end,
                                         const char *content_type)
{
    size_t content_len = (size_t)(end - start);
    httpd_resp_set_type(req, content_type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    httpd_resp_set_hdr(req, "Pragma", "no-cache");

    while (content_len > 0) {
        size_t chunk_len = content_len < HTTP_SERVER_SCRATCH_SIZE ? content_len : HTTP_SERVER_SCRATCH_SIZE;
        esp_err_t err = httpd_resp_send_chunk(req, (const char *)start, chunk_len);
        if (err != ESP_OK) {
            return err;
        }
        start += chunk_len;
        content_len -= chunk_len;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

void http_server_json_add_string(cJSON *root, const char *key, const char *value)
{
    cJSON_AddStringToObject(root, key, value ? value : "");
}

esp_err_t http_server_send_json_response(httpd_req_t *req, cJSON *root)
{
    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!payload) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    esp_err_t err = httpd_resp_sendstr(req, payload);
    free(payload);
    return err;
}

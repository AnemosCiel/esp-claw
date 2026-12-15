/* SPDX-License-Identifier: Apache-2.0 */
#include "http_server_priv.h"
#include "qr_config.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Keep secrets out of the general app config, status and JSON responses.
 * HTTP handlers run sequentially on the same server task. */
static void wipe(void *data, size_t size)
{
    volatile unsigned char *p = data;
    while (size--) {
        *p++ = 0;
    }
}

static esp_err_t send_settings(httpd_req_t *req, const qr_config_t *cfg, bool recovery_required)
{
    cJSON *root = cJSON_CreateObject();
    if (!root || !cJSON_AddBoolToObject(root, "recovery_required", recovery_required) ||
        !cJSON_AddBoolToObject(root, "enabled", cfg->enabled) ||
        !cJSON_AddStringToObject(root, "api_key", qr_config_masked_key(cfg)) ||
        !cJSON_AddStringToObject(root, "ws_url", cfg->ws_url) ||
        !cJSON_AddStringToObject(root, "model", cfg->model) ||
        !cJSON_AddStringToObject(root, "voice", cfg->voice) ||
        !cJSON_AddStringToObject(root, "vad_mode", cfg->vad_mode)) {
        cJSON_Delete(root);
        return httpd_resp_send_500(req);
    }
    return http_server_send_json_response(req, root);
}

static bool read_field(cJSON *root, const char *name, char *out, size_t size)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, name));
    if (!value || strlen(value) >= size) {
        return false;
    }
    strcpy(out, value);
    return true;
}

static const char *parse_settings(cJSON *root, qr_config_t *next, const qr_config_t *saved)
{
    cJSON *enabled = cJSON_GetObjectItemCaseSensitive(root, "enabled");
    cJSON *clear_key = cJSON_GetObjectItemCaseSensitive(root, "clear_api_key");
    /* All seven fields are required exactly once; no implicit truncation. */
    if (!cJSON_IsObject(root) || cJSON_GetArraySize(root) != 7 ||
        !cJSON_IsBool(enabled) || !cJSON_IsBool(clear_key) ||
        !read_field(root, "api_key", next->api_key, sizeof(next->api_key)) ||
        !read_field(root, "ws_url", next->ws_url, sizeof(next->ws_url)) ||
        !read_field(root, "voice", next->voice, sizeof(next->voice)) ||
        !read_field(root, "model", next->model, sizeof(next->model)) ||
        !read_field(root, "vad_mode", next->vad_mode, sizeof(next->vad_mode))) {
        return "Invalid or oversized Qwen settings";
    }
    next->enabled = cJSON_IsTrue(enabled);
    return qr_config_prepare(next, saved, cJSON_IsTrue(clear_key));
}

/* Allow only JSON, optionally with one UTF-8 charset. HTTP optional
 * whitespace is SP / HTAB, never a line break or part of a token. */
static bool is_json_type(char *type)
{
    static const char json[] = "application/json";
    type += strspn(type, " \t");
    size_t len = strlen(type);
    while (len && (type[len - 1] == ' ' || type[len - 1] == '\t')) {
        type[--len] = '\0';
    }
    if (strncasecmp(type, json, sizeof(json) - 1) != 0) {
        return false;
    }
    type += sizeof(json) - 1;
    type += strspn(type, " \t");
    if (!*type) {
        return true;
    }
    if (*type++ != ';') {
        return false;
    }
    type += strspn(type, " \t");
    return strcasecmp(type, "charset=utf-8") == 0 || strcasecmp(type, "charset=\"utf-8\"") == 0;
}

static cJSON *receive_settings(httpd_req_t *req)
{
    char type[40];
    if (req->content_len == 0 || req->content_len > 2048 ||
        httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
        !is_json_type(type)) {
        return NULL;
    }
    char *buf = calloc(1, req->content_len + 1);
    if (!buf) {
        return NULL;
    }
    size_t offset = 0;
    while (offset < req->content_len) {
        int n = httpd_req_recv(req, buf + offset, req->content_len - offset);
        if (n <= 0) {
            break;
        }
        offset += (size_t)n;
    }
    /* Only flat string/bool fields are legal. Bound cJSON nesting and reject
     * NULs (raw or escaped) that would silently truncate a secret/endpoint. */
    cJSON *root = NULL;
    char *start = strchr(buf, '{');
    if (offset == req->content_len && strlen(buf) == offset && start &&
        !strchr(start + 1, '{') && !strchr(buf, '[') && !strstr(buf, "\\u0000")) {
        root = cJSON_ParseWithOpts(buf, NULL, true);
    }
    wipe(buf, req->content_len);
    free(buf);
    return root;
}

static esp_err_t settings_handler(httpd_req_t *req)
{
    bool writing = req->method == HTTP_POST;
    qr_config_t *configs = calloc(writing ? 2 : 1, sizeof(*configs));
    if (!configs) {
        return httpd_resp_send_500(req);
    }
    esp_err_t result;
    /* A corrupt record has already been replaced by empty defaults in RAM.
     * Let the operator re-enter settings, without treating I/O errors as absence. */
    esp_err_t load_err = qr_config_load(configs);
    bool recovery = load_err == ESP_ERR_INVALID_RESPONSE;
    if (load_err != ESP_OK && !recovery) {
        result = httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot read Qwen settings");
    } else if (!writing) {
        result = send_settings(req, configs, recovery);
    } else {
        cJSON *root = receive_settings(req);
        qr_config_t *next = &configs[1];
        const char *error = root ? parse_settings(root, next, configs) : "Expected a flat JSON object";
        cJSON *item = NULL;
        cJSON_ArrayForEach(item, root) {
            if (item->valuestring) {
                wipe(item->valuestring, strlen(item->valuestring));
            }
        }
        cJSON_Delete(root);
        if (error) {
            result = httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, error);
        } else if (qr_config_save(next) != ESP_OK) {
            result = httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot write Qwen settings");
        } else {
            result = send_settings(req, next, false);
        }
    }
    wipe(configs, (writing ? 2 : 1) * sizeof(*configs));
    free(configs);
    return result;
}

esp_err_t http_server_register_qwen_routes(httpd_handle_t server)
{
    // Only esp_https_server installs a global TLS context on this board.
    // Reject accidental registration on the plain captive portal.
    if (!server || !httpd_get_global_transport_ctx(server)) {
        return ESP_ERR_INVALID_ARG;
    }
    httpd_uri_t route = {
        .uri = "/api/qwen-realtime",
        .method = HTTP_GET,
        .handler = settings_handler,
    };
    esp_err_t err = httpd_register_uri_handler(server, &route);
    if (err != ESP_OK) {
        return err;
    }
    route.method = HTTP_POST;
    return httpd_register_uri_handler(server, &route);
}

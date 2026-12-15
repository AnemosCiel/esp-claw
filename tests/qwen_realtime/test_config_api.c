/* SPDX-License-Identifier: Apache-2.0 */
/* Exercise the firmware handlers and persistence layer unchanged, with the
 * managed cJSON implementation and deterministic HTTP/NVS test doubles. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONFIG_QWEN_REALTIME 1
#include "../../application/edge_agent/components/http_server/http_server_priv.h"
#include "nvs.h"
#include "qr_config.h"

#ifdef NDEBUG
#error "This test requires active assertions"
#endif

static httpd_uri_t routes[2];
static int plain_server, tls_server;
static httpd_req_t req;
static qr_config_t pending, stored;
static bool opened, has_record;
static unsigned commits, checks;
static enum { NO_FAULT, SHORT_BLOB, LONG_BLOB, READ_ERROR, WRITE_ERROR, COMMIT_ERROR } fault;

esp_err_t httpd_resp_send_500(httpd_req_t *request)
{
    request->status = 500;
    return ESP_OK;
}

esp_err_t httpd_resp_send_err(httpd_req_t *request, int status, const char *error)
{
    request->status = status;
    assert(strlen(error) < sizeof(request->reply));
    strcpy(request->reply, error);
    return ESP_OK;
}

esp_err_t http_server_send_json_response(httpd_req_t *request, cJSON *obj)
{
    char *payload = cJSON_PrintUnformatted(obj);
    assert(payload && strlen(payload) < sizeof(request->reply));
    strcpy(request->reply, payload);
    request->status = 200;
    cJSON_Delete(obj);
    free(payload);
    return ESP_OK;
}

esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *request, const char *name, char *dst, size_t cap)
{
    enum { ESP_ERR_NOT_FOUND = -1, ESP_ERR_HTTPD_RESULT_TRUNC = -2 };
    assert(!strcmp(name, "Content-Type"));
    if (!request->type) {
        return ESP_ERR_NOT_FOUND;
    }
    /* IDF copies the prefix and terminates it even when reporting truncation. */
    size_t len = strlen(request->type);
    if (cap) {
        size_t count = len < cap ? len : cap - 1;
        memcpy(dst, request->type, count);
        dst[count] = '\0';
    }
    return len < cap ? ESP_OK : ESP_ERR_HTTPD_RESULT_TRUNC;
}

int httpd_req_recv(httpd_req_t *request, char *dst, size_t len)
{
    size_t chunk = len > 9 ? 9 : len;
    assert(request->pos + chunk <= request->content_len);
    memcpy(dst, request->body + request->pos, chunk);
    request->pos += chunk;
    return (int)chunk;
}

void *httpd_get_global_transport_ctx(httpd_handle_t server)
{
    return server == &tls_server ? &tls_server : NULL;
}

esp_err_t httpd_register_uri_handler(httpd_handle_t server, httpd_uri_t *route)
{
    assert(server == &tls_server);
    assert(route->method == HTTP_GET || route->method == HTTP_POST);
    assert(!strcmp(route->uri, "/api/qwen-realtime"));
    routes[route->method] = *route;
    return ESP_OK;
}

esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle)
{
    assert(!opened && !strcmp(name, "qwen_rt"));
    if (!has_record && mode == NVS_READONLY) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    *handle = 1;
    opened = true;
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *data, size_t *size)
{
    assert(handle && opened && !strcmp(key, "settings_v1") && *size == sizeof(stored));
    if (fault == READ_ERROR) {
        return ESP_ERR_INVALID_ARG;
    }
    if (fault == LONG_BLOB) {
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    memcpy(data, &stored, *size);
    if (fault == SHORT_BLOB) {
        --*size;
    }
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *data, size_t size)
{
    assert(handle && opened && !strcmp(key, "settings_v1") && size == sizeof(stored));
    if (fault == WRITE_ERROR) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(&pending, data, size);
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    assert(handle && opened);
    if (fault == COMMIT_ERROR) {
        return ESP_ERR_INVALID_ARG;
    }
    stored = pending;
    has_record = true;
    ++commits;
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle)
{
    assert(handle && opened);
    opened = false;
}

static void request(int method, const char *body, const char *type, int expected)
{
    req = (httpd_req_t){.method = method, .content_len = strlen(body), .body = body, .type = type};
    assert(routes[method].handler(&req) == ESP_OK);
    assert(!opened);
    if (req.status != expected) {
        fprintf(stderr, "Expected %d, got %d, case %u\n", expected, req.status, checks);
        exit(1);
    }
    assert(!strstr(req.reply, "dummy-for-test"));
    ++checks;
}

#define FIELDS "\"enabled\":true,\"voice\":\"Tina\",\"model\":\"qwen3.8-omni-flash-realtime\",\"vad_mode\":\"semantic_vad\","
#define ENDPOINT "\"ws_url\":\"wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime\","
#define FORM(KEY, CLEAR) "{" FIELDS ENDPOINT "\"api_key\":\"" KEY "\",\"clear_api_key\":" CLEAR "}"
#define POST(body, wanted) request(HTTP_POST, body, "application/json", wanted)
#define GET(wanted) request(HTTP_GET, "", NULL, wanted)

int main(void)
{
    assert(http_server_register_qwen_routes(NULL) == ESP_ERR_INVALID_ARG);
    ++checks;
    assert(http_server_register_qwen_routes(&plain_server) == ESP_ERR_INVALID_ARG);
    assert(!routes[HTTP_GET].handler && !routes[HTTP_POST].handler);
    ++checks;
    assert(http_server_register_qwen_routes(&tls_server) == ESP_OK);
    ++checks;
    GET(200);
    assert(strstr(req.reply, "\"enabled\":false") && !strstr(req.reply, "****"));
    POST(FORM("dummy-for-test", "false"), 200);
    assert(strstr(req.reply, "sk-****"));
    assert(commits == 1 && !strcmp(stored.api_key, "dummy-for-test"));
    GET(200);
    assert(strstr(req.reply, "sk-****") && strstr(req.reply, "?model=" QR_DEFAULT_MODEL));
    POST(FORM("", "false"), 200);
    assert(commits == 2 && !strcmp(stored.api_key, "dummy-for-test"));

    POST(FORM("sk-****", "false"), 400);
    POST(FORM("test\\u0000tail", "false"), 400);
    POST(FORM("test\\r\\n", "false"), 400);
    POST(FORM("dummy-for-test", "false") "junk", 400);
    POST(FORM("dummy-for-test", "true"), 400);
    POST("{" FIELDS ENDPOINT "\"api_key\":\"\",\"clear_api_key\":true,\"enabled\":false}", 400);
    POST("{" FIELDS "\"ws_url\":\"wss://ws-other.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime\","
         "\"api_key\":\"\",\"clear_api_key\":false}", 400);
    POST("{}", 400);
    POST("[[[[]]]]", 400);
    POST("{{}}", 400);
    POST("null", 400);
    POST("", 400);
    const char *invalid_types[] = {
        NULL, "", "text/plain", "application/jsonfoo", "application/xml",
        "application/json, text/plain", "application/json;", "application/json; charset=",
        "application/json; charset=utf-16", "application/json; charset=utf-8x",
        "application/json; charset=\"utf-8", "application/json; x=utf-8",
        "application/json;charset=utf-8;x=1", "application/json\r\n",
        "application/json                       x", /* Valid prefix up to the 39-byte limit. */
    };
    for (size_t i = 0; i < sizeof(invalid_types) / sizeof(invalid_types[0]); ++i) {
        request(HTTP_POST, FORM("dummy-for-test", "false"), invalid_types[i], 400);
        assert(req.pos == 0 && commits == 2);
    }
    char oversized[2050];
    memset(oversized, ' ', sizeof(oversized) - 1);
    oversized[sizeof(oversized) - 1] = '\0';
    POST(oversized, 400);
    assert(req.pos == 0 && commits == 2);

    fault = READ_ERROR;
    GET(500);
    POST(FORM("", "true"), 500);
    fault = WRITE_ERROR;
    POST(FORM("", "true"), 500);
    fault = COMMIT_ERROR;
    POST(FORM("", "true"), 500);
    fault = NO_FAULT;
    assert(commits == 2 && !strcmp(stored.api_key, "dummy-for-test"));
    POST(FORM("", "true"), 200);
    assert(commits == 3 && !stored.api_key[0]);
    GET(200);
    assert(!strstr(req.reply, "****"));

    POST(FORM("dummy-for-test", "false"), 200);
    fault = SHORT_BLOB;
    GET(200);
    assert(strstr(req.reply, "\"recovery_required\":true") && !strstr(req.reply, "****"));
    fault = LONG_BLOB;
    GET(200);
    assert(strstr(req.reply, "\"recovery_required\":true") && !strstr(req.reply, "****"));
    fault = NO_FAULT;
    memset(stored.voice, 'x', sizeof(stored.voice));
    GET(200);
    assert(strstr(req.reply, "\"recovery_required\":true") && !strstr(req.reply, "****"));
    POST(FORM("dummy-for-test", "false"), 200);
    assert(commits == 5 && qr_config_valid(&stored));
    GET(200);
    assert(strstr(req.reply, "\"recovery_required\":false") && strstr(req.reply, "sk-****"));
    const char *valid_types[] = {
        "APPLICATION/JSON", "application/json; charset=utf-8", "Application/Json;Charset=UTF-8",
        " \tapplication/json \t; \tCHARSET=\"UTF-8\"\t", "application/json                       ",
    };
    for (size_t i = 0; i < sizeof(valid_types) / sizeof(valid_types[0]); ++i) {
        request(HTTP_POST, FORM("", "false"), valid_types[i], 200);
        assert(commits == 6 + i && !strcmp(stored.api_key, "dummy-for-test"));
    }
    printf("Qwen HTTP/NVS: %u/%u checks PASS, %u commits\n", checks, checks, commits);
    return 0;
}

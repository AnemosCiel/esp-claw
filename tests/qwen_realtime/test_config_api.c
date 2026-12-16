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
#include "esp_heap_caps.h"
#include "qwen_realtime.h"
#include "qr_config.h"
#include "qr_diag.h"

#ifdef NDEBUG
#error "This test requires active assertions"
#endif

enum { WIFI_POST = 2 };
static httpd_uri_t routes[3], status_route, restart_route;
static int plain_server, tls_server;
static httpd_req_t req;
static qr_config_t pending, stored;
static bool opened, has_record;
static unsigned commits, checks;
static enum { NO_FAULT, SHORT_BLOB, LONG_BLOB, V1_BLOB, V1_SHORT, V1_EXTRA, READ_ERROR, WRITE_ERROR, COMMIT_ERROR } fault;
static app_config_t app = {
    .ap_ssid = "test-ap-unchanged",
    .ap_password = "test-ap-private",
    .ap_behavior = "auto",
};
static unsigned wifi_saves;
static unsigned diag_reads;
static qr_diag_t snapshot;

void qr_diag_get(qr_diag_t *out)
{
    ++diag_reads;
    *out = snapshot;
}

static esp_err_t load_config(app_config_t *out)
{
    assert(!http_server_config_try_lock());
    *out = app;
    return fault == READ_ERROR ? ESP_ERR_INVALID_ARG : ESP_OK;
}

esp_err_t app_config_validate_wifi(const app_config_t *config, const char **message)
{
    (void)message;
    size_t len = strlen(config->wifi_password);
    return strlen(config->wifi_ssid) < 32 && (!len || (len >= 8 && len <= 63))
           ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t save_config(const app_config_t *config)
{
    assert(!http_server_config_try_lock());
    assert(!strcmp(config->ap_ssid, "test-ap-unchanged"));
    assert(!strcmp(config->ap_password, "test-ap-private"));
    assert(!strcmp(config->ap_behavior, "auto"));
    if (fault == WRITE_ERROR) {
        return ESP_ERR_INVALID_ARG;
    }
    app = *config;
    ++wifi_saves;
    return ESP_OK;
}

static enum { HTTP_NORMAL, FAIL_ASSETS, FAIL_STATUS, FAIL_CAPTIVE, FAIL_TLS } server_fault;
static bool fail_stop, fail_tls_stop;
static unsigned starts, stops, tls_starts;

esp_err_t httpd_start(httpd_handle_t *out, const httpd_config_t *config)
{
    assert(!*out && config->server_port == 80 && config->max_uri_handlers == 4);
    status_route = restart_route = (httpd_uri_t){0};
    *out = &plain_server;
    ++starts;
    return ESP_OK;
}

esp_err_t httpd_stop(httpd_handle_t server)
{
    assert(server == &plain_server);
    if (fail_stop) return ESP_ERR_INVALID_RESPONSE;
    ++stops;
    return ESP_OK;
}

esp_err_t http_server_register_assets_routes(httpd_handle_t server)
{
    assert(server == &plain_server);
    return server_fault == FAIL_ASSETS ? ESP_ERR_NO_MEM : ESP_OK;
}

esp_err_t httpd_register_err_handler(httpd_handle_t server, httpd_err_code_t error,
                                     esp_err_t (*handler)(httpd_req_t *, httpd_err_code_t))
{
    assert(server == &plain_server && error == HTTPD_404_NOT_FOUND && handler == http_server_captive_404_handler);
    return server_fault == FAIL_CAPTIVE ? ESP_ERR_NO_MEM : ESP_OK;
}

esp_err_t http_server_qwen_tls_start(void)
{
    assert(!http_server_ctx()->storage_readonly && status_route.handler && !restart_route.handler);
    ++tls_starts;
    return server_fault == FAIL_TLS ? ESP_ERR_NO_MEM : ESP_OK;
}

esp_err_t http_server_qwen_tls_stop(void)
{
    return fail_tls_stop ? ESP_ERR_INVALID_RESPONSE : ESP_OK;
}

esp_err_t httpd_resp_set_status(httpd_req_t *req, const char *status)
{
    assert(req && status);
    return ESP_OK;
}

esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *key, const char *value)
{
    assert(req && key && value);
    return ESP_OK;
}

esp_err_t httpd_resp_send(httpd_req_t *req, const char *data, int len)
{
    assert(req && !data && len == 0);
    return ESP_OK;
}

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

esp_err_t httpd_register_uri_handler(httpd_handle_t server, const httpd_uri_t *route)
{
    if (!strcmp(route->uri, "/api/status")) {
        assert(route->method == HTTP_GET && !status_route.handler);
        if (server_fault == FAIL_STATUS) return ESP_ERR_NO_MEM;
        status_route = *route;
        return ESP_OK;
    }
    if (!strcmp(route->uri, "/api/restart")) {
        assert(server == &tls_server && route->method == HTTP_POST && !restart_route.handler);
        restart_route = *route;
        return ESP_OK;
    }
    assert(server == &tls_server);
    assert(route->method == HTTP_GET || route->method == HTTP_POST);
    if (!strcmp(route->uri, "/api/qwen-wifi")) {
        assert(route->method == HTTP_POST && !routes[WIFI_POST].handler);
        routes[WIFI_POST] = *route;
    } else {
        assert(!strcmp(route->uri, "/api/qwen-realtime"));
        routes[route->method] = *route;
    }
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
    if (fault == V1_BLOB || fault == V1_SHORT || fault == V1_EXTRA) {
        *size = fault == V1_BLOB ? 953 : fault == V1_SHORT ? 952 : 954;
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
    unsigned reads = diag_reads;
    req = (httpd_req_t){.method = routes[method].method, .content_len = strlen(body), .body = body, .type = type};
    assert(routes[method].handler(&req) == ESP_OK);
    assert(!opened);
    if (req.status != expected) {
        fprintf(stderr, "Expected %d, got %d, case %u\n", expected, req.status, checks);
        exit(1);
    }
    assert(!strstr(req.reply, "dummy-for-test"));
    assert(!strstr(req.reply, "test-ap-unchanged") && !strstr(req.reply, "test-ap-private"));
    assert(!strstr(req.reply, "private-signature") && !strstr(req.reply, "bucket.example.org"));
    bool reports = method == HTTP_GET && expected == 200;
    assert(diag_reads == reads + reports);
    assert((strstr(req.reply, "\"diagnostics\"") != NULL) == reports);
    ++checks;
}

#define OMNI35 "qwen3.5-omni-flash-realtime"
#define PUBLIC_WS "wss://dashscope.aliyuncs.com/api-ws/v1/realtime"
#define WORKSPACE "wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime"
#define FIELDS "\"enabled\":true,\"voice\":\"Tina\",\"model\":\"" OMNI35 "\",\"vad_mode\":\"server_vad\","
#define ENDPOINT "\"ws_url\":\"" PUBLIC_WS "\","
#define OMNI38_FORM(ON, HOST, KEY, CLEAR) "{\"enabled\":" ON ",\"model\":\"qwen3.8-omni-flash-realtime\"," \
    "\"voice\":\"Serena\",\"vad_mode\":\"server_vad\",\"ws_url\":\"" HOST "\",\"api_key\":\"" KEY "\"," \
    "\"clear_api_key\":" CLEAR "}"
#define FORM(KEY, CLEAR) "{" FIELDS ENDPOINT "\"api_key\":\"" KEY "\",\"clear_api_key\":" CLEAR "}"
#define POST(body, wanted) request(HTTP_POST, body, "application/json", wanted)
#define GET(wanted) request(HTTP_GET, "", NULL, wanted)
#define WIFI(SSID, PWD) "{\"wifi_ssid\":\"" SSID "\",\"wifi_password\":\"" PWD "\"}"
#define SAVE_WIFI(body, wanted) request(WIFI_POST, body, "application/json; charset=utf-8", wanted)

static void test_diagnostics(void)
{
    const char *names[] = {"output_hz", "connections", "vad_interrupts", "max_gap_ms", "dropped_frames",
                           "stalls", "stall_ms", "worst_stall_ms", "overflows", "wake_state", "last_issue"};
    const uint32_t values[] = {24000, 2, 3, 658, UINT32_MAX, 5, 6500, 2416, 1, 2, 3};
    unsigned before = commits;
    for (int populated = 0; populated < 2; ++populated) {
        if (populated) {
            snapshot = (qr_diag_t){.output_hz = 24000, .connections = 2, .vad_interrupts = 3, .max_gap_ms = 658,
                                   .dropped_frames = UINT32_MAX, .stalls = 5, .stall_ms = 6500,
                                   .worst_stall_ms = 2416, .overflows = 1, .wake_state = 2, .last_issue = 3};
        }
        GET(200);
        cJSON *root = cJSON_Parse(req.reply);
        cJSON *obj = cJSON_GetObjectItemCaseSensitive(root, "diagnostics");
        assert(cJSON_IsObject(obj) && cJSON_GetArraySize(obj) == 11);
        for (size_t i = 0; i < 11; ++i) {
            cJSON *value = cJSON_GetObjectItemCaseSensitive(obj, names[i]);
            assert(cJSON_IsNumber(value) && value->valuedouble == (populated ? values[i] : 0));
        }
        cJSON_Delete(root);
    }
    snapshot = (qr_diag_t){.wake_state = 5, .last_issue = 5};
    GET(200);
    cJSON *failed = cJSON_Parse(req.reply);
    cJSON *details = cJSON_GetObjectItemCaseSensitive(failed, "diagnostics");
    assert(cJSON_GetObjectItemCaseSensitive(details, "output_hz")->valueint == 0);
    assert(cJSON_GetObjectItemCaseSensitive(details, "wake_state")->valueint == 5);
    assert(cJSON_GetObjectItemCaseSensitive(details, "last_issue")->valueint == 5);
    cJSON_Delete(failed);
    POST("{" FIELDS ENDPOINT "\"api_key\":\"\",\"clear_api_key\":false,\"diagnostics\":{}}", 400);
    assert(commits == before);
}

static void test_wifi(void)
{
    assert(routes[WIFI_POST].handler);
    SAVE_WIFI(WIFI(" guest ", " [x]{y}\\\"\\\\u0000 "), 200);
    assert(!strcmp(req.reply, "{\"ok\":true}") && !strcmp(app.wifi_ssid, " guest "));
    assert(!strcmp(app.wifi_password, " [x]{y}\"\\u0000 "));
    SAVE_WIFI(WIFI("Cafe", ""), 200);
    assert(!app.wifi_password[0]);
    SAVE_WIFI(WIFI("1234567890123456789012345678\\u4e2d",
                   "123456789012345678901234567890123456789012345678901234567890123"), 200);
    assert(strlen(app.wifi_ssid) == 31 && strlen(app.wifi_password) == 63);
    SAVE_WIFI(WIFI("12345678901234567890123456789\\u4e2d", ""), 400);
    SAVE_WIFI(WIFI("Cafe", "1234567890123456789012345678901234567890123456789012345678901234"), 400);
    SAVE_WIFI(WIFI("", "dummy-for-test"), 400);
    SAVE_WIFI(WIFI("Cafe", "1234567"), 400);
    SAVE_WIFI(WIFI("Cafe\\u0000tail", "dummy-for-test"), 400);
    SAVE_WIFI(WIFI("Cafe\\uZZZZtail", "dummy-for-test"), 400);
    SAVE_WIFI(WIFI("Cafe", "dummy-for-test\\u0000tail"), 400);
    SAVE_WIFI("{\"wifi_ssid\":\"Cafe\"}", 400);
    SAVE_WIFI("{\"wifi_ssid\":\"Cafe\",\"wifi_password\":false}", 400);
    SAVE_WIFI("{\"wifi_ssid\":\"Cafe\",\"wifi_password\":[]}", 400);
    SAVE_WIFI("{\"wifi_ssid\":\"Cafe\",\"wifi_password\":\"\",\"wifi_password\":\"\"}", 400);
    SAVE_WIFI("{\"wifi_ssid\":\"Cafe\",\"wifi_password\":\"\",\"llm_api_key\":\"\"}", 400);
    SAVE_WIFI("{\"wifi_ssid\":\"Cafe\",\"wifi_password\":\"\",\"ap_password\":\"\"}", 400);
    SAVE_WIFI("{\"wifi_ssid\":\"Cafe\",\"wifi_password\":\"\",\"ap_ssid\":\"\"}", 400);
    request(WIFI_POST, WIFI("Cafe", "dummy-for-test"), "text/plain", 400);
    assert(http_server_config_try_lock());
    SAVE_WIFI(WIFI("Cafe", "dummy-for-test"), 500);
    http_server_config_unlock();
    fault = READ_ERROR;
    SAVE_WIFI(WIFI("Cafe", "dummy-for-test"), 500);
    fault = WRITE_ERROR;
    SAVE_WIFI(WIFI("Cafe", "dummy-for-test"), 500);
    fault = NO_FAULT;
    assert(wifi_saves == 3 && strlen(app.wifi_ssid) == 31 && strlen(app.wifi_password) == 63);
    SAVE_WIFI(WIFI("Cafe", "dummy-for-test"), 200);
    assert(wifi_saves == 4 && !strcmp(app.wifi_password, "dummy-for-test") && !has_record);
}

#define PRIVATE_URL "https://bucket.example.org/owner.wav?sig=private-signature%2F123&expires=1"
#define OWNER_FIELDS "\"enabled\":true,\"voice\":\"\",\"model\":\"" QR_VOICEPRINT_MODEL "\"," \
                     "\"vad_mode\":\"" QR_VOICEPRINT_VAD "\","
#define OWNER_FORM(EXTRA) "{" OWNER_FIELDS ENDPOINT "\"api_key\":\"\",\"clear_api_key\":false" EXTRA "}"
#define URL_FIELD ",\"voiceprint_url\":\"" PRIVATE_URL "\""

static void test_voiceprint(void)
{
    unsigned before = commits;
    /* The current record explicitly chose Tina; only an exact V1 factory
     * combination may map to Serena. The record must stay untouched. */
    GET(200);
    assert(strstr(req.reply, "\"voice\":\"Tina\""));
    strcpy(stored.voice + 64, "server_vad");
    fault = V1_BLOB;
    GET(200);
    assert(strstr(req.reply, "\"voice\":\"Serena\"") && !strcmp(stored.voice, "Tina"));
    assert(strstr(req.reply, "\"model\":\"" OMNI35 "\"") && !strcmp(stored.model, OMNI35));
    strcpy(stored.voice + 64, "semantic_vad");
    GET(200);
    assert(strstr(req.reply, "\"voice\":\"Tina\""));
    strcpy(stored.voice + 64, "server_vad");
    strcpy(stored.ws_url, "wss://dashscope-intl.aliyuncs.com/api-ws/v1/realtime?model=" OMNI35);
    GET(200);
    assert(strstr(req.reply, "\"voice\":\"Tina\""));
    strcpy(stored.ws_url, "wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=custom");
    strcpy(stored.model, "custom");
    GET(200);
    assert(strstr(req.reply, "\"voice\":\"Tina\""));
    strcpy(stored.ws_url, QR_DEFAULT_WS_URL);
    strcpy(stored.model, QR_DEFAULT_MODEL);
    strcpy(stored.voice, "Cherry");
    GET(200);
    assert(strstr(req.reply, "\"voice\":\"Cherry\"") && commits == before);
    /* A byte-for-byte V1 layout, including a non-default voice and VAD.
     * Poison bytes beyond the actual record to catch accidental overreads. */
    memset(stored.voice, 0, sizeof(stored.voice));
    strcpy(stored.voice, "Cherry");
    strcpy(stored.voice + 64, "semantic_vad");
    memset((char *)&stored + 953, 0xAD, sizeof(stored) - 953);
    fault = V1_BLOB;
    GET(200);
    assert(strstr(req.reply, "\"has_voiceprint\":false") && strstr(req.reply, "\"voice\":\"Cherry\""));
    assert(strstr(req.reply, "semantic_vad") && strstr(req.reply, "sk-****") && commits == before);
    fault = V1_SHORT;
    GET(200);
    assert(strstr(req.reply, "\"recovery_required\":true"));
    fault = V1_EXTRA;
    GET(200);
    assert(strstr(req.reply, "\"recovery_required\":true"));
    fault = V1_BLOB;
    memset(stored.voice, 'x', 64);
    GET(200);
    assert(strstr(req.reply, "\"recovery_required\":true") && !strstr(req.reply, "sk-****"));
    stored.voice[63] = 0;
    GET(200);
    assert(strstr(req.reply, stored.voice) && strstr(req.reply, "semantic_vad"));
    memset(stored.voice + 64, 'x', 24);
    GET(200);
    assert(strstr(req.reply, "\"recovery_required\":true") && commits == before);
    strcpy(stored.voice + 64, "semantic_vad");
    POST(OWNER_FORM(""), 400);
    POST(OWNER_FORM(URL_FIELD), 200);
    fault = NO_FAULT;
    assert(commits == before + 1 && !strcmp(stored.api_key, "dummy-for-test"));
    assert(!strcmp(stored.voiceprint_url, PRIVATE_URL) && !strcmp(stored.voice, QR_VOICEPRINT_VOICE));
    assert(strstr(req.reply, "\"has_voiceprint\":true") && !strstr(req.reply, "voiceprint_url"));
    GET(200);
    assert(strstr(req.reply, "\"has_voiceprint\":true") && !strstr(req.reply, "voiceprint_url"));
    POST(OWNER_FORM(""), 200);
    POST(OWNER_FORM(",\"voiceprint_url\":\"\",\"clear_voiceprint\":false"), 200);
    assert(!strcmp(stored.voiceprint_url, PRIVATE_URL));
    POST(OWNER_FORM(URL_FIELD URL_FIELD), 400);
    POST(OWNER_FORM(",\"voiceprint_url\":true"), 400);
    POST(OWNER_FORM(",\"clear_voiceprint\":\"true\""), 400);
    POST(OWNER_FORM(",\"clear_voiceprint\":true"), 400);
    POST(OWNER_FORM(URL_FIELD ",\"clear_voiceprint\":true"), 400);
    POST(OWNER_FORM(",\"voiceprint_url\":\"https://bucket.example.org/audio\\u0000bad\""), 400);
    POST(OWNER_FORM(",\"voiceprint_url\":\"https://bucket.example.org/audio\\r\\n\""), 400);
    POST("{" OWNER_FIELDS "\"ws_url\":\"wss://dashscope-intl.aliyuncs.com/api-ws/v1/realtime\","
         "\"api_key\":\"replacement\",\"clear_api_key\":false}", 400);
    POST(FORM("", "false"), 400);
    assert(commits == before + 3 && !strcmp(stored.voiceprint_url, PRIVATE_URL));
    char body[3073], url[1025];
    memset(url, 'a', sizeof(url));
    memcpy(url, PRIVATE_URL, strlen(PRIVATE_URL));
    url[1024] = 0;
    snprintf(body, sizeof(body), OWNER_FORM(",\"voiceprint_url\":\"%s\""), url);
    POST(body, 400);
    url[1023] = 0;
    snprintf(body, sizeof(body), OWNER_FORM(",\"voiceprint_url\":\"%s\""), url);
    memset(body + strlen(body), ' ', sizeof(body) - 1 - strlen(body));
    body[sizeof(body) - 1] = 0;
    POST(body, 200);
    assert(!strcmp(stored.voiceprint_url, url));
    stored.voiceprint_url[1023] = 'x';
    GET(200);
    assert(strstr(req.reply, "\"recovery_required\":true") && !strstr(req.reply, "sk-****"));
    stored.voiceprint_url[1023] = 0;
    fault = COMMIT_ERROR;
    POST("{" FIELDS ENDPOINT "\"api_key\":\"\",\"clear_api_key\":false,\"clear_voiceprint\":true}", 500);
    assert(!strcmp(stored.voiceprint_url, url));
    fault = NO_FAULT;
    POST("{" FIELDS ENDPOINT "\"api_key\":\"\",\"clear_api_key\":false,\"clear_voiceprint\":true}", 200);
    assert(strstr(req.reply, "\"has_voiceprint\":false") && !strcmp(stored.api_key, "dummy-for-test"));
    assert(!memcmp(stored.voiceprint_url, (char[1024]){0}, 1024));
}

static esp_err_t wifi_status(http_server_wifi_status_t *status)
{
    *status = (http_server_wifi_status_t){.ap_active = true, .ap_ip = "192.168.4.1"};
    return ESP_OK;
}

void http_server_json_add_string(cJSON *root, const char *key, const char *value)
{
    assert(cJSON_AddStringToObject(root, key, value ? value : ""));
}

bool http_server_qwen_tls_ready(void)
{
    assert(!http_server_ctx()->storage_readonly);
    return server_fault != FAIL_TLS;
}

static const char *running_model = "";

const char *qr_status_get(char *state, size_t state_len, char *reason, size_t reason_len)
{
    assert(!http_server_ctx()->storage_readonly);
    snprintf(state, state_len, "standby");
    snprintf(reason, reason_len, "offline");
    return running_model;
}

size_t heap_caps_get_total_size(uint32_t caps)
{
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) || caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return (caps & MALLOC_CAP_INTERNAL) ? 400000 : 16777216;
}

void heap_caps_get_info(multi_heap_info_t *stats, uint32_t caps)
{
    size_t total = heap_caps_get_total_size(caps);
    *stats = (multi_heap_info_t){total / 2, total / 4, total / 8};
}

static void test_status(httpd_handle_t server, bool recovery)
{
    http_server_ctx_t *ctx = http_server_ctx();
    ctx->services.get_wifi_status = wifi_status;
    ctx->storage_readonly = recovery;
    status_route = restart_route = (httpd_uri_t){0};
    assert(http_server_register_status_routes(server) == ESP_OK);
    assert(status_route.handler && !!restart_route.handler == (server == &tls_server && !recovery));
    ++checks;
    httpd_req_t status = {.method = HTTP_GET, .handle = server};
    assert(status_route.handler(&status) == ESP_OK && status.status == 200);
    assert(!strstr(status.reply, "dummy-for-test") && !strstr(status.reply, "api_key"));
    assert(!opened && commits == 0);
    if (recovery) {
        assert(strstr(status.reply, "\"readonly_reason\":\"storage\"") && strstr(status.reply, "\"qwen_https\":false"));
        assert(!strstr(status.reply, "qwen_state") && !strstr(status.reply, "qwen_reason"));
        assert(http_server_register_qwen_routes(&tls_server) == ESP_ERR_INVALID_STATE);
    } else {
        assert(!strstr(status.reply, "readonly_reason") && strstr(status.reply, "\"qwen_https\":true"));
        assert(strstr(status.reply, "\"qwen_state\":\"standby\""));
    }
    ++checks;
    if (server == &tls_server && !recovery) {
        assert(strstr(status.reply, "\"qwen_model\":\"\""));
        assert(strstr(status.reply, "\"internal\":{\"total\":400000,\"free\":200000,\"min_free\":100000,\"largest\":50000}"));
        assert(strstr(status.reply, "\"psram\":{\"total\":16777216,\"free\":8388608,\"min_free\":4194304,\"largest\":2097152}"));
    } else {
        assert(!strstr(status.reply, "\"memory\"") && !strstr(status.reply, "\"qwen_model\""));
    }
    ++checks;
    ctx->storage_readonly = false;
}

static void test_workspace_and_runtime_model(void)
{
    /* Existing 3.5 credentials stay bound to their original host. */
    unsigned before = commits;
    running_model = OMNI35;
    POST(OMNI38_FORM("true", PUBLIC_WS, "", "false"), 400);
    POST(OMNI38_FORM("true", WORKSPACE, "", "false"), 400);
    assert(commits == before && !strcmp(stored.model, OMNI35));
    POST(OMNI38_FORM("true", WORKSPACE, "dummy-for-test", "false"), 200);
    assert(commits == before + 1 && !strcmp(stored.ws_url, WORKSPACE "?model=" QR_DEFAULT_MODEL));
    GET(200);
    assert(strstr(req.reply, "\"model\":\"qwen3.8-omni-flash-realtime\""));

    /* The live service keeps its old model until reboot. */
    httpd_req_t status = {.method = HTTP_GET, .handle = &tls_server};
    assert(status_route.handler(&status) == ESP_OK && status.status == 200);
    assert(strstr(status.reply, "\"qwen_model\":\"" OMNI35 "\""));
    assert(!strstr(status.reply, "ws-test") && !strstr(status.reply, "dummy-for-test"));
    running_model = QR_VOICEPRINT_MODEL;
    assert(status_route.handler(&status) == ESP_OK && strstr(status.reply, "\"qwen_model\":\"" QR_VOICEPRINT_MODEL "\""));
    assert(!strstr(status.reply, "voiceprint_url") && !strstr(status.reply, "ws_url"));
    status.handle = &plain_server;
    assert(status_route.handler(&status) == ESP_OK && !strstr(status.reply, "qwen_model"));
    running_model = "";
    ++checks;

    /* Older builds could persist an enabled 3.8 record on the generic host.
     * Reading and disabling it remain possible, but it cannot be re-enabled. */
    strcpy(stored.ws_url, QR_DEFAULT_WS_URL);
    GET(200);
    assert(strstr(req.reply, "\"recovery_required\":false") && strstr(req.reply, "sk-****"));
    assert(qr_config_save(&stored) == ESP_ERR_INVALID_ARG);
    POST(OMNI38_FORM("false", PUBLIC_WS, "", "false"), 200);
    assert(!stored.enabled && !strcmp(stored.api_key, "dummy-for-test"));
    POST(OMNI38_FORM("false", PUBLIC_WS, "", "true"), 200);
    assert(!stored.api_key[0] && !stored.enabled && commits == before + 3);
}

static esp_err_t restart(void)
{
    return ESP_OK;
}

static void test_server_lifecycle(void)
{
    const http_server_config_t normal = {
        .services = {.get_wifi_status = wifi_status, .restart_device = restart,
                     .load_config = load_config, .save_config = save_config},
    };
    const http_server_config_t recovery = {
        .services.get_wifi_status = wifi_status,
        .readonly_reason = "private-error-detail",
    };
    http_server_ctx_t *ctx = http_server_ctx();
    assert(http_server_start() == ESP_ERR_INVALID_STATE);
    assert(http_server_init(&normal) == ESP_OK);
    for (server_fault = FAIL_ASSETS; server_fault <= FAIL_CAPTIVE; ++server_fault) {
        assert(http_server_start() == ESP_ERR_NO_MEM);
        assert(!ctx->server && starts == stops && !tls_starts);
        ++checks;
    }

    server_fault = FAIL_STATUS;
    fail_stop = true;
    assert(http_server_start() == ESP_ERR_INVALID_RESPONSE);
    assert(ctx->server == &plain_server && starts == stops + 1);
    assert(http_server_init(&recovery) == ESP_ERR_INVALID_STATE && ctx->services.load_config == load_config);
    assert(http_server_start() == ESP_ERR_INVALID_STATE);
    fail_stop = false;
    assert(http_server_stop() == ESP_OK && !ctx->server && starts == stops);
    ++checks;

    server_fault = FAIL_TLS;
    assert(http_server_start() == ESP_OK && ctx->server && tls_starts == 1);
    assert(http_server_start() == ESP_OK && tls_starts == 1);
    assert(http_server_init(&recovery) == ESP_ERR_INVALID_STATE);
    httpd_req_t status = {.method = HTTP_GET, .handle = &plain_server};
    assert(status_route.handler(&status) == ESP_OK && strstr(status.reply, "\"qwen_https\":false"));
    assert(http_server_stop() == ESP_OK && starts == stops);
    ++checks;

    server_fault = HTTP_NORMAL;
    assert(http_server_init(&recovery) == ESP_OK);
    assert(!ctx->services.load_config && !ctx->services.save_config && !ctx->services.restart_device);
    assert(http_server_start() == ESP_OK && tls_starts == 1 && !restart_route.handler);
    assert(status_route.handler(&status) == ESP_OK && strstr(status.reply, "\"readonly_reason\":\"storage\""));
    assert(!strstr(status.reply, "private-error-detail"));
    assert(http_server_stop() == ESP_OK && starts == stops);
    ++checks;

    assert(http_server_init(&normal) == ESP_OK && http_server_start() == ESP_OK && tls_starts == 2);
    fail_tls_stop = true;
    assert(http_server_stop() == ESP_ERR_INVALID_RESPONSE && starts == stops + 1);
    assert(http_server_init(&recovery) == ESP_ERR_INVALID_STATE && http_server_start() == ESP_ERR_INVALID_STATE);
    fail_tls_stop = false;
    assert(http_server_stop() == ESP_OK && starts == stops && !ctx->server);
    ++checks;
}

int main(void)
{
    test_server_lifecycle();
    test_status(&plain_server, true);
    test_status(&tls_server, true);
    test_status(&plain_server, false);
    test_status(&tls_server, false);
    assert(http_server_register_qwen_routes(NULL) == ESP_ERR_INVALID_ARG);
    ++checks;
    assert(http_server_register_qwen_routes(&plain_server) == ESP_ERR_INVALID_ARG);
    assert(!routes[HTTP_GET].handler && !routes[HTTP_POST].handler && !routes[WIFI_POST].handler);
    ++checks;
    assert(http_server_register_qwen_routes(&tls_server) == ESP_OK);
    ++checks;
    GET(200);
    assert(strstr(req.reply, "\"enabled\":false") && !strstr(req.reply, "****"));
    assert(strstr(req.reply, "\"model\":\"qwen3.8-omni-flash-realtime\""));
    assert(strstr(req.reply, QR_DEFAULT_WS_URL) && strstr(req.reply, "\"voice\":\"Serena\"") &&
           strstr(req.reply, "\"vad_mode\":\"server_vad\""));
    test_diagnostics();
    test_wifi();
    POST(OMNI38_FORM("true", PUBLIC_WS, "dummy-for-test", "false"), 400);
    assert(!has_record && !commits);
    POST(FORM("dummy-for-test", "false"), 200);
    assert(strstr(req.reply, "sk-****"));
    assert(stored.enabled && !strcmp(stored.ws_url, PUBLIC_WS "?model=" OMNI35) && !qr_config_needs_workspace(&stored));
    assert(commits == 1 && !strcmp(stored.api_key, "dummy-for-test"));
    GET(200);
    assert(strstr(req.reply, "sk-****") && strstr(req.reply, "?model=" OMNI35));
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
    char oversized[3074];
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
    test_voiceprint();
    test_workspace_and_runtime_model();
    printf("Qwen HTTP/NVS: %u/%u checks PASS, %u commits\n", checks, checks, commits);
    return 0;
}

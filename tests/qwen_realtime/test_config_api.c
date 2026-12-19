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
#include "qr_profile.h"
#include "wifi_manager.h"

#ifdef NDEBUG
#error "This test requires active assertions"
#endif

enum { WIFI_POST = 2, WIFI_SCAN, PROFILE_POST };
static httpd_uri_t routes[5], status_route, restart_route;
static int plain_server, tls_server;
static httpd_req_t req;
static qr_config_t pending, stored;
static bool opened, has_record;
static unsigned commits, checks;
static enum { NO_FAULT, SHORT_BLOB, LONG_BLOB, V1_BLOB, V1_SHORT, V1_EXTRA, READ_ERROR, WRITE_ERROR, COMMIT_ERROR } fault;
static app_config_t app = {
    .ap_ssid = "test-ap-unchanged",
    .ap_password = "test-ap-private",
    .ap_behavior = "keep",
};
static unsigned wifi_saves;
static unsigned scan_calls;
static const char *voice_state = "standby";
static const char *running_model = "";
static bool status_fail, network_off;
static enum { SCAN_SAMPLE, SCAN_ERROR, SCAN_EMPTY, SCAN_FULL, SCAN_OVERRUN } scan_mode;
static unsigned diag_reads;
static qr_diag_t snapshot;
static qr_profile_t profile;
static qr_profile_result_t load_result, save_result;
static unsigned profile_loads;

qr_profile_result_t qr_profile_load(qr_profile_t *out)
{
    ++profile_loads;
    if (load_result == QR_PROFILE_OK) *out = profile;
    return load_result;
}

qr_profile_result_t qr_profile_save_when_idle(qr_profile_t *next)
{
    assert(qr_profile_valid(next));
    if (save_result != QR_PROFILE_OK) return save_result;
    assert(next->revision == profile.revision);
    ++next->revision;
    profile = *next;
    return QR_PROFILE_OK;
}

void qr_diag_snapshot(qr_diag_t *out, qr_interrupt_totals_t *totals)
{
    ++diag_reads;
    *out = snapshot;
    *totals = (qr_interrupt_totals_t){.server_cancelled = UINT32_MAX, .link_errors = 7};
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
    size_t ap_len = strlen(config->ap_password);
    return strlen(config->wifi_ssid) < 32 && (!len || (len >= 8 && len <= 63)) &&
           strlen(config->ap_ssid) <= 32 && (!ap_len || (ap_len >= 8 && ap_len <= 63)) &&
           (!strcmp(config->ap_behavior, "keep") || !strcmp(config->ap_behavior, "close_on_sta"))
           ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t save_config(const app_config_t *config)
{
    assert(!http_server_config_try_lock());
    if (fault == WRITE_ERROR) {
        return ESP_ERR_INVALID_ARG;
    }
    app = *config;
    ++wifi_saves;
    return ESP_OK;
}

esp_err_t wifi_manager_scan_aps(wifi_manager_scan_record_t *records, uint16_t max_records, uint16_t *out_count)
{
    assert(!http_server_config_try_lock() && max_records == 24);
    ++scan_calls;
    *out_count = 0;
    if (scan_mode == SCAN_ERROR) return ESP_ERR_INVALID_STATE;
    if (scan_mode == SCAN_EMPTY) return ESP_OK;
    if (scan_mode == SCAN_OVERRUN) {
        *out_count = max_records + 1;
        return ESP_OK;
    }
    if (scan_mode == SCAN_FULL) {
        for (unsigned i = 0; i < max_records; ++i) {
            snprintf(records[i].ssid, sizeof(records[i].ssid), "AP%02u", i);
            records[i].rssi = -80 + (int)i;
        }
        *out_count = max_records;
        return ESP_OK;
    }
    static const wifi_manager_scan_record_t sample[] = {
        {.ssid = "Guest", .rssi = -80}, {.ssid = "", .rssi = -10},
        {.ssid = "Guest", .rssi = -44, .authmode = WIFI_AUTH_WPA2_PSK, .primary = 6},
        {.ssid = "Cafe \xe4\xb8\xad", .rssi = -60},
        {.ssid = "1234567890123456789012345678901", .rssi = -70},
        {.ssid = "12345678901234567890123456789012", .rssi = -20},
        {.ssid = "bad\nssid"}, {.ssid = "\xc0\x80"}, {.ssid = "\xe0\x80\x80"},
        {.ssid = "\xed\xa0\x80"}, {.ssid = "\xf4\x90\x80\x80"}, {.ssid = "\xe4\xb8"},
        {.ssid = "\x80"}, {.ssid = "\xc2\x80"}, {.ssid = "\xf0\x80\x80\x80"},
    };
    memcpy(records, sample, sizeof(sample));
    *out_count = sizeof(sample) / sizeof(sample[0]);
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
    req->status = atoi(status);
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
    if (!strcmp(route->uri, "/api/qwen/profile")) {
        assert(route->method == HTTP_POST && !routes[PROFILE_POST].handler);
        routes[PROFILE_POST] = *route;
    } else if (!strcmp(route->uri, "/api/qwen-wifi/scan")) {
        assert(route->method == HTTP_POST && !routes[WIFI_SCAN].handler);
        routes[WIFI_SCAN] = *route;
    } else if (!strcmp(route->uri, "/api/qwen-wifi")) {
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
    req = (httpd_req_t){.method = routes[method].method, .handle = &tls_server,
                        .content_len = strlen(body), .body = body, .type = type};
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
    assert((strstr(req.reply, "\"interrupt_totals\"") != NULL) == reports);
    assert((strstr(req.reply, "\"diagnostics\"") != NULL) == reports);
    ++checks;
}

#define UNKNOWN_MODEL QR_DEFAULT_MODEL "-unsupported"
#define LEGACY_MODEL "retired-model"
#define PUBLIC_WS "wss://dashscope.aliyuncs.com/api-ws/v1/realtime"
#define WORKSPACE "wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime"
#define OVERSEAS "wss://ws-test.ap-southeast-1.maas.aliyuncs.com/api-ws/v1/realtime"
#define FIELDS "\"enabled\":true,\"voice\":\"Tina\",\"model\":\"" QR_DEFAULT_MODEL "\",\"vad_mode\":\"server_vad\","
#define ENDPOINT "\"ws_url\":\"" WORKSPACE "\","
#define MODEL_FORM(ON, MODEL, VOICE, HOST, KEY, CLEAR) "{\"enabled\":" ON ",\"model\":\"" MODEL "\"," \
    "\"voice\":\"" VOICE "\",\"vad_mode\":\"semantic_vad\",\"ws_url\":\"" HOST "\",\"api_key\":\"" KEY "\"," \
    "\"clear_api_key\":" CLEAR "}"
#define OMNI38_FORM(ON, HOST, KEY, CLEAR) MODEL_FORM(ON, QR_DEFAULT_MODEL, "Momo", HOST, KEY, CLEAR)
#define FORM(KEY, CLEAR) "{" FIELDS ENDPOINT "\"api_key\":\"" KEY "\",\"clear_api_key\":" CLEAR "}"
#define POST(body, wanted) request(HTTP_POST, body, "application/json", wanted)
#define GET(wanted) request(HTTP_GET, "", NULL, wanted)
#define WIFI(SSID, PWD) "{\"wifi_ssid\":\"" SSID "\",\"wifi_password\":\"" PWD "\"}"
#define SAVE_WIFI(body, wanted) request(WIFI_POST, body, "application/json; charset=utf-8", wanted)

static void test_diagnostics(void)
{
    const char *names[] = {"output_hz", "connections", "vad_interrupts", "max_gap_ms", "dropped_frames",
                           "stalls", "stall_ms", "worst_stall_ms", "overflows", "wake_state", "last_issue",
                           "local_interrupts", "wake_cue_ms", "max_reply_ms", "max_buffer_ms",
                           "max_stop_ms"};
    const uint32_t values[] = {24000, 2, 3, 658, UINT32_MAX, 5, 6500, 2416, 1, 2, 3, 9, 61, 911, 128, 4};
    const size_t count = sizeof(names) / sizeof(names[0]);
    assert(count == sizeof(values) / sizeof(values[0]) && sizeof(snapshot) == sizeof(values));
    unsigned before = commits;
    for (int populated = 0; populated < 2; ++populated) {
        if (populated) {
            snapshot = (qr_diag_t){.output_hz = 24000, .connections = 2, .vad_interrupts = 3, .max_gap_ms = 658,
                                   .dropped_frames = UINT32_MAX, .stalls = 5, .stall_ms = 6500,
                                   .worst_stall_ms = 2416, .overflows = 1, .wake_state = 2, .last_issue = 3,
                                   .local_interrupts = 9, .wake_cue_ms = 61,
                                   .max_reply_ms = 911, .max_buffer_ms = 128, .max_stop_ms = 4};
        }
        GET(200);
        cJSON *root = cJSON_Parse(req.reply);
        cJSON *obj = cJSON_GetObjectItemCaseSensitive(root, "diagnostics");
        assert(cJSON_IsObject(obj) && cJSON_GetArraySize(obj) == (int)count);
        cJSON *totals = cJSON_GetObjectItemCaseSensitive(root, "interrupt_totals");
        assert(cJSON_IsObject(totals) && cJSON_GetArraySize(totals) == 7);
        assert(cJSON_GetObjectItemCaseSensitive(totals, "server_cancelled")->valuedouble == UINT32_MAX);
        assert(cJSON_GetObjectItemCaseSensitive(totals, "link_errors")->valueint == 7);
        assert(!cJSON_GetObjectItemCaseSensitive(obj, "video_mode"));
        for (size_t i = 0; i < count; ++i) {
            cJSON *value = cJSON_GetObjectItemCaseSensitive(obj, names[i]);
            assert(cJSON_IsNumber(value) && value->valuedouble == (populated ? values[i] : 0));
        }
        cJSON_Delete(root);
    }
    snapshot = (qr_diag_t){.wake_state = 5, .last_issue = 5, .wake_cue_ms = 59};
    GET(200);
    cJSON *failed = cJSON_Parse(req.reply);
    cJSON *details = cJSON_GetObjectItemCaseSensitive(failed, "diagnostics");
    assert(cJSON_GetObjectItemCaseSensitive(details, "output_hz")->valueint == 0);
    assert(cJSON_GetObjectItemCaseSensitive(details, "wake_state")->valueint == 5);
    assert(cJSON_GetObjectItemCaseSensitive(details, "last_issue")->valueint == 5);
    assert(cJSON_GetObjectItemCaseSensitive(details, "wake_cue_ms")->valueint == 59);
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
    assert(!strcmp(app.ap_ssid, "test-ap-unchanged") && !strcmp(app.ap_password, "test-ap-private"));
    assert(!strcmp(app.ap_behavior, "keep"));
}

#define ROUTER "\"wifi_ssid\":\"Home\",\"wifi_password\":\"dummy-for-test\""
#define HOTSPOT "\"ap_ssid\":\"Setup\",\"ap_password\":\"test-ap-private\""
#define AP_ONLY "{\"mode\":\"ap\"," HOTSPOT ",\"confirm_ap_only\":true}"

static void test_wifi_modes(void)
{
    unsigned before = wifi_saves;
    SAVE_WIFI("{\"mode\":\"sta\"," ROUTER "}", 200);
    assert(!strcmp(app.wifi_ssid, "Home") && !strcmp(app.ap_behavior, "close_on_sta"));
    assert(!strcmp(app.ap_ssid, "test-ap-unchanged") && !strcmp(app.ap_password, "test-ap-private"));
    SAVE_WIFI(WIFI("Guest", ""), 200);
    assert(!strcmp(app.ap_behavior, "close_on_sta") && !strcmp(app.ap_ssid, "test-ap-unchanged"));
    SAVE_WIFI("{\"mode\":\"apsta\"," ROUTER "," HOTSPOT "}", 200);
    assert(!strcmp(app.wifi_ssid, "Home") && !strcmp(app.wifi_password, "dummy-for-test"));
    assert(!strcmp(app.ap_ssid, "Setup") && !strcmp(app.ap_password, "test-ap-private"));
    assert(!strcmp(app.ap_behavior, "keep") && wifi_saves == before + 3);

    const char *bad[] = {
        "{\"mode\":null," ROUTER "}", "{\"mode\":\"off\"," ROUTER "}",
        "{\"mode\":\"sta\",\"mode\":\"ap\"," ROUTER "}", "{\"mode\":\"sta\"," HOTSPOT "}",
        "{\"mode\":\"sta\"," ROUTER ",\"confirm_ap_only\":true}",
        "{\"mode\":\"sta\",\"wifi_ssid\":\"Home\",\"wifi_password\":\"1234567\"}",
        "{\"mode\":\"sta\",\"wifi_ssid\":\"A\\nB\",\"wifi_password\":\"\"}",
        "{\"mode\":\"apsta\"," ROUTER "}", "{\"mode\":\"apsta\"," HOTSPOT "}",
        "{\"mode\":\"apsta\"," ROUTER ",\"ap_ssid\":\"Home\",\"ap_password\":\"12345678\"}",
        "{\"mode\":\"apsta\"," ROUTER ",\"ap_ssid\":\"Setup\",\"ap_password\":\"\"}",
        "{\"mode\":\"apsta\"," ROUTER ",\"ap_ssid\":\"Setup\",\"ap_ssid\":\"Other\"}",
        "{\"mode\":\"ap\"," HOTSPOT "}", "{\"mode\":\"ap\"," HOTSPOT ",\"confirm_ap_only\":false}",
        "{\"mode\":\"ap\"," HOTSPOT ",\"confirm_ap_only\":\"true\"}",
        "{\"mode\":\"ap\"," HOTSPOT ",\"confirm_ap_only\":1}",
        "{\"mode\":\"ap\"," HOTSPOT ",\"confirm_ap_only\":true,\"confirm_ap_only\":true}",
        "{\"mode\":\"ap\"," HOTSPOT ",\"confirm_ap_only\":true," ROUTER "}",
        "{\"mode\":\"ap\",\"ap_ssid\":\"\",\"ap_password\":\"12345678\",\"confirm_ap_only\":true}",
        "{\"mode\":\"ap\",\"ap_ssid\":\"Setup\",\"ap_password\":\"1234567\",\"confirm_ap_only\":true}",
        "{\"mode\":\"ap\",\"ap_ssid\":\"Setup\",\"ap_password\":\"1234\\u00005678\",\"confirm_ap_only\":true}",
        "{\"mode\":\"ap\",\"ap_ssid\":\"123456789012345678901234567890123\","
        "\"ap_password\":\"12345678\",\"confirm_ap_only\":true}",
        "{\"mode\":\"ap\",\"ap_ssid\":\"Setup\",\"confirm_ap_only\":true,"
        "\"ap_password\":\"1234567890123456789012345678901234567890123456789012345678901234\"}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) SAVE_WIFI(bad[i], 400);
    fault = READ_ERROR;
    SAVE_WIFI(AP_ONLY, 500);
    fault = WRITE_ERROR;
    SAVE_WIFI(AP_ONLY, 500);
    fault = NO_FAULT;
    assert(wifi_saves == before + 3 && !strcmp(app.wifi_ssid, "Home") && !strcmp(app.ap_ssid, "Setup"));
    SAVE_WIFI(AP_ONLY, 200);
    assert(!memcmp(app.wifi_ssid, (char[sizeof(app.wifi_ssid)]){0}, sizeof(app.wifi_ssid)));
    assert(!memcmp(app.wifi_password, (char[sizeof(app.wifi_password)]){0}, sizeof(app.wifi_password)));
    assert(!strcmp(app.ap_ssid, "Setup") && !strcmp(app.ap_behavior, "keep"));
    SAVE_WIFI("{\"mode\":\"ap\",\"ap_ssid\":\"12345678901234567890123456789012\","
              "\"ap_password\":\"12345678\",\"confirm_ap_only\":true}", 200);
    assert(wifi_saves == before + 5 && strlen(app.ap_ssid) == 32 && strlen(app.ap_password) == 8);
}

#define SCAN(body, wanted) request(WIFI_SCAN, body, "application/json", wanted)

#define PROFILE(body, wanted) request(PROFILE_POST, body, "application/json", wanted)
#define READ_ACTIVE "{\"op\":\"read\"}"
#define PROFILE_FIELDS(slot, rev, activate, relation, memory, care) \
    "{\"op\":\"save\",\"slot\":" slot ",\"revision\":" rev ",\"activate\":" activate \
    ",\"soul\":\"shared-note\",\"relation\":\"" relation "\",\"care\":\"" care "\",\"memory1\":\"" memory \
    "\",\"memory2\":\"\",\"memory3\":\"\",\"memory4\":\"\""
#define PROFILE_CARE(slot, rev, activate, relation, memory, care) \
    PROFILE_FIELDS(slot, rev, activate, relation, memory, care) "}"
#define STYLE_EDIT(rev, obj) PROFILE_FIELDS("0", rev, "false", "", "", "") ",\"styles\":" obj "}"
#define PROFILE_EDIT(slot, rev, activate, relation, memory) PROFILE_CARE(slot, rev, activate, relation, memory, "")
#define EDIT_SECOND PROFILE_CARE("2", "0", "false", "second-relation", "tea", "listen-first")

static void test_profiles(void)
{
    assert(routes[PROFILE_POST].handler && !profile_loads);
    qr_profile_defaults(&profile);
    strcpy(profile.people[0].relation, "first-relation");
    strcpy(profile.people[0].memories[3], "first-secret");
    request(PROFILE_POST, READ_ACTIVE, "text/plain", 400);
    char oversized[2818];
    memset(oversized, ' ', sizeof(oversized) - 1);
    oversized[sizeof(oversized) - 1] = 0;
    PROFILE(oversized, 400);
    assert(req.pos == 0);
    PROFILE("{}", 400);
    PROFILE("{\"op\":\"read\",\"slot\":-1}", 400);
    PROFILE("{\"op\":\"read\",\"slot\":1.5}", 400);
    PROFILE("{\"op\":\"read\",\"slot\":01}", 400);
    PROFILE("{\"op\":\"read\",\"slot\":1e-500}", 400);
    PROFILE("{\"op\":\"read\",\"slot\":4}", 400);
    PROFILE("{\"op\":\"read\",\"slot\":\"1\"}", 400);
    PROFILE("{\"op\":\"read\",\"slot\":1,\"slot\":2}", 400);
    PROFILE("{\"op\":\"read\",\"other\":true}", 400);
    PROFILE("{\"op\":\"read\",\"slot\":{}}", 400);
    PROFILE("{\"op\":\"save\",\"slot\":1}", 400);
    assert(!profile_loads);
    PROFILE(READ_ACTIVE, 200);
    assert(strstr(req.reply, "\"slot\":1") && strstr(req.reply, "first-secret"));
    assert(!strstr(req.reply, "\"name\":") &&
           strstr(req.reply, "\"styles\":{\"Momo\":\"\",\"Cici\":\"\",\"Tina\":\"\"}"));
    PROFILE("{\"op\":\"read\",\"slot\":3}", 200);
    assert(strstr(req.reply, "\"slot\":3") && !strstr(req.reply, "first-"));
    PROFILE(PROFILE_EDIT("0", "0", "true", "no", ""), 400);
    PROFILE(PROFILE_EDIT("0", "0", "true", "", "no"), 400);
    PROFILE(PROFILE_CARE("0", "0", "true", "", "", "private"), 400);
    PROFILE(PROFILE_CARE("2", "0", "true", "", "", "hidden\\u202etext"), 400);
    PROFILE(PROFILE_EDIT("2", "0", "1", "", ""), 400);
    PROFILE(PROFILE_EDIT("2", "4294967296", "true", "", ""), 400);
    PROFILE(PROFILE_EDIT("2", "-1", "true", "", ""), 400);
    PROFILE(PROFILE_EDIT("2", "0", "true", "bad\\nrelation", ""), 400);
    PROFILE(PROFILE_EDIT("2", "0", "true", "", "bad\\u0000tail"), 400);
    PROFILE(PROFILE_EDIT("2", "0", "true", "", "bad\\ntail"), 400);
    PROFILE(PROFILE_FIELDS("1", "0", "true", "", "", "") ",\"name\":\"unused\"}", 400);
    PROFILE(STYLE_EDIT("0", "null"), 400);
    PROFILE(STYLE_EDIT("0", "[]"), 400);
    PROFILE(STYLE_EDIT("0", "{\"Momo\":\"a\",\"Cici\":\"b\"}"), 400);
    PROFILE(STYLE_EDIT("0", "{\"Momo\":\"a\",\"Momo\":\"b\",\"Tina\":\"c\"}"), 400);
    PROFILE(STYLE_EDIT("0", "{\"Momo\":\"a\",\"Cici\":\"b\",\"tina\":\"c\"}"), 400);
    PROFILE(STYLE_EDIT("0", "{\"Momo\":\"a\",\"Cici\":true,\"Tina\":\"c\"}"), 400);
    PROFILE(STYLE_EDIT("0", "{\"Momo\":\"a\",\"Cici\":\"b\",\"Tina\":{}}"), 400);
    PROFILE(STYLE_EDIT("0", "{\"Momo\":\"a\\u0000b\",\"Cici\":\"b\",\"Tina\":\"c\"}"), 400);
    PROFILE(STYLE_EDIT("0", "{\"Momo\":\"a\",\"Cici\":\"b\",\"Tina\":\"c\\n\"}"), 400);
    PROFILE(STYLE_EDIT("0", "{\"Momo\":\"a\",\"Cici\":\"b\",\"Tina\":\"c\",\"extra\":\"\"}"), 400);
    PROFILE(STYLE_EDIT("0", "{\"Momo\":\"a\",\"Cici\":\"b\",\"Tina\":\"c\"},\"styles\":null"), 400);
    voice_state = "ready";
    PROFILE(EDIT_SECOND, 503);
    voice_state = "sleeping";
    assert(http_server_config_try_lock());
    PROFILE(EDIT_SECOND, 503);
    http_server_config_unlock();
    load_result = QR_PROFILE_ERROR;
    PROFILE(READ_ACTIVE, 500);
    PROFILE(EDIT_SECOND, 500);
    load_result = QR_PROFILE_OK;
    save_result = QR_PROFILE_CONFLICT;
    PROFILE(EDIT_SECOND, 409);
    save_result = QR_PROFILE_BUSY;
    PROFILE(EDIT_SECOND, 503);
    save_result = QR_PROFILE_ERROR;
    PROFILE(EDIT_SECOND, 500);
    save_result = QR_PROFILE_OK;
    assert(!profile.revision && profile.active == 1 && !profile.people[1].relation[0]);
    strcpy(profile.people[1].memories[4], "retained-five");
    strcpy(profile.people[1].memories[9], "retained-ten");
    PROFILE(EDIT_SECOND, 200);
    assert(!strcmp(profile.people[1].memories[4], "retained-five") &&
           !strcmp(profile.people[1].memories[9], "retained-ten") &&
           !strstr(req.reply, "retained-"));
    assert(profile.revision == 1 && profile.active == 1 && strstr(req.reply, "second-relation"));
    assert(strstr(req.reply, "\"memory1\":\"tea\"") && !strstr(req.reply, "first-"));
    assert(strstr(req.reply, "\"care\":\"listen-first\"") && !strcmp(profile.people[1].care, "listen-first"));
    PROFILE(EDIT_SECOND, 409);
    PROFILE(PROFILE_EDIT("0", "1", "true", "", ""), 200);
    PROFILE(READ_ACTIVE, 200);
    assert(profile.active == 0 && strstr(req.reply, "shared-note") && !strstr(req.reply, "first-") &&
           !strstr(req.reply, "second-") && !strstr(req.reply, "tea") && !strstr(req.reply, "listen-first"));
    assert(!strcmp(profile.people[0].memories[3], "first-secret") &&
           !strcmp(profile.people[1].relation, "second-relation"));
    PROFILE(PROFILE_EDIT("2", "2", "true", "second-relation", ""), 200);
    assert(profile.active == 2 && !profile.people[1].memories[0][0]);
    unsigned before = profile_loads;
    GET(200);
    assert(profile_loads == before && !strstr(req.reply, "shared-note") && !strstr(req.reply, "second-relation"));
    httpd_req_t status = {.method = HTTP_GET, .handle = &tls_server};
    assert(status_route.handler(&status) == ESP_OK && status.status == 200 && profile_loads == before);
    assert(!strstr(status.reply, "shared-note") && !strstr(status.reply, "second-relation"));

    PROFILE(STYLE_EDIT("3", "{\"Momo\":\"轻松\",\"Cici\":\"从容\",\"Tina\":\"明快\"}"), 200);
    assert(profile.revision == 4 && profile.active == 2 && !strcmp(profile.styles[0], "轻松"));
    PROFILE(PROFILE_EDIT("0", "4", "false", "", ""), 200); /* styles omitted */
    PROFILE(READ_ACTIVE, 200);
    assert(strstr(req.reply, "\"styles\":{\"Momo\":\"轻松\",\"Cici\":\"从容\",\"Tina\":\"明快\"}"));
    assert(strstr(req.reply, "second-relation") && !strstr(req.reply, "first-"));
    PROFILE(STYLE_EDIT("5", "{\"Momo\":\"\",\"Cici\":\"\",\"Tina\":\"\"}"), 200);
    assert(profile.revision == 6 && !profile.styles[0][0] && !profile.styles[1][0] && !profile.styles[2][0]);

    /* All bytes require escaping, even the fourth full-size memory. */
    profile.revision = UINT32_MAX - 1;
    cJSON *full = cJSON_CreateObject();
    assert(full && cJSON_AddStringToObject(full, "op", "save") && cJSON_AddNumberToObject(full, "slot", 3) &&
           cJSON_AddNumberToObject(full, "revision", profile.revision) && cJSON_AddBoolToObject(full, "activate", false));
    const char *keys[] = {"relation", "care", "soul", "memory1", "memory2", "memory3", "memory4"};
    const size_t limits[] = {120, 96, 240, 128, 128, 128, 128};
    for (size_t i = 0; i < sizeof(limits) / sizeof(limits[0]); ++i) {
        char value[241];
        memset(value, '"', limits[i]);
        value[i] = '\\';
        value[limits[i]] = '\0';
        assert(cJSON_AddStringToObject(full, keys[i], value));
    }
    cJSON *styles = cJSON_AddObjectToObject(full, "styles");
    assert(styles);
    for (unsigned i = 0; i < QR_STYLE_COUNT; ++i) {
        char value[98];
        memset(value, '\\', 97);
        value[97] = 0;
        value[i] = '"';
        assert(cJSON_AddStringToObject(styles, qr_style_voices[i], value));
    }
    char *payload = cJSON_PrintUnformatted(full);
    assert(payload && strlen(payload) == 2706);
    PROFILE(payload, 400);
    free(payload);
    for (unsigned i = 0; i < QR_STYLE_COUNT; ++i) {
        cJSON_GetObjectItemCaseSensitive(styles, qr_style_voices[i])->valuestring[96] = 0;
    }
    payload = cJSON_PrintUnformatted(full);
    assert(payload && strlen(payload) == 2700);
    PROFILE(payload, 200);
    assert(strlen(profile.people[2].care) == 96 && strlen(profile.soul) == 240 && profile.active == 2);
    assert(strlen(req.reply) == 2682 && profile.revision == UINT32_MAX);
    for (unsigned i = 0; i < 4; ++i) assert(strlen(profile.people[2].memories[i]) == 128);
    for (unsigned i = 0; i < QR_STYLE_COUNT; ++i) {
        assert(strlen(profile.styles[i]) == 96 && profile.styles[i][i] == '"');
    }
    cJSON_Delete(full);
    free(payload);
    profile.revision = UINT64_C(9007199254740993);
    PROFILE(READ_ACTIVE, 200);
    assert(strstr(req.reply, "\"revision\":\"9007199254740993\""));
    PROFILE(PROFILE_EDIT("2", "\"9007199254740992\"", "true", "", ""), 409);
    PROFILE(PROFILE_EDIT("2", "\"9007199254740993\"", "true", "", ""), 200);
    assert(profile.revision == UINT64_C(9007199254740994));
    assert(!strcmp(profile.people[1].memories[9], "retained-ten"));
    voice_state = "standby";
}

static void test_wifi_scan(void)
{
    unsigned before = wifi_saves;
    assert(routes[WIFI_SCAN].handler && !scan_calls);
    SCAN("", 400);
    SCAN("[]", 400);
    SCAN("{\"scan\":true}", 400);
    request(WIFI_SCAN, "{}", "text/plain", 400);
    assert(http_server_config_try_lock());
    SCAN("{}", 500);
    http_server_config_unlock();
    voice_state = "ready";
    SCAN("{}", 500);
    voice_state = "connecting";
    SCAN("{}", 500);
    voice_state = "unknown";
    SCAN("{}", 500);
    voice_state = "error";
    running_model = QR_DEFAULT_MODEL;
    SCAN("{}", 500);
    running_model = "";
    voice_state = "disabled";
    status_fail = true;
    SCAN("{}", 500);
    status_fail = false;
    network_off = true;
    SCAN("{}", 500);
    network_off = false;
    assert(!scan_calls);
    SCAN("{}", 200);
    assert(!strcmp(req.reply, "{\"networks\":[{\"ssid\":\"Guest\",\"rssi\":-44,\"secure\":true},"
                             "{\"ssid\":\"Cafe \xe4\xb8\xad\",\"rssi\":-60,\"secure\":false},"
                             "{\"ssid\":\"1234567890123456789012345678901\",\"rssi\":-70,\"secure\":false}]}"));
    voice_state = "sleeping";
    scan_mode = SCAN_ERROR;
    SCAN("{}", 500);
    scan_mode = SCAN_OVERRUN;
    SCAN("{}", 500);
    scan_mode = SCAN_EMPTY;
    SCAN("{}", 200);
    assert(!strcmp(req.reply, "{\"networks\":[]}"));
    voice_state = "error";
    SCAN("{}", 200);
    voice_state = "unconfigured";
    scan_mode = SCAN_FULL;
    SCAN("{}", 200);
    cJSON *root = cJSON_Parse(req.reply);
    cJSON *networks = cJSON_GetObjectItemCaseSensitive(root, "networks");
    assert(cJSON_IsArray(networks) && cJSON_GetArraySize(networks) == 12);
    assert(strstr(req.reply, "AP23") && strstr(req.reply, "AP12") && !strstr(req.reply, "AP11"));
    cJSON_Delete(root);
    assert(scan_calls == 6 && before == wifi_saves && !commits && http_server_config_try_lock());
    http_server_config_unlock();
    voice_state = "standby";
}

static void test_saved_models(void)
{
    qr_config_t original = stored, loaded;
    unsigned before = commits;
    assert(qr_config_load(&loaded) == ESP_OK && !memcmp(&loaded, &original, sizeof(loaded)));
    const char *models[] = {LEGACY_MODEL, UNKNOWN_MODEL};
    for (size_t i = 0; i < sizeof(models) / sizeof(*models); ++i) {
        stored = original;
        strcpy(stored.model, models[i]);
        assert(qr_config_load(&loaded) == ESP_ERR_INVALID_RESPONSE); /* mismatched query */
        snprintf(stored.ws_url, sizeof(stored.ws_url), "wss://example.org/api-ws/v1/realtime?model=%s", models[i]);
        assert(qr_config_load(&loaded) == ESP_ERR_INVALID_RESPONSE);
        snprintf(stored.ws_url, sizeof(stored.ws_url), WORKSPACE "?model=%s", models[i]);
        assert(!qr_config_valid(&stored) && qr_config_save(&stored) == ESP_ERR_INVALID_ARG);
        for (int v1 = 0; v1 < 2; ++v1) {
            fault = v1 ? V1_BLOB : NO_FAULT;
            if (v1) strcpy(stored.voice + 64, original.vad_mode);
            strcpy(stored.voice, "Tina");
            assert(qr_config_load(&loaded) == ESP_OK && qr_config_valid(&loaded));
            assert(!strcmp(loaded.ws_url, original.ws_url) && !strcmp(loaded.model, QR_DEFAULT_MODEL));
            assert(!strcmp(loaded.api_key, original.api_key) && !strcmp(loaded.vad_mode, original.vad_mode));
            assert(!strcmp(loaded.voice, "Tina") && loaded.enabled);
            strcpy(stored.voice, "Cherry");
            assert(qr_config_load(&loaded) == ESP_OK && !strcmp(loaded.voice, QR_DEFAULT_VOICE));
            assert(!strcmp(stored.voice, "Cherry") && !strcmp(stored.model, models[i]) && commits == before);
            ++checks;
        }
        fault = NO_FAULT;
    }
    stored = original;
}

static void test_legacy_records(void)
{
    qr_config_t original = stored;
    unsigned before = commits;
    /* V1 packs voice[64] and vad_mode[24] into the current voice field. */
    strcpy(stored.model, LEGACY_MODEL);
    strcpy(stored.ws_url, PUBLIC_WS "?model=" LEGACY_MODEL);
    strcpy(stored.voice + 64, "server_vad");
    fault = V1_BLOB;
    GET(200);
    assert(strstr(req.reply, "\"voice\":\"Tina\"") && strstr(req.reply, "server_vad"));
    assert(strstr(req.reply, "\"model\":\"" QR_DEFAULT_MODEL "\"") && !strcmp(stored.model, LEGACY_MODEL));
    strcpy(stored.ws_url, "wss://dashscope-intl.aliyuncs.com/api-ws/v1/realtime?model=" LEGACY_MODEL);
    strcpy(stored.voice + 64, "semantic_vad");
    memset((char *)&stored + 953, 0xAD, sizeof(stored) - 953);
    GET(200);
    assert(strstr(req.reply, "\"enabled\":true") && strstr(req.reply, "semantic_vad"));
    assert(strstr(req.reply, "dashscope-intl.aliyuncs.com") && strstr(req.reply, "sk-****"));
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
    assert(strstr(req.reply, "\"voice\":\"Momo\"") && strstr(req.reply, "semantic_vad"));
    memset(stored.voice + 64, 'x', 24);
    GET(200);
    assert(strstr(req.reply, "\"recovery_required\":true") && commits == before);

    /* An obsolete private record is readable only as disabled, with no private bytes. */
    fault = NO_FAULT;
    stored = original;
    strcpy(stored.model, LEGACY_MODEL);
    strcpy(stored.ws_url, WORKSPACE "?model=" LEGACY_MODEL);
    strcpy(stored.vad_mode, "retired-mode");
    strcpy(stored.voice, "retired-voice");
    strcpy((char *)stored.reserved, "https://bucket.example.org/private-signature");
    qr_config_t loaded;
    assert(qr_config_load(&loaded) == ESP_OK && !loaded.enabled && qr_config_valid(&loaded));
    assert(!memcmp(loaded.reserved, (unsigned char[1024]){0}, sizeof(loaded.reserved)));
    assert(!strcmp(loaded.api_key, original.api_key) && !strcmp(loaded.ws_url, original.ws_url));
    GET(200);
    assert(strstr(req.reply, "\"enabled\":false") && strstr(req.reply, "\"voice\":\"Momo\""));
    assert(!strstr(req.reply, "retired-") && !strstr(req.reply, "voiceprint"));
    POST("{" FIELDS ENDPOINT "\"api_key\":\"\",\"clear_api_key\":false,\"voiceprint_url\":\"unused\"}", 400);
    POST("{" FIELDS ENDPOINT "\"api_key\":\"\",\"clear_api_key\":false,\"clear_voiceprint\":false}", 400);
    assert(stored.enabled && stored.reserved[0] && commits == before);
    fault = COMMIT_ERROR;
    POST(FORM("", "false"), 500);
    assert(stored.reserved[0] && commits == before);
    fault = NO_FAULT;
    GET(200);
    assert(strstr(req.reply, "\"enabled\":false"));
    POST(FORM("", "false"), 200);
    assert(stored.enabled && !strcmp(stored.api_key, original.api_key) && commits == before + 1);
    assert(!memcmp(stored.reserved, (unsigned char[1024]){0}, sizeof(stored.reserved)));
    assert(!strcmp(stored.model, QR_DEFAULT_MODEL) && !strcmp(stored.voice, "Tina"));

    /* Preserve the request-size boundary even after removing optional fields. */
    char body[3073];
    strcpy(body, FORM("", "false"));
    memset(body + strlen(body), ' ', sizeof(body) - 1 - strlen(body));
    body[sizeof(body) - 1] = 0;
    POST(body, 200);
    assert(commits == before + 2 && !strcmp(stored.api_key, original.api_key));
}

static esp_err_t wifi_status(http_server_wifi_status_t *status)
{
    *status = (http_server_wifi_status_t){.ap_active = !network_off, .ap_ip = "192.168.4.1"};
    return status_fail ? ESP_ERR_INVALID_STATE : ESP_OK;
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

const char *qr_status_get(char *state, size_t state_len, char *reason, size_t reason_len)
{
    assert(!http_server_ctx()->storage_readonly);
    snprintf(state, state_len, "%s", voice_state);
    if (reason && reason_len) snprintf(reason, reason_len, "offline");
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
        assert(strstr(status.reply, "\"qwen_wifi_modes\":true"));
        assert(strstr(status.reply, "\"internal\":{\"total\":400000,\"free\":200000,\"min_free\":100000,\"largest\":50000}"));
        assert(strstr(status.reply, "\"psram\":{\"total\":16777216,\"free\":8388608,\"min_free\":4194304,\"largest\":2097152}"));
    } else {
        assert(!strstr(status.reply, "\"memory\"") && !strstr(status.reply, "\"qwen_model\""));
        assert(!strstr(status.reply, "\"qwen_wifi_modes\""));
    }
    ++checks;
    ctx->storage_readonly = false;
}

static void test_model_address(void)
{
    qr_config_t original = stored;
    unsigned before = commits;
    POST(OMNI38_FORM("true", WORKSPACE "?model=stale", "", "false"), 400);
    POST(OMNI38_FORM("true", OVERSEAS, "dummy-for-test", "false"), 400);
    POST(OMNI38_FORM("true", "wss://WorkspaceId.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime",
                     "dummy-for-test", "false"), 400);
    POST(OMNI38_FORM("true", "wss://trial.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime",
                     "dummy-for-test", "false"), 400);
    assert(commits == before && !memcmp(&stored, &original, sizeof(stored)));
    strcpy(stored.ws_url, OVERSEAS "?model=" QR_DEFAULT_MODEL);
    GET(200);
    assert(strstr(req.reply, OVERSEAS) && strstr(req.reply, "sk-****"));
    assert(qr_config_save(&stored) == ESP_ERR_INVALID_ARG);
    POST(OMNI38_FORM("true", WORKSPACE, "", "false"), 400);
    POST(OMNI38_FORM("false", OVERSEAS, "", "false"), 200);
    assert(!stored.enabled && !strcmp(stored.api_key, original.api_key) && commits == before + 1);
    POST(OMNI38_FORM("true", OVERSEAS, "", "false"), 400);
    POST(OMNI38_FORM("true", WORKSPACE "?model=" QR_DEFAULT_MODEL, "dummy-for-test", "false"), 200);
    assert(stored.enabled && !strcmp(stored.ws_url, original.ws_url) && commits == before + 2);
}

static void test_workspace_and_runtime_model(void)
{
    /* Existing credentials stay bound to their original host. */
    unsigned before = commits;
    strcpy(stored.model, LEGACY_MODEL);
    strcpy(stored.ws_url, PUBLIC_WS "?model=" LEGACY_MODEL);
    qr_config_t migrated;
    assert(qr_config_load(&migrated) == ESP_OK && qr_config_needs_workspace(&migrated));
    assert(!strcmp(migrated.model, QR_DEFAULT_MODEL) && !strcmp(migrated.api_key, stored.api_key));
    assert(qr_config_save(&stored) == ESP_ERR_INVALID_ARG);
    running_model = LEGACY_MODEL;
    POST(OMNI38_FORM("true", PUBLIC_WS, "", "false"), 400);
    POST(OMNI38_FORM("true", WORKSPACE, "", "false"), 400);
    assert(commits == before && !strcmp(stored.model, LEGACY_MODEL));
    POST(OMNI38_FORM("true", WORKSPACE, "dummy-for-test", "false"), 200);
    assert(commits == before + 1 && !strcmp(stored.ws_url, WORKSPACE "?model=" QR_DEFAULT_MODEL));
    GET(200);
    assert(strstr(req.reply, "\"model\":\"qwen3.8-omni-flash-realtime\""));

    /* The live service keeps its old model until reboot. */
    httpd_req_t status = {.method = HTTP_GET, .handle = &tls_server};
    assert(status_route.handler(&status) == ESP_OK && status.status == 200);
    assert(strstr(status.reply, "\"qwen_model\":\"" LEGACY_MODEL "\""));
    assert(!strstr(status.reply, "ws-test") && !strstr(status.reply, "dummy-for-test"));
    running_model = QR_DEFAULT_MODEL;
    assert(status_route.handler(&status) == ESP_OK && strstr(status.reply, "\"qwen_model\":\"" QR_DEFAULT_MODEL "\""));
    assert(!strstr(status.reply, "api_key") && !strstr(status.reply, "ws_url"));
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

static void test_voice_choices(void)
{
    unsigned before = commits;
    POST(MODEL_FORM("true", QR_DEFAULT_MODEL, "Momo", WORKSPACE, "dummy-for-test", "false"), 200);
    assert(!strcmp(stored.voice, "Momo") && !strcmp(stored.vad_mode, "semantic_vad"));
    POST(MODEL_FORM("true", QR_DEFAULT_MODEL, "Cici", WORKSPACE, "", "false"), 200);
    assert(!strcmp(stored.voice, "Cici"));
    POST(MODEL_FORM("true", QR_DEFAULT_MODEL, "Tina", WORKSPACE, "", "false"), 200);
    assert(!strcmp(stored.voice, "Tina"));
    POST(MODEL_FORM("true", QR_DEFAULT_MODEL, "Serena", WORKSPACE, "", "false"), 400);
    POST(MODEL_FORM("true", LEGACY_MODEL, "Cici", PUBLIC_WS, "dummy-for-test", "false"), 400);
    assert(commits == before + 3 && !strcmp(stored.voice, "Tina"));
    POST(MODEL_FORM("true", LEGACY_MODEL, "Momo", WORKSPACE, "", "false"), 400);
    POST(MODEL_FORM("true", UNKNOWN_MODEL, "Tina", WORKSPACE, "", "false"), 400);
    POST(MODEL_FORM("false", LEGACY_MODEL, "Tina", WORKSPACE, "", "false"), 400);
    assert(!strcmp(stored.voice, "Tina") && !strcmp(stored.model, QR_DEFAULT_MODEL));
    /* Legacy voices can be read safely, but cannot be submitted again. */
    strcpy(stored.voice, "Serena");
    GET(200);
    assert(strstr(req.reply, "\"voice\":\"Momo\"") && commits == before + 3);
    assert(!strcmp(stored.voice, "Serena"));
    POST(MODEL_FORM("true", QR_DEFAULT_MODEL, "Serena", WORKSPACE, "", "false"), 400);
    POST(MODEL_FORM("true", QR_DEFAULT_MODEL, "Tina", WORKSPACE, "", "false"), 200);
    assert(commits == before + 4 && !strcmp(stored.voice, "Tina") && !strcmp(stored.model, QR_DEFAULT_MODEL));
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
    assert(!routes[HTTP_GET].handler && !routes[HTTP_POST].handler && !routes[WIFI_POST].handler &&
           !routes[WIFI_SCAN].handler && !routes[PROFILE_POST].handler);
    ++checks;
    assert(http_server_register_qwen_routes(&tls_server) == ESP_OK);
    ++checks;
    GET(200);
    assert(strstr(req.reply, "\"enabled\":false") && !strstr(req.reply, "****"));
    assert(strstr(req.reply, "\"model\":\"qwen3.8-omni-flash-realtime\""));
    assert(strstr(req.reply, QR_DEFAULT_WS_URL) && strstr(req.reply, "\"voice\":\"Momo\"") &&
           strstr(req.reply, "\"vad_mode\":\"semantic_vad\""));
    test_diagnostics();
    test_wifi();
    test_wifi_modes();
    test_wifi_scan();
    test_profiles();
    POST(OMNI38_FORM("true", PUBLIC_WS, "dummy-for-test", "false"), 400);
    assert(!has_record && !commits);
    POST(FORM("dummy-for-test", "false"), 200);
    assert(strstr(req.reply, "sk-****"));
    assert(stored.enabled && !strcmp(stored.ws_url, WORKSPACE "?model=" QR_DEFAULT_MODEL) && !qr_config_needs_workspace(&stored));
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
    test_saved_models();
    test_legacy_records();
    test_model_address();
    test_workspace_and_runtime_model();
    test_voice_choices();
    printf("Qwen HTTP/NVS: %u/%u checks PASS, %u commits\n", checks, checks, commits);
    return 0;
}

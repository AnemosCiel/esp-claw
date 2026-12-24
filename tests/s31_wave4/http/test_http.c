/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "http_server_priv.h"
#include "nvs.h"

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "http4 failed at line %d\n", __LINE__); abort(); } } while (0)

static int tls, plain;
static http_server_ctx_t ctx;
static httpd_uri_t routes[8];
static unsigned registered, fail_route = 99;
static char response[16384];
static bool no_store, json_type;
static int fail_calloc;
static void *checked_calloc(size_t n, size_t bytes)
{
    return fail_calloc && !--fail_calloc ? NULL : calloc(n, bytes);
}

/* Include the real route and serializer units, with only the transport and
 * allocation faults supplied here. No request or response data is logged. */
#define calloc checked_calloc
#include "http_server_qwen_api.c"
#undef calloc

enum { HTTPD_SOCK_ERR_TIMEOUT = -2, ESP_ERR_TIMEOUT = -3, ESP_FAIL = -4 };
static esp_err_t httpd_resp_set_type(httpd_req_t *req, const char *type)
{
    assert(req);
    json_type = !strcmp(type, "application/json");
    return ESP_OK;
}
static esp_err_t httpd_resp_sendstr(httpd_req_t *req, const char *text)
{
    assert(strlen(text) < sizeof(response));
    strcpy(response, text);
    req->status = 200;
    return ESP_OK;
}
#define httpd_resp_send_chunk httpd_resp_send
#define strlcpy(dst,src,cap) snprintf(dst,cap,"%s",src)
#include "http_server_json.c"
#include "http_server_status_api.c"

bool http_server_qwen_tls_ready(void) { return true; }
void heap_caps_get_info(multi_heap_info_t *stats, uint32_t caps) { assert(stats && caps); }
size_t heap_caps_get_total_size(uint32_t caps) { assert(caps); return 4096; }
static esp_err_t wifi_status(http_server_wifi_status_t *s)
{
    *s = (http_server_wifi_status_t){.ip="", .ap_ssid="", .ap_ip="", .wifi_mode=""};
    return ESP_OK;
}

http_server_ctx_t *http_server_ctx(void) { return &ctx; }
void *httpd_get_global_transport_ctx(httpd_handle_t handle) { return handle == &tls ? handle : NULL; }
esp_err_t httpd_register_uri_handler(httpd_handle_t handle, const httpd_uri_t *route)
{
    assert(handle == &tls && registered < 8);
    if (registered == fail_route) return ESP_ERR_NO_MEM;
    routes[registered++] = *route;
    return ESP_OK;
}
esp_err_t httpd_resp_set_status(httpd_req_t *r, const char *s) { r->status = atoi(s); return ESP_OK; }
esp_err_t httpd_resp_set_hdr(httpd_req_t *r, const char *key, const char *value)
{
    assert(r);
    if (!strcmp(key, "Cache-Control")) no_store = strstr(value, "no-store") != NULL;
    return ESP_OK;
}
esp_err_t httpd_resp_send(httpd_req_t *r, const char *p, int len)
{
    assert(r && !p && !len);
    return ESP_OK;
}
esp_err_t httpd_resp_send_err(httpd_req_t *r, int status, const char *error)
{
    assert(error);
    r->status = status;
    return ESP_OK;
}
esp_err_t httpd_resp_send_500(httpd_req_t *r) { r->status = 500; return ESP_OK; }
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *r, const char *name, char *dst, size_t size)
{
    assert(!strcmp(name, "Content-Type"));
    if (!r->type || strlen(r->type) >= size) return ESP_FAIL;
    strcpy(dst, r->type);
    return ESP_OK;
}
int httpd_req_recv(httpd_req_t *r, char *dst, size_t len)
{
    if (!r->body) return -1;
    if (len > 13) len = 13;
    memcpy(dst, r->body + r->pos, len);
    r->pos += len;
    return (int)len;
}

static const char *voice = "standby";
static qr_profile_t profile;
static qr_profile_result_t save_result, load_result;
static qr_volume_state_t volume = {100, false, true};
static bool fail_volume;
static unsigned volume_sets;
qr_volume_state_t qr_volume_get(void) { return volume; }
bool qr_volume_set_guarded(int level, int muted, bool (*current)(void *), void *ctx_arg)
{
    assert(!current && !ctx_arg && level >= -1 && level <= 100 && muted >= -1 && muted <= 1);
    ++volume_sets;
    if (fail_volume) return false;
    if (level >= 0) volume.level = level;
    if (muted >= 0) volume.muted = muted;
    volume.saved = false;
    return true;
}
qr_profile_result_t qr_profile_load(qr_profile_t *p) { *p = profile; return load_result; }
qr_profile_result_t qr_profile_save_web(qr_profile_t *p, bool idle)
{
    assert(idle == !strcmp(voice, "standby"));
    assert(p->revision == profile.revision && qr_profile_valid(p));
    if (save_result) return save_result;
    ++p->revision;
    profile = *p;
    return QR_PROFILE_OK;
}
const char *qr_status_get(char *state, size_t n, char *reason, size_t cap)
{
    if (reason && cap) reason[0] = 0;
    snprintf(state, n, "%s", voice);
    return "running";
}
static qr_config_t saved;
static unsigned reads, writes;
static char active_id[257];
void qr_diag_snapshot(qr_diag_t *d, qr_interrupt_totals_t *t)
{
    *d = (qr_diag_t){0};
    *t = (qr_interrupt_totals_t){0};
}
void qr_service_profile_saved(uint64_t revision) { assert(revision == profile.revision); }
void qr_service_settings(const qr_config_t *cfg, qr_settings_status_t *out)
{
    *out = (qr_settings_status_t){.voice="Momo", .vad_mode="semantic_vad", .idle_seconds=15,
                                  .wake_pending=cfg && (cfg->idle_seconds != 15 || cfg->default_city[0] ||
                                                        strcmp(cfg->custom_voice, active_id))};
    strcpy(out->custom_voice, active_id);
}
esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *out)
{
    assert(!strcmp(name, "qwen_rt"));
    *out = mode;
    return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t handle, const char *name, void *out, size_t *size)
{
    assert(handle == NVS_READONLY && !strcmp(name, "settings_v1") && *size == 2041);
    memcpy(out, &saved, *size);
    ++reads;
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *name, const void *data, size_t size)
{
    assert(handle == NVS_READWRITE && !strcmp(name, "settings_v1") && size == 2041);
    memcpy(&saved, data, size);
    ++writes;
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t handle) { assert(handle == NVS_READWRITE); return ESP_OK; }
void nvs_close(nvs_handle_t handle) { assert(handle == NVS_READONLY || handle == NVS_READWRITE); }
esp_err_t app_config_validate_wifi(const app_config_t *a, const char **m) { (void)a; (void)m; abort(); }
esp_err_t wifi_manager_scan_aps(wifi_manager_scan_record_t *a, uint16_t n, uint16_t *c)
{
    (void)a; (void)n; (void)c; abort();
}

enum { PROFILE = 4, GET_VOLUME, POST_VOLUME, POST_PROBE };
static int call(unsigned id, const char *body, size_t size, const char *type)
{
    httpd_req_t req = {.method = routes[id].method, .handle = &tls, .body = body, .content_len = size, .type = type};
    response[0] = 0;
    no_store = json_type = false;
    esp_err_t err = routes[id].handler(&req);
    assert(err == ESP_OK || (err == ESP_ERR_NO_MEM && req.status == 500));
    if (req.status == 200) assert(no_store && json_type && response[0]);
    if (req.status == 409) assert(no_store);
    return req.status;
}
static int request(unsigned id, const char *body)
{
    return call(id, body, strlen(body), "application/json; charset=UTF-8");
}

static void test_routes(void)
{
    CHECK(http_server_register_qwen_routes(&plain) == ESP_ERR_INVALID_ARG);
    ctx.storage_readonly = true;
    CHECK(http_server_register_qwen_routes(&tls) == ESP_ERR_INVALID_STATE && !registered);
    ctx.storage_readonly = false;
    for (fail_route = 4; fail_route < 8; ++fail_route) {
        registered = 0;
        CHECK(http_server_register_qwen_routes(&tls) == ESP_ERR_NO_MEM && registered == fail_route);
    }
    registered = 0;
    CHECK(http_server_register_qwen_routes(&tls) == ESP_OK && registered == 8);
    CHECK(!strcmp(routes[PROFILE].uri, "/api/qwen/profile") && routes[PROFILE].method == HTTP_POST);
    CHECK(!strcmp(routes[GET_VOLUME].uri, "/api/qwen/volume") && routes[GET_VOLUME].method == HTTP_GET);
    CHECK(!strcmp(routes[POST_PROBE].uri, "/api/qwen/test-connection") && routes[POST_PROBE].method == HTTP_POST);
    CHECK(!strcmp(routes[POST_VOLUME].uri, "/api/qwen/volume") && routes[POST_VOLUME].method == HTTP_POST);
}

static void test_volume(void)
{
    voice = "speaking";
    CHECK(request(GET_VOLUME, "") == 200 && !strcmp(response, "{\"level\":100,\"muted\":false,\"saved\":true}"));
    CHECK(request(GET_VOLUME, "{}") == 400);
    CHECK(request(POST_VOLUME, "{\"muted\":true}") == 200 &&
          !strcmp(response, "{\"level\":100,\"muted\":true,\"saved\":false}"));
    CHECK(request(POST_VOLUME, "{\"level\":0}") == 200 && volume.muted && !volume.level);
    CHECK(request(POST_VOLUME, "{\"level\":100,\"muted\":false}") == 200 && !volume.muted && volume.level == 100);
    const char *bad[] = {
        "{}", "null", "[]", "{\"level\":-1}", "{\"level\":101}", "{\"level\":1.0}",
        "{\"level\":1e1}", "{\"level\":false}", "{\"level\":\"1\"}", "{\"muted\":1}",
        "{\"muted\":null}", "{\"muted\":true,\"saved\":true}", "{\"level\":1,\"le\\u0076el\":2}",
        "{\"level\\u0000\":1}", "{\"level\":1}{}", "{\"level\":0,\"muted\":\"false\"}"
    };
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); ++i) CHECK(request(POST_VOLUME, bad[i]) == 400);
    CHECK(call(POST_VOLUME, "{\"level\":1}", 11, "text/plain") == 400);
    CHECK(call(POST_VOLUME, NULL, 257, "application/json") == 400);
    CHECK(volume_sets == 3);
    fail_volume = true;
    CHECK(request(POST_VOLUME, "{\"level\":50}") == 500 && volume.level == 100);
    voice = "standby";
}

#define SAVE(slot,rev) "{\"op\":\"save\",\"slot\":" slot ",\"activate\":false,\"revision\":" rev \
                       ",\"soul\":\"\",\"relation\":\"\",\"care\":\"\"," \
                       "\"memory1\":\"\",\"memory2\":\"\",\"memory3\":\"\",\"memory4\":\"\""
#define TAIL ",\"memory5\":\"five\",\"memory6\":\"\",\"memory7\":\"\",\"memory8\":\"\",\"memory9\":\"\",\"memory10\":\"ten\""
#define SOURCE ",\"sourceSlot\":2"
#define READ "{\"op\":\"read\"}"

static void test_profile(void)
{
    qr_profile_defaults(&profile);
    strcpy(profile.people[0].relation, "other");
    CHECK(request(PROFILE, READ) == 200 && strstr(response, "\"revision\":\"0\""));
    CHECK(request(PROFILE, "{\"op\":\"read\",\"slot\":0}") == 200 &&
          strstr(response, "\"slot\":0") && !strstr(response, "other"));
    CHECK(request(PROFILE, SAVE("2","\"0\"") SOURCE TAIL "}") == 200);
    CHECK(strstr(response, "\"memory5\":\"five\"") && strstr(response, "\"memory10\":\"ten\"") &&
          strstr(response, "\"memory9\":\"\"") && !strstr(response, "other"));
    CHECK(request(PROFILE, SAVE("2","1") "}") == 200 && profile.revision == 2 && profile.active == 1);
    CHECK(!strcmp(profile.people[1].memories[4], "five") && !strcmp(profile.people[1].memories[9], "ten"));
    CHECK(request(PROFILE, SAVE("0","2") "}") == 200 && !strstr(response, "other") && !strstr(response, "five"));
    CHECK(request(PROFILE, SAVE("1","3") SOURCE TAIL "}") == 409);
    CHECK(request(PROFILE, SAVE("2","2") SOURCE TAIL "}") == 409);
    CHECK(request(PROFILE, SAVE("2","3") TAIL "}") == 400);
    CHECK(request(PROFILE, SAVE("2","3") ",\"sourceSlot\":null" TAIL "}") == 400);
    CHECK(request(PROFILE, SAVE("2","3") ",\"sourceSlot\":0}") == 409);
    CHECK(request(PROFILE, SAVE("2","3") ",\"memory5\":\"\"}") == 400);
    CHECK(request(PROFILE, SAVE("0","3") ",\"sourceSlot\":0" TAIL "}") == 400);
    CHECK(request(PROFILE, SAVE("2","3") SOURCE TAIL ",\"unknown\":0}") == 400);
    CHECK(request(PROFILE, SAVE("2","3") SOURCE TAIL ",\"memory\\u0031\":\"\"}") == 400);
    CHECK(request(PROFILE, SAVE("2","\"03\"") "}") == 400);
    CHECK(request(PROFILE, SAVE("2","\"18446744073709551616\"") "}") == 400);
    CHECK(request(PROFILE, SAVE("2","9007199254740993") "}") == 400);
    CHECK(request(PROFILE, SAVE("2","3.0") "}") == 400);
    CHECK(request(PROFILE, SAVE("2","3") ",\"styles\":{\"Momo\":\"\",\"Tina\":\"\",\"Cici\":1}}") == 400);
    CHECK(request(PROFILE, "{\"op\":\"read\",\"slot\":4}") == 400);
    CHECK(request(PROFILE, "{\"op\":\"read\",\"slot\":true}") == 400);
    CHECK(request(PROFILE, "{\"op\":\"read\\u0000\"}") == 400);
    CHECK(request(PROFILE, "{\"op\":\"read\xc0\x80\"}") == 400);
    const char nul[] = READ "\0 ";
    CHECK(call(PROFILE, nul, sizeof(nul)-1, "application/json") == 400);
    CHECK(call(PROFILE, NULL, 16385, "application/json") == 400);
    CHECK(call(PROFILE, NULL, 13, "application/json") == 400);
    voice = "listening";
    save_result = QR_PROFILE_BUSY;
    CHECK(request(PROFILE, SAVE("2","3") "}") == 409);
    voice = "standby";
    CHECK(request(PROFILE, SAVE("2","3") "}") == 409);
    save_result = QR_PROFILE_CONFLICT;
    CHECK(request(PROFILE, SAVE("2","3") "}") == 409);
    save_result = QR_PROFILE_INVALID;
    CHECK(request(PROFILE, SAVE("2","3") SOURCE TAIL "}") == 400 && profile.revision == 3);
    save_result = QR_PROFILE_OK;
    CHECK(profile.revision == 3 && !strcmp(profile.people[0].relation, "other"));
    voice = "listening";
    CHECK(request(PROFILE, SAVE("2","3") ",\"styles\":{\"Momo\":\"new\",\"Tina\":\"\",\"Cici\":\"\"}}") == 200);
    CHECK(!strcmp(profile.styles[0], "new") && profile.revision == 4);
    voice = "standby";
    profile.revision = UINT32_MAX;
    CHECK(request(PROFILE, SAVE("2","4294967295") "}") == 200 &&
          strstr(response, "\"revision\":\"4294967296\""));
    CHECK(request(PROFILE, SAVE("2","4294967296") "}") == 400);
    CHECK(request(PROFILE, "{\"op\":\"save\",\"slot\":0,\"sourceSlot\":0,\"activate\":true,"
          "\"revision\":\"4294967296\",\"soul\":\"\",\"relation\":\"\",\"care\":\"\","
          "\"memory1\":\"\",\"memory2\":\"\",\"memory3\":\"\",\"memory4\":\"\","
          "\"memory5\":\"\",\"memory6\":\"\",\"memory7\":\"\",\"memory8\":\"\","
          "\"memory9\":\"\",\"memory10\":\"\"}") == 200 && !profile.active);
    CHECK(request(PROFILE, READ) == 200 && strstr(response, "\"slot\":0") &&
          !strstr(response, "five") && !strstr(response, "other"));
    CHECK(!strcmp(profile.people[1].memories[9], "ten"));
    profile.revision = UINT64_MAX - 1;
    CHECK(request(PROFILE, SAVE("2","\"18446744073709551614\"") SOURCE TAIL "}") == 200);
    CHECK(strstr(response, "\"revision\":\"18446744073709551615\""));
    load_result = QR_PROFILE_ERROR;
    CHECK(request(PROFILE, READ) == 500);
    load_result = QR_PROFILE_OK;
}

static void fill(cJSON *obj, const char *name, size_t bytes, unsigned index)
{
    char value[241];
    assert(bytes < sizeof(value));
    memset(value, '"', bytes);
    value[index] = '\\';
    value[bytes] = 0;
    assert(cJSON_AddStringToObject(obj, name, value));
}

static void test_capacity(void)
{
    profile.revision = UINT64_C(9007199254740993);
    cJSON *obj = cJSON_CreateObject();
    assert(cJSON_AddStringToObject(obj, "op", "save") && cJSON_AddNumberToObject(obj, "slot", 3) &&
           cJSON_AddNumberToObject(obj, "sourceSlot", 3) && cJSON_AddBoolToObject(obj, "activate", true) &&
           cJSON_AddStringToObject(obj, "revision", "9007199254740993"));
    fill(obj, "soul", 240, 0);
    fill(obj, "relation", 120, 0);
    fill(obj, "care", 96, 0);
    cJSON *styles = cJSON_AddObjectToObject(obj, "styles");
    for (unsigned i = 0; i < 3; ++i) fill(styles, qr_style_voices[i], 96, i);
    for (unsigned i = 0; i < 10; ++i) fill(obj, memory_keys[i], 128, i);
    char *wire = cJSON_PrintUnformatted(obj);
    char escaped[16384];
    size_t n = 0;
    for (size_t i = 0; wire[i]; ++i) {
        assert(n + 6 < sizeof(escaped));
        if (wire[i] == '\\') {
            memcpy(escaped + n, wire[++i] == '"' ? "\\u0022" : "\\u005c", 6);
            n += 6;
        } else escaped[n++] = wire[i];
    }
    escaped[n] = 0;
    free(wire);
    CHECK(n > 12000 && request(PROFILE, escaped) == 200);
    CHECK(strlen(response) > 4200 && profile.active == 3 && profile.revision == UINT64_C(9007199254740994));
    cJSON *reply = cJSON_Parse(response);
    assert(reply);
    for (unsigned i = 0; i < 10; ++i) {
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, memory_keys[i]));
        CHECK(text && strlen(text) == 128 && text[i] == '\\' && !strcmp(text, profile.people[2].memories[i]));
    }
    cJSON_Delete(reply);
    assert(cJSON_SetValuestring(cJSON_GetObjectItemCaseSensitive(obj, "revision"), "9007199254740994"));
    char utf8[130];
    memset(utf8, 'a', 126);
    memcpy(utf8 + 126, "\xe4\xb8\xad", 4);
    cJSON *last = cJSON_GetObjectItemCaseSensitive(obj, "memory10");
    assert(cJSON_SetValuestring(last, utf8));
    wire = cJSON_PrintUnformatted(obj);
    CHECK(request(PROFILE, wire) == 400 && profile.revision == UINT64_C(9007199254740994));
    free(wire);
    assert(cJSON_SetValuestring(last, utf8 + 1));
    wire = cJSON_PrintUnformatted(obj);
    CHECK(request(PROFILE, wire) == 200 && !strcmp(profile.people[2].memories[9], utf8 + 1));
    free(wire);
    cJSON_Delete(obj);
}

static size_t allocations, fail_at;
static void *fault_malloc(size_t n) { return ++allocations == fail_at ? NULL : malloc(n); }
static void test_faults(void)
{
    fail_calloc = 1;
    CHECK(request(PROFILE, READ) == 400);
    fail_calloc = 2;
    CHECK(request(PROFILE, READ) == 500);
    cJSON_Hooks hooks = {.malloc_fn = fault_malloc, .free_fn = free};
    cJSON_InitHooks(&hooks);
    CHECK(request(PROFILE, READ) == 200);
    size_t count = allocations;
    for (fail_at = 1; fail_at <= count; ++fail_at) {
        allocations = 0;
        int status = request(PROFILE, READ);
        CHECK((status == 400 || status == 500) && !response[0]);
    }
    cJSON_InitHooks(NULL);
    CHECK(request(PROFILE, READ) == 200);
}

#include "../../../application/edge_agent/components/qwen_realtime/net/qr_probe.h"
#include "probe_cases.h"

int main(void)
{
    test_routes();
    test_settings();
    test_probe();
    test_custom_voice();
    test_city();
    test_volume();
    test_profile();
    test_capacity();
    test_faults();
    printf("http4: %u/%u checks PASS\n", checks, checks);
    return 0;
}

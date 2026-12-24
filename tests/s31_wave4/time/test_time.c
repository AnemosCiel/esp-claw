// SPDX-License-Identifier: Apache-2.0
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "qr_diag.h"
#include "qr_net.h"
#include "qwen_realtime.h"
#include "qr_lua.h"
#include "qr_indicator.h"

static unsigned checks, starts, inits, wakes, polls, tasks, registrations, warnings;
static bool ap, readonly_boot, fallback, audio_fail, tz_fail, runtime, volume, indicator;
static bool fault, held, audio_bad, audio_live, storage = true;
static jmp_buf done;
static void (*worker)(void *);
extern time_t simulated_now;
#define CHECK(expr) do { ++checks; assert(expr); } while (0)
#define ESP_ERROR_CHECK(expr) CHECK((expr) == ESP_OK)
#define ESP_RETURN_ON_ERROR(expr, ...) do { int rc = (expr); if (rc) return rc; } while (0)
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag), ++warnings)
#define ESP_ERR_INVALID_ARG 4
#define pdPASS 1
#define pdMS_TO_TICKS(n) (n)
#define CONFIG_LWIP_SNTP_MAX_SERVERS 2
#define ESP_SNTP_SERVER_LIST(...) { __VA_ARGS__ }
#define ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(n, list) {true, true, NULL, n, list}
typedef struct {
    bool wait_for_sync, start;
    void (*sync_cb)(struct timeval *);
    int count;
    const char *servers[2];
} esp_sntp_config_t;
typedef int esp_event_base_t;
typedef struct { struct { struct { uint32_t addr; } ip; } ip_info; } ip_event_got_ip_t;
enum { WIFI_EVENT, IP_EVENT, WIFI_EVENT_STA_DISCONNECTED, IP_EVENT_STA_LOST_IP, IP_EVENT_STA_GOT_IP };
typedef void (*handler_t)(void *, int, int32_t, void *);
static handler_t handlers[5];
static esp_sntp_config_t config;
static int init_error, start_error;
int esp_event_handler_register(int base, int id, handler_t fn, void *arg)
{
    CHECK(base == (id == WIFI_EVENT_STA_DISCONNECTED ? WIFI_EVENT : IP_EVENT));
    CHECK(!handlers[id]);
    handlers[id] = fn;
    ++registrations;
    return ESP_OK;
}
int esp_netif_sntp_init(const esp_sntp_config_t *cfg)
{
    ++inits;
    config = *cfg;
    return init_error;
}
int esp_netif_sntp_start(void) { ++starts; return start_error; }

typedef struct { char wifi_ssid[4]; const char *wifi_password, *ap_ssid, *ap_password, *ap_behavior; } app_config_t;
typedef struct { const char *sta_ssid, *sta_password, *ap_ssid_prefix, *ap_ssid, *ap_password, *ap_behavior; } wifi_manager_config_t;
typedef struct { bool sta_connected, ap_active; const char *sta_ip, *ap_ssid, *ap_ip, *mode; } wifi_manager_status_t;
typedef struct { bool wifi_connected, ap_active; const char *ip, *ap_ssid, *ap_ip, *wifi_mode; } http_server_wifi_status_t;
typedef struct {
    const char *readonly_reason;
    struct {
        int (*load_config)(app_config_t *);
        int (*save_config)(const app_config_t *);
        int (*get_wifi_status)(http_server_wifi_status_t *);
        int (*restart_device)(void);
    } services;
} http_server_config_t;
typedef struct { void *ap_netif; bool configure_dhcp_dns; } captive_dns_config_t;
int nvs_flash_init(void)
{
#if S31_WAVE4
    if (!tz_fail) CHECK(!strcmp(getenv("TZ"), "CST-8"));
#endif
    return readonly_boot ? ESP_FAIL : ESP_OK;
}
int app_config_init(void) { return ESP_OK; }
int app_config_load(app_config_t *cfg) { *cfg = (app_config_t){0}; cfg->wifi_ssid[0] = ap ? 0 : 'x'; return 0; }
int app_config_validate_wifi(const app_config_t *cfg, void *detail) { return 0; }
int app_config_save(const app_config_t *cfg) { return 0; }
int esp_board_manager_init(void) { return 0; }
void s31_runtime_init(void) { runtime = true; }
void s31_control_init(void) {}
void realtime_lua_cli_start(void) {}
int wifi_manager_init(void) { return 0; }
void wifi_manager_get_status(wifi_manager_status_t *status) {}
void *wifi_manager_get_ap_netif(void) { return NULL; }
int wifi_manager_start(const wifi_manager_config_t *cfg) { return 0; }
int http_server_init(const http_server_config_t *cfg)
{
    CHECK(!!cfg->readonly_reason == readonly_boot);
#if S31_WAVE4
    CHECK(volume == !readonly_boot && indicator == volume);
#endif
    return 0;
}
int http_server_start(void) { return 0; }
int captive_dns_start(const captive_dns_config_t *cfg) { return 0; }
void esp_restart(void) { abort(); }
int xTaskCreate(void (*fn)(void *), const char *name, int size, void *arg, int p, void *out) { return 1; }
int xTaskCreatePinnedToCoreWithCaps(void (*fn)(void *), const char *name, int size, void *arg,
                                    int priority, void *out, int core, unsigned caps)
{
    CHECK(++tasks == 1 && core == 0 && size == 4096 && priority == 2);
    CHECK(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (fallback) return 0;
    worker = fn;
    return pdPASS;
}
void vTaskDelay(int ticks)
{
    CHECK(ticks == 200 && polls == 1);
    longjmp(done, 1);
}
void qr_volume_init(void) { CHECK(runtime && !volume); volume = true; }
void qr_volume_poll(void) { CHECK(!held && volume); ++polls; }
bool data_store_ready(void) { CHECK(!held); return storage; }
uint32_t engine_epoch(void) { CHECK(runtime && !held); return 2; }
#if S31_WAVE4
static qr_indicator_net_t net;
static bool race;
void qr_indicator_network(qr_indicator_net_t state) { CHECK(!held); net = state; }
bool qr_indicator_start(void) { CHECK(runtime && !indicator); return indicator = true; }
void qr_indicator_fault(bool active)
{
    CHECK(runtime && !held);
    fault = active;
    if (race) {
        race = false;
        qr_status_set("ready", "");
    }
}
void qr_indicator_wake(void) { CHECK(!held); ++wakes; }
static int install_zone(const char *name, const char *zone, int overwrite)
{
    CHECK(!strcmp(name, "TZ") && !strcmp(zone, "CST-8") && overwrite == 1);
    if (tz_fail) return -1;
#ifdef _WIN32
    return _putenv_s(name, zone);
#else
    return setenv(name, zone, overwrite);
#endif
}
#define setenv install_zone
#ifdef _WIN32
#define tzset _tzset
#endif
#endif
#include "realtime_main.c"

void portENTER_CRITICAL(portMUX_TYPE *lock) { assert(!held); held = true; }
void portEXIT_CRITICAL(portMUX_TYPE *lock) { assert(held); held = false; }
size_t test_strlcpy(char *dst, const char *src, size_t n) { return snprintf(dst, n, "%s", src); }
void test_log_info(const char *tag, const char *fmt, ...) {}
#if S31_WAVE4
static qr_config_t stored = {.enabled=true, .api_key="x", .ws_url="endpoint-a", .voice="Momo",
                             .vad_mode="semantic_vad", .idle_seconds=15, .custom_voice="Boot-001"};
static const qr_config_t *borrowed;
static bool load_failed;
int qr_config_load(qr_config_t *cfg)
{
    CHECK(!held);
    *cfg = stored;
    return load_failed ? ESP_FAIL : ESP_OK;
}
#else
int qr_config_load(qr_config_t *cfg) { cfg->enabled = true; cfg->api_key[0] = 'x'; return 0; }
#endif
bool qr_config_needs_workspace(const qr_config_t *cfg) { return false; }
struct qr_audio { int unused; };
static struct qr_audio sample;
int qr_audio_start(qr_audio_handle_t *out, const char *voice)
{
#if S31_WAVE4
    CHECK(volume && indicator);
    CHECK(!strcmp(voice, stored.custom_voice));
#endif
    *out = &sample;
    audio_live = true;
    return 0;
}
int qr_net_start(const qr_config_t *cfg, qr_audio_handle_t a)
{
#if S31_WAVE4
    if (!audio_fail) {
        borrowed = cfg;
        stored.idle_seconds = 10;
        qr_service_apply_wake(); // RX can run before qr_net_start returns.
        CHECK(cfg->idle_seconds == 10);
    }
#endif
    return audio_fail ? ESP_FAIL : 0;
}
void qr_audio_stop(qr_audio_handle_t a) { audio_live = false; }
bool qr_audio_faulted(qr_audio_handle_t a) { CHECK(a == &sample && audio_live && !held); return audio_bad; }

static void local(time_t utc, const char *expected)
{
    simulated_now = utc;
    const char script[] = "return tostring(device.local_time())";
    qr_lua_result_t out;
    CHECK(!qr_lua_run(script, sizeof(script) - 1, NULL, 0, false, &out));
    CHECK(!strcmp(out.text, expected));
}

#if S31_WAVE4
static void check_settings(void)
{
    qr_settings_status_t state;
    qr_service_settings(&stored, &state);
    CHECK(!state.wake_pending && !state.restart_required && state.idle_seconds == 10);
    memset(stored.custom_voice, 'a', 256);
    stored.custom_voice[256] = 0;
    qr_service_settings(&stored, &state);
    CHECK(state.wake_pending && !state.restart_required && !strcmp(state.custom_voice, "Boot-001"));
    load_failed = true;
    qr_service_apply_wake();
    CHECK(!strcmp(qr_effective_voice(borrowed), "Boot-001"));
    load_failed = false;
    qr_service_apply_wake();
    qr_service_settings(NULL, &state);
    CHECK(!strcmp(state.custom_voice, stored.custom_voice) && !strcmp(state.voice, "Momo"));
    stored.custom_voice[0] = 'A';
    qr_service_settings(&stored, &state);
    CHECK(state.wake_pending && state.custom_voice[0] == 'a');
    stored.custom_voice[0] = 0;
    qr_service_settings(&stored, &state);
    CHECK(state.wake_pending && !state.restart_required && strlen(qr_effective_voice(borrowed)) == 256);
    qr_service_apply_wake();
    qr_service_settings(&stored, &state);
    CHECK(!state.wake_pending && !state.custom_voice[0] && !strcmp(qr_effective_voice(borrowed), "Momo"));
    strcpy(stored.default_city, "São Paulo");
    qr_service_settings(&stored, &state);
    CHECK(state.wake_pending && !state.restart_required && !state.default_city[0] && !borrowed->default_city[0]);
    qr_service_apply_wake();
    qr_service_settings(&stored, &state);
    CHECK(!state.wake_pending && !strcmp(state.default_city, "São Paulo") &&
          !strcmp(borrowed->default_city, stored.default_city));
    memset(stored.default_city, 0, sizeof(stored.default_city));
    qr_service_settings(&stored, &state);
    CHECK(state.wake_pending && !state.restart_required && !strcmp(borrowed->default_city, "São Paulo"));
    qr_service_apply_wake();
    qr_service_settings(&stored, &state);
    CHECK(!state.wake_pending && !state.default_city[0] && !borrowed->default_city[0]);
    strcpy(stored.voice, "Tina");
    strcpy(stored.vad_mode, "server_vad");
    stored.idle_seconds = 30;
    qr_service_profile_saved(2);
    qr_service_profile_applied(1);
    qr_service_settings(&stored, &state);
    CHECK(state.wake_pending && state.persona_pending && !state.restart_required);
    CHECK(!strcmp(state.voice, "Momo") && !strcmp(state.vad_mode, "semantic_vad") && state.idle_seconds == 10);
    CHECK(!strcmp(borrowed->voice, "Momo") && borrowed->idle_seconds == 10);
    load_failed = true;
    qr_service_apply_wake();
    CHECK(!strcmp(borrowed->voice, "Momo") && borrowed->idle_seconds == 10);
    load_failed = false;
    strcpy(stored.api_key, "y");
    strcpy(stored.ws_url, "endpoint-b");
    qr_service_apply_wake();
    qr_service_profile_applied(2);
    qr_service_settings(&stored, &state);
    CHECK(!state.wake_pending && !state.persona_pending && state.restart_required);
    CHECK(!strcmp(state.voice, "Tina") && !strcmp(state.vad_mode, "server_vad") && state.idle_seconds == 30);
    CHECK(!strcmp(borrowed->api_key, "x") && !strcmp(borrowed->ws_url, "endpoint-a"));
    strcpy(stored.api_key, "x");
    strcpy(stored.ws_url, "endpoint-a");
    qr_service_settings(&stored, &state);
    CHECK(!state.restart_required);
    stored.enabled = false;
    qr_service_settings(&stored, &state);
    CHECK(state.restart_required && borrowed->enabled);
}

static void exercise(void)
{
    check_settings();
    CHECK(registrations == 3 && !starts && !inits && net == QR_NET_OFFLINE);
    handler_t got = handlers[IP_EVENT_STA_GOT_IP];
    ip_event_got_ip_t ip = {0};
    got(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
    CHECK(!inits);
    ip.ip_info.ip.addr = 42;
    init_error = ESP_FAIL;
    got(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
    CHECK(inits == 1 && !starts && net == QR_NET_ONLINE);
    init_error = 0;
    got(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
    got(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
    CHECK(inits == 2 && !starts);
    CHECK(config.count == 2 && config.start && !config.wait_for_sync && config.sync_cb);
    CHECK(!strcmp(config.servers[0], "ntp.aliyun.com") && !strcmp(config.servers[1], "ntp.tencent.com"));
    struct timeval tv = {0};
    config.sync_cb(&tv);
    local(1735660800, "nil");
    tv.tv_sec = 1735660800;
    config.sync_cb(&tv);
    local(0, "nil");
    local(1735660799, tz_fail ? "nil" : "2024-12-31 23:59:59");
    local(1735660800, tz_fail ? "nil" : "2025-01-01 00:00:00");
    handlers[WIFI_EVENT_STA_DISCONNECTED](NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, NULL);
    CHECK(net == QR_NET_OFFLINE);
    start_error = ESP_FAIL;
    got(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
    start_error = 0;
    got(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
    CHECK(inits == 2 && starts == 2 && net == QR_NET_ONLINE);
    handlers[IP_EVENT_STA_LOST_IP](NULL, IP_EVENT, IP_EVENT_STA_LOST_IP, NULL);
    CHECK(net == QR_NET_OFFLINE);
    got(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
    ++ip.ip_info.ip.addr;
    got(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
    CHECK(starts == 4 && !wakes);
    qr_diag_wake();
    qr_diag_connected(16000);
    qr_diag_issue(QR_ISSUE_LINK);
    qr_diag_connected(24000);
    CHECK(wakes == 1);
    audio_bad = true;
    qr_service_poll_fault();
    CHECK(fault);
    qr_status_set("error", "");
    audio_bad = false;
    qr_service_poll_fault();
    CHECK(fault);
    qr_status_set("ready", "");
    CHECK(!fault);
    race = true;
    qr_status_set("error", "");
    CHECK(!race && !fault);
    storage = false;
    qr_service_poll_fault();
    qr_status_set("sleeping", "");
    CHECK(fault);
}
#endif

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    ap = !strcmp(argv[1], "ap");
    readonly_boot = !strcmp(argv[1], "readonly");
    fallback = !strcmp(argv[1], "fallback");
    audio_fail = !strcmp(argv[1], "audio_fail");
    tz_fail = !strcmp(argv[1], "tz_fail");
    if (!setjmp(done)) {
        app_main();
        CHECK(!fallback);
        if (worker) worker(NULL);
    }
#if S31_WAVE4
    if (readonly_boot) {
        CHECK(!runtime && !indicator && !volume && !tasks && !registrations && !fault);
    } else {
        CHECK(tasks == 1 && polls == 1);
        if (fallback) CHECK(warnings && !worker);
        if (ap) CHECK(net == QR_NET_PROVISIONING && !registrations);
        else if (audio_fail) CHECK(fault && !audio_live);
        else exercise();
    }
#else
    CHECK(!indicator && !volume && !tasks && !wakes && !fault);
    local(1735660800, "2025-01-01 00:00:00");
#endif
    printf("%u\n", checks);
}

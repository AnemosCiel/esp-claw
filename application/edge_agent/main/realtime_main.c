/* SPDX-License-Identifier: Apache-2.0 */
#include <string.h>

#include "app_config.h"
#include "captive_dns.h"
#include "claw_cli.h"
#include "esp_board_manager_includes.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_server.h"
#include "mbedtls/platform_util.h"
#include "nvs_flash.h"
#include "qwen_realtime.h"
#include "realtime_control_platform.h"
#include "realtime_lua_cli.h"
#include "s31_runtime.h"
#include "wifi_manager.h"
#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include <stdlib.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"
#include "qr_indicator.h"
#include "qr_time.h"
#include "qr_volume.h"
#endif

static const char *TAG = "realtime_app";

#if defined(S31_WAVE4) && S31_WAVE4 == 1
_Static_assert(CONFIG_LWIP_SNTP_MAX_SERVERS >= 2, "S31 requires two SNTP servers");
static bool timezone_ready;
static bool indicator_started;
// Written only on the default event loop. A duplicate GOT_IP must not keep
// resetting the randomized startup delay, even before the first sync.
static uint32_t started_ip;

static void on_time_sync(struct timeval *tv)
{
    if (timezone_ready && tv && tv->tv_sec >= 1704067200) qr_time_mark_synced();
}

static void on_sta_down(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    started_ip = 0;
    qr_indicator_network(QR_NET_OFFLINE);
}

static void maintenance(void *arg)
{
    for (;;) {
        qr_service_poll_fault();
        qr_volume_poll();
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}
#endif

// The default event loop serializes GOT_IP events. Start after DNS becomes
// usable, and reset lwIP's retry backoff when a new connection comes up.
static void on_sta_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    static bool initialized;
    esp_err_t err;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    const ip_event_got_ip_t *event = data;
    if (!event || !event->ip_info.ip.addr) return;
    qr_indicator_network(QR_NET_ONLINE);
    if (started_ip == event->ip_info.ip.addr) return;
#endif
    if (!initialized) {
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
            2, ESP_SNTP_SERVER_LIST("ntp.aliyun.com", "ntp.tencent.com"));
        config.sync_cb = on_time_sync;
#elif CONFIG_LWIP_SNTP_MAX_SERVERS >= 2
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
            2, ESP_SNTP_SERVER_LIST("pool.ntp.org", "time.windows.com"));
#else
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
#endif
        config.wait_for_sync = false;
        err = esp_netif_sntp_init(&config);
        initialized = err == ESP_OK;
    } else {
        err = esp_netif_sntp_start();
    }
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    started_ip = err == ESP_OK ? event->ip_info.ip.addr : 0;
#endif
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SNTP start failed: %s", esp_err_to_name(err));
    }
}

static esp_err_t get_wifi_status(http_server_wifi_status_t *status)
{
    if (!status) return ESP_ERR_INVALID_ARG;
    wifi_manager_status_t wifi = {0};
    wifi_manager_get_status(&wifi);
    *status = (http_server_wifi_status_t) {
        .wifi_connected = wifi.sta_connected,
        .ip = wifi.sta_ip,
        .ap_active = wifi.ap_active,
        .ap_ssid = wifi.ap_ssid,
        .ap_ip = wifi.ap_ip,
        .wifi_mode = wifi.mode,
    };
    if (wifi.sta_connected) {
        wifi_config_t config = {0};
        if (esp_wifi_get_config(WIFI_IF_STA, &config) == ESP_OK) {
            // A full 32-byte STA SSID has no terminator. The status buffer has one extra zero.
            memcpy(status->wifi_ssid, config.sta.ssid, sizeof(config.sta.ssid));
            status->wifi_has_password = config.sta.password[0] != 0;
        }
        mbedtls_platform_zeroize(&config, sizeof(config));
    }
    return ESP_OK;
}

static esp_err_t save_config(const app_config_t *config)
{
    ESP_RETURN_ON_ERROR(app_config_validate_wifi(config, NULL), TAG, "Invalid Wi-Fi settings");
    return app_config_save(config);
}

static void delayed_restart(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static esp_err_t restart_device(void)
{
    return xTaskCreate(delayed_restart, "http_restart", 2048, NULL, 5, NULL) == pdPASS
           ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t start_network(esp_err_t config_error, bool *readonly)
{
    // wifi_manager copies the strings before this boot snapshot expires.
    app_config_t config;
    if (config_error == ESP_OK) config_error = app_config_load(&config);
    if (config_error == ESP_OK) config_error = app_config_validate_wifi(&config, NULL);
    *readonly = config_error != ESP_OK;
    if (*readonly) {
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        if (indicator_started) qr_indicator_fault(true);
#endif
        // Separate identity, no STA and no settings callbacks. Never fall back
        // to the original AP name with its password silently removed.
        ESP_LOGE(TAG, "Storage unavailable; diagnostics only: %s", esp_err_to_name(config_error));
        ESP_RETURN_ON_ERROR(http_server_init(&(http_server_config_t) {
            .readonly_reason = "storage",
            .services.get_wifi_status = get_wifi_status,
        }), TAG, "Cannot initialize diagnostics");
        return wifi_manager_start(&(wifi_manager_config_t) {
            .ap_ssid_prefix = "esp-claw-recovery",
        });
    }

#if defined(S31_WAVE4) && S31_WAVE4 == 1
    qr_indicator_network(config.wifi_ssid[0] ? QR_NET_OFFLINE : QR_NET_PROVISIONING);
    if (config.wifi_ssid[0]) {
        ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_sta_down, NULL),
                            TAG, "Cannot register disconnect");
        ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_sta_down, NULL),
                            TAG, "Cannot register IP loss");
        ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_sta_ip, NULL),
                            TAG, "Cannot register time sync");
    }
#else
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_sta_ip, NULL),
                        TAG, "Cannot register time sync");
#endif
    ESP_RETURN_ON_ERROR(http_server_init(&(http_server_config_t) {
        .services = {
            .load_config = app_config_load,
            .save_config = save_config,
            .get_wifi_status = get_wifi_status,
            .restart_device = restart_device,
        },
    }), TAG, "Cannot initialize provisioning");
    return wifi_manager_start(&(wifi_manager_config_t) {
        .sta_ssid = config.wifi_ssid,
        .sta_password = config.wifi_password,
        .ap_ssid = config.ap_ssid,
        .ap_password = config.ap_password,
        .ap_behavior = config.ap_behavior,
    });
}

void app_main(void)
{
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    timezone_ready = setenv("TZ", "CST-8", 1) == 0;
    if (timezone_ready) tzset();
    else ESP_LOGW(TAG, "Local time unavailable");
#endif
    // Never erase NVS on an upgrade error. Wi-Fi driver persistence is off;
    // application credentials and calibration data are independent.
    esp_err_t err = nvs_flash_init();
    if (err == ESP_OK) err = app_config_init();
    ESP_ERROR_CHECK(esp_board_manager_init());
    // Complete recovery before either HTTP or voice can observe a profile.
    // An NVS failure must not become an empty first boot on a healthy DATA.
    if (err == ESP_OK) s31_runtime_init();
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    if (err == ESP_OK) {
        qr_volume_init();
        qr_indicator_network(QR_NET_OFFLINE);
        qr_service_poll_fault();
        indicator_started = qr_indicator_start();
        if (!indicator_started) ESP_LOGW(TAG, "Indicator unavailable");
    }
#endif
    ESP_ERROR_CHECK(wifi_manager_init());
    bool readonly;
    err = start_network(err, &readonly);
    if (err != ESP_OK) {
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        if (indicator_started) qr_indicator_fault(true);
#endif
        ESP_LOGE(TAG, "Wi-Fi startup failed: %s", esp_err_to_name(err));
        return;
    }
    if (!readonly) claw_cli_init(restart_device);
    ESP_ERROR_CHECK(http_server_start());
    if (captive_dns_start(&(captive_dns_config_t) {
            .ap_netif = wifi_manager_get_ap_netif(),
            .configure_dhcp_dns = true,
        }) != ESP_OK) {
        ESP_LOGW(TAG, "Captive DNS unavailable; open the portal by IP");
    }

    if (readonly) return;

    // The portal stays available even if audio initialization fails.
    err = qwen_realtime_start();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Qwen Realtime unavailable: %s", esp_err_to_name(err));
    }
    s31_control_init();
    realtime_lua_cli_start();
    claw_cli_start();
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    if (xTaskCreatePinnedToCoreWithCaps(maintenance, "qr_maint", 4096, NULL, 2, NULL, 0,
                                       MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGW(TAG, "Maintenance worker unavailable, using main task");
        maintenance(NULL);
    }
#endif
}

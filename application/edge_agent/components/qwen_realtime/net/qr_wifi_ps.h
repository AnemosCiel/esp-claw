// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include <stdbool.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#endif

// Private to qr_net.c. RX initializes the single policy before any WSS work.
// Serialize the driver call with its transition, never inside a critical section.
static StaticSemaphore_t qr_ps_storage;
static SemaphoreHandle_t qr_ps_mutex;
static unsigned qr_ps_users;

typedef struct {
    bool held;
    bool retry_restore;
} qr_wifi_lease_t;

static inline void qr_wifi_ps_init(void)
{
    qr_ps_mutex = xSemaphoreCreateMutexStatic(&qr_ps_storage);
}

static inline bool qr_wifi_begin(qr_wifi_lease_t *lease)
{
    if (!qr_ps_mutex || xSemaphoreTake(qr_ps_mutex, portMAX_DELAY) != pdTRUE) {
        ESP_LOGW("qwen_ws", "Wi-Fi power policy unavailable");
        return false;
    }
    esp_err_t err = ESP_OK;
    if (!lease->held) {
        lease->retry_restore = false;
        if (!qr_ps_users) err = esp_wifi_set_ps(WIFI_PS_NONE);
        if (err == ESP_OK) {
            ++qr_ps_users;
            lease->held = true;
        }
    }
    xSemaphoreGive(qr_ps_mutex);
    if (err != ESP_OK) ESP_LOGW("qwen_ws", "Wi-Fi PS_NONE unavailable: %d", (int)err);
    return err == ESP_OK;
}

static inline bool qr_wifi_end(qr_wifi_lease_t *lease)
{
    if (!qr_ps_mutex) return true; // No acquisition could have succeeded.
    if (xSemaphoreTake(qr_ps_mutex, portMAX_DELAY) != pdTRUE) return false;
    bool restore = lease->held || lease->retry_restore;
    if (lease->held) {
        --qr_ps_users;
        lease->held = false;
    }
    // close_client retries once. A new user between attempts supersedes the
    // pending restore; even a permanent driver failure must not leak a user.
    lease->retry_restore = restore && !qr_ps_users && esp_wifi_set_ps(WIFI_PS_MIN_MODEM) != ESP_OK;
    bool ok = !lease->retry_restore;
    xSemaphoreGive(qr_ps_mutex);
    return ok;
}
#endif

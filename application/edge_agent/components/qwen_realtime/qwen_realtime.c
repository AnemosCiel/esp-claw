/* SPDX-License-Identifier: Apache-2.0 */
#include "qwen_realtime.h"

#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "qr_audio.h"
#include "qr_config.h"
#include "qr_net.h"

static const char *TAG = "qwen_realtime";

/* Boot service. Only app_main starts it. Workers borrow the immutable
 * credentials until reset. HTTP updates replace the NVS record only. */
static struct {
    portMUX_TYPE lock;
    char state[20];
    char reason[112];
    qr_config_t *config;
    qr_audio_handle_t audio;
} s_service = {
    .lock = portMUX_INITIALIZER_UNLOCKED,
    .state = "standby",
    .reason = "Starting",
};

void qr_status_get(char *state, size_t state_len, char *reason, size_t reason_len)
{
    portENTER_CRITICAL(&s_service.lock);
    bool sleeping = strcmp(s_service.state, "sleeping") == 0;
    qr_audio_handle_t audio = (sleeping || strcmp(s_service.state, "ready") == 0) ? s_service.audio : NULL;
    if (state && state_len) {
        strlcpy(state, s_service.state, state_len);
    }
    if (reason && reason_len) {
        strlcpy(reason, s_service.reason, reason_len);
    }
    portEXIT_CRITICAL(&s_service.lock);

    // Only publish the handle after successful startup. It then lives until
    // reset, so querying the audio workers never requires nesting their locks.
    if (audio && qr_audio_faulted(audio)) {
        if (state && state_len) {
            strlcpy(state, "error", state_len);
        }
        if (reason && reason_len) {
            strlcpy(reason, sleeping ? "Offline wake audio failure. Check microphone, ES8311 and I2S"
                                     : "Audio I/O or AEC failure. Check ES8311 and I2S. Restart if it persists",
                    reason_len);
        }
    }
}

void qr_status_set(const char *state, const char *reason)
{
    portENTER_CRITICAL(&s_service.lock);
    strlcpy(s_service.state, state ? state : "error", sizeof(s_service.state));
    strlcpy(s_service.reason, reason ? reason : "", sizeof(s_service.reason));
    portEXIT_CRITICAL(&s_service.lock);
}

static void free_config(qr_config_t *cfg)
{
    // Signed enrollment links can also contain private credentials.
    volatile unsigned char *bytes = (volatile unsigned char *)cfg;
    for (size_t i = 0; i < sizeof(*cfg); ++i) {
        bytes[i] = 0;
    }
    free(cfg);
}

esp_err_t qwen_realtime_start(void)
{
    if (s_service.config) {
        return ESP_ERR_INVALID_STATE;
    }
    qr_config_t *cfg = calloc(1, sizeof(*cfg));
    if (!cfg) {
        qr_status_set("error", "Insufficient memory for settings");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = qr_config_load(cfg);
    if (err != ESP_OK) {
        qr_status_set("error", "Cannot read Qwen settings from NVS");
    } else if (!cfg->api_key[0]) {
        qr_status_set("unconfigured", "Missing API key");
    } else if (!cfg->enabled) {
        qr_status_set("disabled", "");
    } else if (qr_config_needs_workspace(cfg)) {
        qr_status_set("error", "Use the workspace-specific MaaS WSS endpoint for Qwen 3.8");
    } else {
        qr_status_set("standby", "Starting offline wake model, ES8311 and AEC");
        qr_audio_handle_t audio = NULL;
        err = qr_audio_start(&audio, cfg->voice);
        if (err != ESP_OK) {
            const char *reason = "Offline wake model, ES8311 or AEC initialization failed. Check the device log";
            if (err == ESP_ERR_NO_MEM) {
                reason = "Insufficient memory for offline wake model, ES8311 or AEC. Check PSRAM";
            } else if (err == ESP_ERR_INVALID_CRC) {
                reason = "Offline wake model decompression failed. Check the firmware image";
            }
            qr_status_set("error", reason);
        } else {
            err = qr_net_start(cfg, audio);
            if (err == ESP_OK) {
                portENTER_CRITICAL(&s_service.lock);
                s_service.audio = audio;
                s_service.config = cfg;
                portEXIT_CRITICAL(&s_service.lock);
                ESP_LOGI(TAG, "Voice workers started, free internal RAM %u B, free PSRAM %u B",
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
                return ESP_OK;
            }
            qr_audio_stop(audio);
            qr_status_set("error", "Cannot start the WebSocket service");
        }
    }
    free_config(cfg);
    return err;
}

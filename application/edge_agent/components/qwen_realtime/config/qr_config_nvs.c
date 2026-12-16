/* SPDX-License-Identifier: Apache-2.0 */
#include "qr_config.h"

#include "nvs.h"
#include <stddef.h>
#include <string.h>

/* A single versioned blob keeps a key paired with its intended endpoint
 * across power loss. Only two exact record sizes are recognized. */
#define QR_NVS_NAMESPACE "qwen_rt"
#define QR_NVS_KEY "settings_v1"

enum { V1_SIZE = 953, V1_VOICE_SIZE = 64 };
_Static_assert(offsetof(qr_config_t, voice) == 865 && sizeof(((qr_config_t *)0)->vad_mode) == 24,
               "Update legacy settings decoder");
_Static_assert(sizeof(qr_config_t) == 2041, "Update Qwen NVS schema version");

static bool decode_record(qr_config_t *out, size_t size)
{
    if (size == V1_SIZE) {
        /* V1 ended with voice[64], vad_mode[24]. Both now land in voice[128].
         * Defaults zero the unread tail, including the new optional URL. */
        if (!memchr(out->voice, '\0', V1_VOICE_SIZE)) return false;
        memcpy(out->vad_mode, out->voice + V1_VOICE_SIZE, sizeof(out->vad_mode));
        memset(out->voice + V1_VOICE_SIZE, 0, sizeof(out->voice) - V1_VOICE_SIZE);
    } else if (size != sizeof(*out)) {
        return false;
    }
    if (!qr_config_valid(out)) return false;
    /* Only the original V1 factory combination follows the new voice.
     * Never write during load, or reinterpret an explicit V2 selection. */
    if (size == V1_SIZE && !strcmp(out->voice, "Tina") &&
        !strcmp(out->vad_mode, "server_vad") &&
        !strcmp(out->model, "qwen3.5-omni-flash-realtime") &&
        !strcmp(out->ws_url, "wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3.5-omni-flash-realtime")) {
        strcpy(out->voice, QR_DEFAULT_VOICE);
    }
    return true;
}

esp_err_t qr_config_load(qr_config_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    qr_config_defaults(out);
    nvs_handle_t handle;
    esp_err_t err = nvs_open(QR_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    size_t size = sizeof(*out);
    err = nvs_get_blob(handle, QR_NVS_KEY, out, &size);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_INVALID_LENGTH ||
        (err == ESP_OK && !decode_record(out, size))) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err != ESP_OK) {
        qr_config_defaults(out);
    }
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

esp_err_t qr_config_save(const qr_config_t *cfg)
{
    if (!qr_config_valid(cfg) || (cfg->enabled && qr_config_needs_workspace(cfg))) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t handle;
    esp_err_t err = nvs_open(QR_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(handle, QR_NVS_KEY, cfg, sizeof(*cfg));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

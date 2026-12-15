/* SPDX-License-Identifier: Apache-2.0 */
#include "qr_config.h"

#include "nvs.h"

/* A single versioned blob keeps a key paired with its intended endpoint
 * across power loss. Change the key name if the wire layout changes. */
#define QR_NVS_NAMESPACE "qwen_rt"
#define QR_NVS_KEY "settings_v1"

_Static_assert(sizeof(qr_config_t) == 953, "Update Qwen NVS schema version");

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
        (err == ESP_OK && (size != sizeof(*out) || !qr_config_valid(out)))) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err != ESP_OK) {
        qr_config_defaults(out);
    }
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

esp_err_t qr_config_save(const qr_config_t *cfg)
{
    if (!qr_config_valid(cfg)) {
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

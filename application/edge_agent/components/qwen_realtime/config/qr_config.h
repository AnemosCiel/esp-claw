/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>

// This model supports the Beijing endpoint without a workspace ID.
#define QR_DEFAULT_MODEL "qwen3.5-omni-flash-realtime"
#define QR_DEFAULT_WS_URL "wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=" QR_DEFAULT_MODEL

typedef struct {
    bool enabled;
    char api_key[256];
    char ws_url[512];
    char model[96];
    char voice[64];
    char vad_mode[24];
} qr_config_t;

void qr_config_defaults(qr_config_t *out);
bool qr_config_valid(const qr_config_t *cfg);
bool qr_config_needs_workspace(const qr_config_t *cfg);
const char *qr_config_masked_key(const qr_config_t *cfg);

/* Complete form submission. An empty key keeps the old key unless explicitly
 * cleared. Normalize model in the URL. Returns NULL or a safe error literal. */
const char *qr_config_prepare(qr_config_t *next, const qr_config_t *saved, bool clear_key);

#ifdef ESP_PLATFORM
#include "esp_err.h"
esp_err_t qr_config_load(qr_config_t *out);
esp_err_t qr_config_save(const qr_config_t *cfg);
#endif

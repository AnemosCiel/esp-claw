/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>

#define QR_DEFAULT_MODEL "qwen3.8-omni-flash-realtime"
#define QR_DEFAULT_VOICE "Serena"
/* Disabled template only. A workspace host is required before enabling 3.8. */
#define QR_DEFAULT_WS_URL "wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=" QR_DEFAULT_MODEL
#define QR_VOICEPRINT_MODEL "qwen-audio-3.1-realtime-flash"
#define QR_VOICEPRINT_VAD "smart_turn_v2"
#define QR_VOICEPRINT_VOICE "xuxiaoqiao_v3.1"

typedef struct {
    bool enabled;
    char api_key[256];
    char ws_url[512];
    char model[96];
    char voice[128];
    char vad_mode[24];
    char voiceprint_url[1024]; /* Optional signed HTTPS URL. Never expose in replies or logs. */
} qr_config_t;

void qr_config_defaults(qr_config_t *out);
bool qr_config_valid(const qr_config_t *cfg);
bool qr_config_needs_workspace(const qr_config_t *cfg);
const char *qr_config_masked_key(const qr_config_t *cfg);

/* Empty secrets retain their previous values unless explicitly cleared.
 * Normalize model in the URL. Returns NULL or a safe error literal. */
const char *qr_config_prepare(qr_config_t *next, const qr_config_t *saved, bool clear_key, bool clear_voiceprint);

#ifdef ESP_PLATFORM
#include "esp_err.h"
esp_err_t qr_config_load(qr_config_t *out);
esp_err_t qr_config_save(const qr_config_t *cfg);
#endif

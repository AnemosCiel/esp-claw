/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>

#define QR_DEFAULT_MODEL "qwen3.8-omni-flash-realtime"
#define QR_DEFAULT_VOICE "Momo"
/* Disabled template only. A workspace host is required before enabling 3.8. */
#define QR_DEFAULT_WS_URL "wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=" QR_DEFAULT_MODEL

typedef struct {
    bool enabled;
    char api_key[256];
    char ws_url[512];
    char model[96];
    char voice[128];
    char vad_mode[24];
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    unsigned char reserved[702];
    char default_city[64]; /* Empty selects IP location for local weather. */
    char custom_voice[257]; /* V2 reserved tail. Empty keeps the built-in voice. */
    unsigned char idle_seconds; /* Last byte of V2. Zero on legacy media. */
#else
    unsigned char reserved[1024]; /* Keep the V2 blob size. Must be zero on write. */
#endif
} qr_config_t;

#if defined(S31_WAVE4) && S31_WAVE4 == 1
bool qr_city_normalize(const char *src, char out[64]);
bool qr_custom_voice_valid(const char *value);

/* Borrowed from the immutable snapshot for this wake. */
static inline const char *qr_effective_voice(const qr_config_t *cfg)
{
    return cfg->custom_voice[0] ? cfg->custom_voice : cfg->voice;
}
#endif

void qr_config_defaults(qr_config_t *out);
/* NVS decode only. Upgrade validated legacy records in memory, never persist here. */
bool qr_config_decode_saved(qr_config_t *cfg);
bool qr_config_valid(const qr_config_t *cfg);
bool qr_config_needs_workspace(const qr_config_t *cfg);
const char *qr_config_masked_key(const qr_config_t *cfg);

/* An empty key retains its previous value unless explicitly cleared.
 * Normalize model in the URL. Returns NULL or a safe error literal. */
const char *qr_config_prepare(qr_config_t *next, const qr_config_t *saved, bool clear_key);

#ifdef ESP_PLATFORM
#include "esp_err.h"
esp_err_t qr_config_load(qr_config_t *out);
esp_err_t qr_config_save(const qr_config_t *cfg);
#endif

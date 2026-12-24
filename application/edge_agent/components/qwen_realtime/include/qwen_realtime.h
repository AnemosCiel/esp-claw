/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stddef.h>
#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include <stdint.h>
#include "qr_config.h"
#endif
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start once after NVS, Wi-Fi and the system time service. Credentials stay
 * immutable until restart. A missing key leaves both audio and WSS idle. */
esp_err_t qwen_realtime_start(void);

#if defined(S31_WAVE4) && S31_WAVE4 == 1
/** Boot and maintenance task only. Sample platform and published audio health. */
void qr_service_poll_fault(void);

typedef struct {
    char voice[5], vad_mode[24];
    char default_city[sizeof(((qr_config_t *)0)->default_city)];
    char custom_voice[sizeof(((qr_config_t *)0)->custom_voice)];
    unsigned idle_seconds;
    bool restart_required, wake_pending, persona_pending;
} qr_settings_status_t;

/* Pass NULL for the runtime snapshot alone, without loading NVS. */
void qr_service_settings(const qr_config_t *saved, qr_settings_status_t *out);
void qr_service_apply_wake(void);
void qr_service_profile_saved(uint64_t revision);
void qr_service_profile_applied(uint64_t revision);

/* HTTPS only. No credentials or remote strings in the returned literal. */
const char *qr_probe_connection(const qr_config_t *cfg);
#endif

/** Copy a consistent diagnostic snapshot. Return the running model ID, or ""
 * before successful startup. The borrowed string is immutable until reset
 * and must only be exposed on the HTTPS configuration channel. */
const char *qr_status_get(char *state, size_t state_len, char *reason, size_t reason_len);

/** Service workers may publish fixed diagnostic strings only, never raw
 * endpoint URLs, server payloads, credentials or microphone transcripts. */
void qr_status_set(const char *state, const char *reason);

#ifdef __cplusplus
}
#endif

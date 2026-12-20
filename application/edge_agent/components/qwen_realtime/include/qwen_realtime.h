/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start once after NVS, Wi-Fi and the system time service. Configuration is
 * immutable until restart. A missing key leaves both audio and WSS idle. */
esp_err_t qwen_realtime_start(void);

#if defined(S31_WAVE4) && S31_WAVE4 == 1
/** Boot and maintenance task only. Sample platform and published audio health. */
void qr_service_poll_fault(void);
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

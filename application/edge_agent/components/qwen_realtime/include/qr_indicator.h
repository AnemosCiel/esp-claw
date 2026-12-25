// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    QR_NET_ONLINE, QR_NET_PROVISIONING, QR_NET_OFFLINE
} qr_indicator_net_t;

typedef enum {
    QR_IND_IDLE, QR_IND_LISTENING, QR_IND_CONNECTING, QR_IND_PROCESSING, QR_IND_SPEAKING
} qr_indicator_voice_t;

// Start once after engine_init. True confirms task creation, not optical output.
// Task-context setters are nonblocking and retain the latest state even before
// startup. Network and voice default to ONLINE and IDLE respectively.
bool qr_indicator_start(void);
void qr_indicator_fault(bool active);
void qr_indicator_network(qr_indicator_net_t state);
void qr_indicator_voice(qr_indicator_voice_t state);
// Only an accepted local wake releases a manual color (including black).
void qr_indicator_wake(void);
// Strict-mode first hit. Does not release a manual color or wait for RMT.
void qr_indicator_guard_pulse(void);

#ifdef __cplusplus
}
#endif
#endif

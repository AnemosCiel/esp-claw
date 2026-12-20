// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "realtime_control.h"

// After successful data_store_start(), before opening any sessions. NULL on success.
const char *s31_seed_defaults(void);

// Call once from app_main before starting any transport adapters.
void s31_control_init(void);

// Adapter owns authorization and a single caller per session. DATA writes
// are dispatched to the internal-stack store task, including uploads.
bool s31_control_open(control_session_t *s, control_transport_t transport,
                      bool authorized, control_send_t send, void *ctx);

#if defined(S31_WAVE3) && S31_WAVE3
// Native USB uses ctrl_link for framing and its sole writer for transport.
bool s31_control_prepare_usb(control_session_t *session);
#endif

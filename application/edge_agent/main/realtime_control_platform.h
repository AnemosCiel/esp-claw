// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "realtime_control.h"

// Call once from app_main before starting any transport adapters.
void s31_control_init(void);

// Adapter owns authorization and a single caller per session. Feed from
// an internal-stack task: shared workspace commands may write flash.
bool s31_control_open(control_session_t *s, control_transport_t transport,
                      bool authorized, control_send_t send, void *ctx);

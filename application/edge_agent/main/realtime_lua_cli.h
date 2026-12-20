// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(S31_WAVE3) && S31_WAVE3
#include "ctrl_link.h"
#include "realtime_control.h"

// One trusted physical USB transport. Both allocations outlive its workers.
bool s31_usb_attach(ctrl_link_t *link, control_session_t *session, ctrl_metrics_fn metrics);
#endif

void realtime_lua_cli_start(void);

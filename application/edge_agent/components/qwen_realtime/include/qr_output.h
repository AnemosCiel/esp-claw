// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Safety task only, after latching. No lazy acquisition. Retry false while
// latched. True confirms no pending output or completed black frame + reset,
// not optical readback (WS2812 has none).
// Wave 4 never waits here. The pinned owner services the request and only
// publishes completion after the last descriptor is retired and black is sent.
bool qr_light_safe_off(void);

#ifdef __cplusplus
}
#endif

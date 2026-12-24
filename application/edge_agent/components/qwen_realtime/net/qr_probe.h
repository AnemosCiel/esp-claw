// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

// RX marks both prefetch and foreground sessions. Never waits for HTTPS.
void qr_probe_voice_active(bool active);

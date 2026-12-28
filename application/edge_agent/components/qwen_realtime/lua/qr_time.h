// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>

// Publish only after the boot timezone is installed and SNTP sets the clock.
void qr_time_mark_synced(void);
int64_t qr_time_now(void); // Unix seconds, zero until SNTP has synchronized this boot.

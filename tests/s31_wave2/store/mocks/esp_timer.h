// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>
int64_t esp_timer_get_time(void);
void host_advance(int64_t us);

// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>

// One complete, non-sensitive record per call. Owned by app_main.
void w1_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int64_t w1_wait_kill(void);

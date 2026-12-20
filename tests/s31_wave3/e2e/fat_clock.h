// SPDX-License-Identifier: Apache-2.0
// Only IDF diskio.c sees this calendar. Pin FAT directory timestamps to
// 2025-01-01 so repeat runs produce identical NOR bytes across time zones.
// Leave get_fattime's packing and the engine's monotonic clock intact.
#pragma once
#include <time.h>

static inline struct tm *host_calendar(const time_t *now, struct tm *out)
{
    (void)now;
    *out = (struct tm){.tm_year = 125, .tm_mday = 1};
    return out;
}

#undef localtime_r
#define localtime_r host_calendar

// SPDX-License-Identifier: Apache-2.0
#pragma once
#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include <stdbool.h>

typedef struct {
    int high, low, code;
} qr_weather_day_t;

typedef struct {
    char city[64];
    const char *source;  // "voice", "default" or "ip"
    int temperature, apparent, humidity, wind, code;  // Celsius, %, km/h, WMO
    qr_weather_day_t days[2];  // today and tomorrow in the city's timezone
} qr_weather_result_t;

// Returns NULL on success or a stable error code. Only the caller invokes current.
const char *qr_weather_query(const char *city, const char *default_city,
                             bool (*current)(void *), void *ctx, qr_weather_result_t *out);
#endif

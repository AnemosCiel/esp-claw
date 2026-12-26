// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>

typedef struct {
    char dayweather[48], nightweather[48];
    int daytemp, nighttemp;
} qr_weather_day_t;

typedef struct {
    char city[64];
    const char *source;  // "voice", "default" or "ip"
    char weather[48], winddirection[24], windpower[24];
    int temperature, humidity;
    qr_weather_day_t days[2];  // today and tomorrow in the city's timezone
} qr_weather_result_t;

// Network worker only. Returns NULL on success or a stable error code.
const char *qr_weather_query(const char *city, const char *default_city, const char *amap_key,
                             int64_t deadline, const atomic_bool *cancelled, qr_weather_result_t *out);

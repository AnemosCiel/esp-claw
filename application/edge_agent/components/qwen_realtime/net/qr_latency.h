// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "esp_wifi.h"
#endif

#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include "qr_wifi_ps.h"
#else
// RX owns this lease for one connection attempt. Do not overwrite a newer
// policy installed by another component while audio was active.
typedef struct {
    wifi_ps_type_t saved;
    bool changed;
} qr_wifi_lease_t;

static inline bool qr_wifi_begin(qr_wifi_lease_t *lease)
{
    if (esp_wifi_get_ps(&lease->saved) != ESP_OK) {
        return false;
    }
    if (lease->saved == WIFI_PS_NONE) {
        return true;
    }
    lease->changed = esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK;
    return lease->changed;
}

static inline bool qr_wifi_end(qr_wifi_lease_t *lease)
{
    if (!lease->changed) {
        return true;
    }
    wifi_ps_type_t current;
    if (esp_wifi_get_ps(&current) != ESP_OK ||
        (current == WIFI_PS_NONE && esp_wifi_set_ps(lease->saved) != ESP_OK)) {
        return false;
    }
    lease->changed = false;
    return true;
}
#endif

// Control frames and microphone sends have different task owners.
static inline void qr_record_peak(atomic_uint *peak_ms, int64_t elapsed_us)
{
    unsigned sample = (unsigned)((elapsed_us + 999) / 1000);
    unsigned previous = atomic_load(peak_ms);
    while (sample > previous && !atomic_compare_exchange_weak(peak_ms, &previous, sample)) {
    }
}

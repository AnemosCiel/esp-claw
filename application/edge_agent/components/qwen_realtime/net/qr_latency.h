// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "esp_wifi.h"
#endif

#include "qr_wifi_ps.h"

// Control frames and microphone sends have different task owners.
static inline void qr_record_peak(atomic_uint *peak_ms, int64_t elapsed_us)
{
    unsigned sample = (unsigned)((elapsed_us + 999) / 1000);
    unsigned previous = atomic_load(peak_ms);
    while (sample > previous && !atomic_compare_exchange_weak(peak_ms, &previous, sample)) {
    }
}

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_wake_stats.h"

// One utterance must yield exactly one in-mode hit (none for the control).
// Even with padding all fixtures are shorter than the 6 s model timeout.
static inline bool qr_wake_probe_pass(const qr_wake_stats_t *stats, bool expect_match)
{
    return stats && stats->frames && stats->matches == (expect_match ? 1u : 0u) &&
           !stats->other && !stats->empty && !stats->timeouts;
}

#ifdef QR_WAKE_PROBE
#include "qr_wake.h"

// Startup only, before opening I2S. Caller cleans model state on return.
void qr_wake_probe_run(qr_wake_handle_t w, size_t chunk);
#endif

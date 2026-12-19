// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"

// Single owner, one run per boot. Keep PA muted. No microphone data leaves the worker.
esp_err_t w1_audio_start(void);

// Snapshot and roll the interval. Sequence, pending DMA work and failures are sticky.
// Allow >= 300 ms for baseline and >= 150 ms after the last flash operation.
esp_err_t w1_audio_report(const char *phase);
esp_err_t w1_audio_stop(void);

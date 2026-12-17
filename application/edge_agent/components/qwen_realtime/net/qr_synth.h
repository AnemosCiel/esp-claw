// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_audio.h"
#include "qr_config.h"

// RX only. One opportunity after a clean, ready foreground session.
// Idle polling reaps the result. A new wake revokes it without joining TLS.
void qr_synth_start(const qr_config_t *cfg, qr_audio_handle_t audio);
void qr_synth_collect(qr_audio_handle_t audio);
void qr_synth_cancel(void);

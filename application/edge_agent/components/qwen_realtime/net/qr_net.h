// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_audio.h"
#include "qr_config.h"

/* Start once at boot. On success cfg and audio are borrowed until reboot. */
esp_err_t qr_net_start(const qr_config_t *cfg, qr_audio_handle_t audio);

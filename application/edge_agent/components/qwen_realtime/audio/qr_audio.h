// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct qr_audio *qr_audio_handle_t;

enum { QR_AUDIO_FRAME_SAMPLES = 512 };

/** Boot-lifetime service. Call once, after NVS validation and before connecting. */
esp_err_t qr_audio_start(qr_audio_handle_t *out);

/** Thread-safe while the service is alive. NULL or sustained I2S/AEC failure returns true.
 * A failed path recovers after eight consecutive successful operations on that path. */
bool qr_audio_faulted(qr_audio_handle_t audio);

/** Enable capture delivery only after session.updated. False mutes and flushes both directions. */
void qr_audio_set_ready(qr_audio_handle_t audio, bool ready);

/** Single uplink consumer. Reads exactly one 32 ms, 16 kHz mono frame. */
bool qr_audio_read(qr_audio_handle_t audio, int16_t *pcm, size_t samples, uint32_t timeout_ms);

/** Queue a complete chunk of 24 kHz PCM16. False means disconnected or no space. */
bool qr_audio_write(qr_audio_handle_t audio, const int16_t *pcm, size_t samples);

/** Drain a response, including short replies below the prebuffer threshold. */
void qr_audio_finish(qr_audio_handle_t audio);

/** Mute the amplifier and discard unplayed samples without stopping microphone capture. */
void qr_audio_interrupt(qr_audio_handle_t audio);

/** First join network workers and stop calls into this handle, then release all audio resources. */
void qr_audio_stop(qr_audio_handle_t audio);

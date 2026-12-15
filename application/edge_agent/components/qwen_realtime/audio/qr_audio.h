// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct qr_audio *qr_audio_handle_t;

enum { QR_AUDIO_FRAME_SAMPLES = 512 };

/** Boot-lifetime service. Call once, after NVS validation and before connecting. */
esp_err_t qr_audio_start(qr_audio_handle_t *out, const char *voice);

/** Thread-safe while the service is alive. NULL or sustained I2S/AEC failure returns true.
 * A failed path recovers after eight consecutive successful operations on that path. */
bool qr_audio_faulted(qr_audio_handle_t audio);

/** Starts armed. A hit disarms recognition until the next explicit sleep. */
bool qr_audio_take_wake(qr_audio_handle_t audio);
void qr_audio_arm_wake(qr_audio_handle_t audio);

/** Active DAC output, queued ready cue, PA drain or residual echo hold. */
bool qr_audio_playing(qr_audio_handle_t audio);

/** Use the negotiated 16000/24000 Hz from session.updated. False (0 Hz) or an
 * invalid rate mutes and flushes both directions. */
void qr_audio_set_ready(qr_audio_handle_t audio, bool ready, unsigned output_hz);

/** Single uplink consumer. Reads exactly one 32 ms, 16 kHz mono frame. */
bool qr_audio_read(qr_audio_handle_t audio, int16_t *pcm, size_t samples, uint32_t timeout_ms);

/** Queue a complete chunk of PCM16 at the negotiated output rate. */
bool qr_audio_write(qr_audio_handle_t audio, const int16_t *pcm, size_t samples);

/** Drain a response, including short replies below the prebuffer threshold. */
void qr_audio_finish(qr_audio_handle_t audio);

/** Mute the amplifier and discard unplayed samples without stopping microphone capture. */
void qr_audio_interrupt(qr_audio_handle_t audio);

/** First join network workers and stop calls into this handle, then release all audio resources. */
void qr_audio_stop(qr_audio_handle_t audio);

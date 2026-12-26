// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_tone.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct qr_audio *qr_audio_handle_t;

enum { QR_AUDIO_FRAME_SAMPLES = 512 };

/** Boot-lifetime service. Call once after NVS validation and before connecting.
 * Only the generic build borrows the immutable voice until qr_audio_stop. */
esp_err_t qr_audio_start(qr_audio_handle_t *out, const char *voice);

/** RX only, at a new wake before cache preparation. Does not borrow voice. */
void qr_audio_set_voice(qr_audio_handle_t audio, const char *voice);

/** Thread-safe while the service is alive. NULL or sustained I2S/AEC failure returns true.
 * A failed path recovers after eight consecutive successful operations on that path. */
bool qr_audio_faulted(qr_audio_handle_t audio);

/** Single RX waiter, up to 1000 ms. Only an offline hit wakes RX and
 * disarms recognition until the next explicit sleep. Zero polls once. */
bool qr_audio_take_wake(qr_audio_handle_t audio, unsigned timeout_ms);
void qr_audio_arm_wake(qr_audio_handle_t audio);

/** RX claims the locally staged wake once, before the first connection attempt. */
void qr_audio_connecting(qr_audio_handle_t audio);

/** RX calls once after connecting and cache preparation, even on a miss.
 * Keep cache storage immutable until set_ready(false) ends the session. */
void qr_audio_cache_ready(qr_audio_handle_t audio);

/** After first set_ready(true), before TX. True requests a synthetic name
 * prompt for audible playback. On false, a cached wake without following
 * speech may refresh silently. Otherwise start normal uplink. */
bool qr_audio_wake_greeting(qr_audio_handle_t audio);

/** Per-wake latches. A claimed local reply permits a silent refresh only
 * until near speech wins. These flags are independent of TX authentication. */
bool qr_audio_wake_cached(qr_audio_handle_t audio);
bool qr_audio_wake_following(qr_audio_handle_t audio);

/** Non-consuming RX poll while waiting for the greeting audio. */
bool qr_audio_wake_continuing(qr_audio_handle_t audio);

/** Recheck a pending synthetic greeting before response.create and before playback.
 * TX remains blocked until speech wins (false) or final_check is true. */
bool qr_audio_wake_quiet(qr_audio_handle_t audio, bool final_check);

/** Once per wake, after set_ready(false). Queue a non-speech connection fault cue. */
void qr_audio_wake_failed(qr_audio_handle_t audio);
void qr_audio_idle_timeout(qr_audio_handle_t audio);
/** Queue a ring only in standby or between turns. Retry if audio is busy. */
bool qr_audio_beep(qr_audio_handle_t audio, qr_tone_kind_t kind);
bool qr_service_beep(qr_tone_kind_t kind);
bool qr_audio_alarm(qr_audio_handle_t audio);

/** Active DAC output, queued ready cue, PA drain or residual echo hold. */
bool qr_audio_playing(qr_audio_handle_t audio);

/** Current capture gate, including local cue/tail and deferred tool protection. */
bool qr_audio_listening(qr_audio_handle_t audio);

/** Use the negotiated 16000/24000 Hz from session.updated. False (0 Hz) or an
 * invalid rate mutes and flushes both directions. */
void qr_audio_set_ready(qr_audio_handle_t audio, bool ready, unsigned output_hz);

/** RX starts protection before consuming deltas. False if a local stop won the race. */
bool qr_audio_begin(qr_audio_handle_t audio);

/** Same protection, with a one-shot startup gate for a confirmed wake-only reply. */
bool qr_audio_begin_greeting(qr_audio_handle_t audio);

/** RX consumes the local stop exactly once. Also reject queued VAD from before release. */
bool qr_audio_poll(qr_audio_handle_t audio, int64_t arrival_us, bool *blocked, bool *tool_ready);

/** RX signals cancellation complete. Staged speech can now be released.
 * A local acknowledgement may already be playing if the user paused. */
void qr_audio_resume(qr_audio_handle_t audio);

/** Validate a batch again after encoding and before WS submission. */
bool qr_audio_can_send(qr_audio_handle_t audio, uint32_t epoch);

/** Single uplink consumer. Reads exactly one 32 ms, 16 kHz mono frame. */
bool qr_audio_read(qr_audio_handle_t audio, int16_t *pcm, size_t samples, uint32_t timeout_ms,
                   uint32_t *epoch);

/** Queue a complete chunk of PCM16 at the negotiated output rate. */
bool qr_audio_write(qr_audio_handle_t audio, const int16_t *pcm, size_t samples);

/** Drain a response, including short replies below the prebuffer threshold. */
void qr_audio_finish(qr_audio_handle_t audio, bool tool_pending);

/** Finish dispatch of a deferred tool batch. Sleep never reopens capture. */
void qr_audio_tool_done(qr_audio_handle_t audio);

/** Brief local tone for a slow tool. Capture resumes after the echo tail. */
void qr_audio_tool_cue(qr_audio_handle_t audio);

/** Mute the amplifier and discard unplayed samples without stopping microphone capture. */
void qr_audio_interrupt(qr_audio_handle_t audio);

/** First join network workers and stop calls into this handle, then release all audio resources. */
void qr_audio_stop(qr_audio_handle_t audio);

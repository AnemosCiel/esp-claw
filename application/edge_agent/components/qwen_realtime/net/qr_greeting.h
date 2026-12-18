// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_protocol.h"

// RX owner only. Begin exclusively for the manual wake-only QR_BEGIN.
// Feed decoded PCM before the matching QR_AUDIO event. Observe every event
// (including QR_BEGIN and QR_IGNORE) before freeing its borrowed JSON.
void qr_greeting_begin(const qr_session_t *s);
void qr_greeting_pcm(const int16_t *pcm, size_t samples);
void qr_greeting_event(const qr_session_t *s, qr_action_t action, const qr_event_t *event);

// Abort leaves an already verified greeting intact across later user turns.
// Publish once, only after the audio owner has retired its cached snapshot.
void qr_greeting_abort(void);
bool qr_greeting_publish(void);

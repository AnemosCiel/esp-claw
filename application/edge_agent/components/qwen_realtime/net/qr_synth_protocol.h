// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_protocol.h"

typedef struct {
    qr_session_t session;
    char pieces[128];
    bool requested;
    bool streaming;
    bool verified;
    bool finished;
} qr_synth_reply_t;

typedef enum {
    QR_SYNTH_ERROR, QR_SYNTH_UPDATE, QR_SYNTH_INPUT, QR_SYNTH_CREATE,
    QR_SYNTH_MORE, QR_SYNTH_AUDIO, QR_SYNTH_DONE,
} qr_synth_action_t;

// One zero-initialized reply per fresh socket. Always release event with
// qr_event_free, including on error. QR_SYNTH_AUDIO borrows event->value.
qr_synth_action_t qr_synth_accept(qr_synth_reply_t *reply, unsigned slot, const char *voice,
                                  const char *json, size_t length, qr_event_t *event);
bool qr_synth_update(char *dst, size_t cap, unsigned slot, const char *voice);

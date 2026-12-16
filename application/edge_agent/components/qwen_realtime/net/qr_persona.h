// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_config.h"
#include "qr_protocol.h"

// RX owns one PSRAM snapshot from local wake through all WSS retries. Only
// the active person's proposed edit needs undo storage, never the transcript.
typedef struct {
    qr_profile_t profile;
    qr_person_t before;
    bool loaded;
    bool staged;
    bool dirty;
} qr_persona_t;

void qr_persona_open(qr_persona_t *p, const qr_config_t *cfg);
bool qr_persona_update(qr_persona_t *p, const qr_config_t *cfg, char *dst, size_t cap);
void qr_persona_stage(qr_persona_t *p, const char *transcript);
void qr_persona_settle(qr_persona_t *p, const qr_session_t *s, bool drained);
qr_profile_result_t qr_persona_close(qr_persona_t *p);

// Writes a complete JSON string, including quotes. Zero denotes failure.
size_t qr_persona_instructions(char *dst, size_t cap, const char *voice, const qr_profile_t *profile);

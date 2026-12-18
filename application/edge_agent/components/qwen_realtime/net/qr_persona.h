// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_config.h"
#include "qr_protocol.h"

// These bounded excerpts never form part of the persistent profile.
typedef struct {
    char user[121];
    char reply[193];
} qr_exchange_t;

// RX owns one PSRAM snapshot from local wake through all WSS retries.
typedef struct {
    qr_profile_t profile;
    qr_person_t before;
    char endpoint[sizeof(((qr_config_t *)0)->ws_url)];
    qr_exchange_t prior;
    qr_exchange_t pending;
    bool collecting;
    bool loaded;
    bool staged;
    bool dirty;
} qr_persona_t;

void qr_persona_open(qr_persona_t *p, const qr_config_t *cfg);
bool qr_persona_update(qr_persona_t *p, const qr_config_t *cfg, char *dst, size_t cap);
bool qr_persona_prepare(qr_persona_t *p, const qr_config_t *cfg, char *dst, size_t cap, bool manual);
void qr_persona_stage(qr_persona_t *p, const char *transcript);
void qr_persona_begin(qr_persona_t *p, const qr_session_t *s);
void qr_persona_reply(qr_persona_t *p, const char *text);
void qr_persona_discard_turn(qr_persona_t *p);
void qr_persona_settle(qr_persona_t *p, const qr_session_t *s, bool drained);
qr_profile_result_t qr_persona_close(qr_persona_t *p);

// Writes a complete JSON string, including quotes. Zero denotes failure.
size_t qr_prefetch_instructions(char *dst, size_t cap, const char *voice);
size_t qr_persona_instructions(char *dst, size_t cap, const char *voice, const qr_profile_t *profile);
size_t qr_persona_instructions_context(char *dst, size_t cap, const char *voice, const qr_profile_t *profile,
                                       const char *prior_user, const char *prior_reply);

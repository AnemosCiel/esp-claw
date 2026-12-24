// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_config.h"
#include "qr_profile.h"
#include "qr_protocol.h"

#include "qr_update.h"

// RX owns one PSRAM snapshot from local wake through all WSS retries.
typedef struct {
    qr_profile_t profile;
#if !defined(S31_WAVE4) || S31_WAVE4 != 1
    qr_person_t before;
#endif
    char endpoint[sizeof(((qr_config_t *)0)->ws_url)];
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    qr_exchange_t prior[QR_HISTORY_TURNS]; // Oldest first, right aligned.
#else
    qr_exchange_t prior;
#endif
    qr_exchange_t pending;
    bool collecting;
    bool loaded;
#if !defined(S31_WAVE4) || S31_WAVE4 != 1
    bool staged;
    bool dirty;
#endif
} qr_persona_t;

#if defined(S31_WAVE4) && S31_WAVE4 == 1
// RX supplies the verified same-slot snapshot, including after cancellation.
// No I/O or cache mutation while audio may still borrow the greeting.
void qr_persona_refresh(qr_persona_t *p, const qr_profile_t *verified);
#endif
void qr_persona_open(qr_persona_t *p, const qr_config_t *cfg);
bool qr_persona_prepare(qr_persona_t *p,
#if defined(S31_WAVE3) && S31_WAVE3 == 1
                        qr_skill_set_t *skills,
#endif
                        const qr_config_t *cfg, char *dst, size_t cap, bool manual);
void qr_persona_stage(qr_persona_t *p, const char *transcript);
void qr_persona_begin(qr_persona_t *p, const qr_session_t *s);
void qr_persona_reply(qr_persona_t *p, const char *text);
void qr_persona_discard_turn(qr_persona_t *p);
void qr_persona_settle(qr_persona_t *p, const qr_session_t *s, bool drained);
qr_profile_result_t qr_persona_close(qr_persona_t *p);

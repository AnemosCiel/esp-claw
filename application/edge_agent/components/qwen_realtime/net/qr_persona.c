// SPDX-License-Identifier: Apache-2.0
#include "qr_persona.h"
#include "qr_update.h"

#include <string.h>

static bool trusted(const qr_config_t *cfg)
{
    // qr_config_valid checks the exact official host, path and model query.
    return qr_config_valid(cfg) && !qr_config_needs_workspace(cfg);
}

void qr_persona_open(qr_persona_t *p, const qr_config_t *cfg)
{
    memset(p, 0, sizeof(*p));
    if (trusted(cfg) && qr_profile_load(&p->profile) == QR_PROFILE_OK && qr_profile_valid(&p->profile)) {
        strcpy(p->endpoint, cfg->ws_url);
        p->loaded = true;
    } else {
        memset(&p->profile, 0, sizeof(p->profile));
    }
}

void qr_persona_stage(qr_persona_t *p, const char *transcript)
{
    if (!p->loaded) {
        return;
    }
    // A matching final ASR can precede response.created or follow response.done.
    qr_profile_excerpt(p->pending.user, sizeof(p->pending.user), transcript);
    if (!p->profile.active || p->staged) {
        return;
    }
    p->before = p->profile.people[p->profile.active - 1];
    p->staged = qr_profile_apply(&p->profile, transcript);
}

void qr_persona_discard_turn(qr_persona_t *p)
{
    p->collecting = false;
    memset(&p->pending, 0, sizeof(p->pending));
}

void qr_persona_begin(qr_persona_t *p, const qr_session_t *s)
{
    // Only the first, user-sourced response is eligible. Tool continuations
    // and unsolicited replies must not adopt a previous user's transcript.
    if (!p->loaded || !s->tools_allowed || s->asr == QR_ASR_NONE || s->asr == QR_ASR_STARTED) {
        qr_persona_discard_turn(p);
        return;
    }
    if (s->asr != QR_ASR_ACCEPTED) {
        memset(p->pending.user, 0, sizeof(p->pending.user));
    }
    memset(p->pending.reply, 0, sizeof(p->pending.reply));
    p->collecting = true;
}

void qr_persona_reply(qr_persona_t *p, const char *text)
{
    if (p->collecting) {
        qr_profile_excerpt(p->pending.reply, sizeof(p->pending.reply), text);
    }
}

void qr_persona_settle(qr_persona_t *p, const qr_session_t *s, bool drained)
{
    bool completed = s && s->turn_completed && drained && s->asr == QR_ASR_ACCEPTED;
    if (completed) {
        if (p->staged) {
            // Do not reintroduce a forgotten fact or replay an edit request.
            memset(&p->prior, 0, sizeof(p->prior));
        } else if (p->collecting && s->has_audio && !s->call_count &&
                   p->pending.user[0] && p->pending.reply[0]) {
            p->prior = p->pending;
        }
    }
    if ((completed || !s || s->asr == QR_ASR_NONE || s->asr == QR_ASR_STARTED) &&
        (p->collecting || p->pending.user[0])) {
        qr_persona_discard_turn(p);
    }
    if (!p->staged) {
        return;
    }
    if (!s || s->asr != QR_ASR_ACCEPTED) {
        p->profile.people[p->profile.active - 1] = p->before;
    } else if (completed) {
        p->dirty = true;
    } else {
        return;
    }
    p->staged = false;
}

bool qr_persona_prepare(qr_persona_t *p, const qr_config_t *cfg, char *dst, size_t cap, bool manual)
{
    // Reconnect with the same snapshot and confirmed edits. Never carry an
    // unfinished turn across sockets or reload a different active person.
    qr_persona_settle(p, NULL, false);
    if (p->loaded) {
        if (trusted(cfg) && !strcmp(cfg->ws_url, p->endpoint)) {
            // Never sacrifice the profile or its edit permissions for optional history.
            if (p->prior.user[0] && p->prior.reply[0] &&
                qr_session_update_context(dst, cap, cfg->model, cfg->voice, cfg->vad_mode,
                                          &p->profile, p->prior.user, p->prior.reply, manual)) {
                return true;
            }
            if (qr_session_update_context(dst, cap, cfg->model, cfg->voice, cfg->vad_mode,
                                          &p->profile, NULL, NULL, manual)) {
                return true;
            }
        }
        // Invalid endpoint or serialization failure: fall back without any
        // personal context or write access, including on subsequent retries.
        memset(p, 0, sizeof(*p));
    }
    return qr_session_update_context(dst, cap, cfg->model, cfg->voice, cfg->vad_mode, NULL, NULL, NULL, manual);
}

qr_profile_result_t qr_persona_close(qr_persona_t *p)
{
    qr_persona_settle(p, NULL, false);
    qr_profile_result_t result = p->loaded && p->dirty ? qr_profile_save(&p->profile) : QR_PROFILE_OK;
    // In particular, never retry a revision conflict against a newer profile.
    memset(p, 0, sizeof(*p));
    return result;
}

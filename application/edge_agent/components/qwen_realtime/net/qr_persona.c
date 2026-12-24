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
#if !defined(S31_WAVE4) || S31_WAVE4 != 1
    if (!p->profile.active || p->staged) {
        return;
    }
    p->before = p->profile.people[p->profile.active - 1];
    p->staged = qr_profile_apply(&p->profile, transcript);
#endif
}

void qr_persona_discard_turn(qr_persona_t *p)
{
    p->collecting = false;
    memset(&p->pending, 0, sizeof(p->pending));
}

#if defined(S31_WAVE4) && S31_WAVE4 == 1
void qr_persona_refresh(qr_persona_t *p, const qr_profile_t *verified)
{
    if (!p) return;
    if (!p->loaded || !qr_profile_valid(verified) || verified->active != p->profile.active) {
        memset(p, 0, sizeof(*p));
        return;
    }
    // A voice edit returns the full DATA record. Its tone may already be
    // pending for the next wake. Adopt only the people and new memory IDs.
    p->profile.revision = verified->revision;
    memcpy(p->profile.people, verified->people, sizeof(p->profile.people));
    memset(&p->prior, 0, sizeof(p->prior));
    qr_persona_discard_turn(p);
}
#endif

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
#if !defined(S31_WAVE4) || S31_WAVE4 != 1
        if (p->staged) {
            // Do not reintroduce a forgotten fact or replay an edit request.
            memset(&p->prior, 0, sizeof(p->prior));
        } else
#endif
        if (p->collecting && s->has_audio && !s->call_count &&
            p->pending.user[0] && p->pending.reply[0]) {
#if defined(S31_WAVE4) && S31_WAVE4 == 1
            memmove(p->prior, p->prior + 1, sizeof(p->prior) - sizeof(*p->prior));
            p->prior[QR_HISTORY_TURNS - 1] = p->pending;
#else
            p->prior = p->pending;
#endif
        }
    }
    if ((completed || !s || s->asr == QR_ASR_NONE || s->asr == QR_ASR_STARTED) &&
        (p->collecting || p->pending.user[0])) {
        qr_persona_discard_turn(p);
    }
#if !defined(S31_WAVE4) || S31_WAVE4 != 1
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
#endif
}

bool qr_persona_prepare(qr_persona_t *p,
#if defined(S31_WAVE3) && S31_WAVE3 == 1
                        qr_skill_set_t *skills,
#endif
                        const qr_config_t *cfg, char *dst, size_t cap, bool manual)
{
    // Reconnect with the same snapshot and confirmed edits. Never carry an
    // unfinished turn across sockets or reload a different active person.
    qr_persona_settle(p, NULL, false);
    if (p->loaded && (!trusted(cfg) || strcmp(cfg->ws_url, p->endpoint))) {
        memset(p, 0, sizeof(*p));
    }
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    // Trim oldest turns first if their JSON escaping would displace a tool.
    size_t first = p->loaded ? 0 : QR_HISTORY_TURNS;
    while (first < QR_HISTORY_TURNS && !p->prior[first].user[0]) ++first;
#else
    bool history = p->loaded && p->prior.user[0] && p->prior.reply[0];
#endif
    for (;;) {
        if (qr_session_update_context(
#if defined(S31_WAVE3) && S31_WAVE3 == 1
                skills,
#endif
#if defined(S31_WAVE4) && S31_WAVE4 == 1
                dst, cap, cfg, p->loaded ? &p->profile : NULL,
                (qr_history_t){p->prior + first, QR_HISTORY_TURNS - first}, manual)) return true;
        if (first == QR_HISTORY_TURNS) return false;
        ++first;
#else
                dst, cap, cfg->model, cfg->voice, cfg->vad_mode, p->loaded ? &p->profile : NULL,
                history ? p->prior.user : NULL, history ? p->prior.reply : NULL, manual)) return true;
        // Never sacrifice the profile or its edit permissions for optional history.
        if (history) history = false;
        else if (p->loaded) memset(p, 0, sizeof(*p));
        else return false;
#endif
    }
}

qr_profile_result_t qr_persona_close(qr_persona_t *p)
{
    qr_persona_settle(p, NULL, false);
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    qr_profile_result_t result = QR_PROFILE_OK;
#else
    qr_profile_result_t result = p->loaded && p->dirty ? qr_profile_save(&p->profile) : QR_PROFILE_OK;
#endif
    // In particular, never retry a revision conflict against a newer profile.
    memset(p, 0, sizeof(*p));
    return result;
}

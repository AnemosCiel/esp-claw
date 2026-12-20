// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "qr_profile.h"
#if defined(S31_WAVE3) && S31_WAVE3 == 1
#include "qr_skills.h"
#endif

// Outbound session.update messages. The caller owns the buffer and supplies
// any validated profile snapshot. No storage or session state is accessed.

// Manual synthetic wake only. No user context, tools or input transcription.
bool qr_prefetch_update(char *dst, size_t cap, const char *model, const char *voice);

// Live conversation, optionally holding VAD until the synthetic wake is committed.
// Wave 4 keeps the fixed tools and current profile intact. The persona owner
// retries without history before optional skills are reduced. On failure the
// writable destination is empty and no dynamic skills are offered.
bool qr_session_update_context(
#if defined(S31_WAVE3) && S31_WAVE3 == 1
                               qr_skill_set_t *skills,
#endif
                               char *dst, size_t cap, const char *model, const char *voice, const char *vad,
                               const qr_profile_t *profile,
                               const char *prior_user, const char *prior_reply, bool manual);

// Restore turn detection without sending instructions or tools a second time.
bool qr_restore_vad(char *dst, size_t cap, const char *vad);

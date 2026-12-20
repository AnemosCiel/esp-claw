// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_memory.h"

#if QR_PROFILE_DATA && defined(S31_WAVE4) && S31_WAVE4 == 1
// Internal to the profile owner. Only edit a disposable, validated DATA copy.
bool qr_memory_edit(qr_profile_t *p, const qr_memory_request_t *req);
// Pass NULL for validation only. Voice can also request a trimmed copy.
bool qr_profile_memory_text(const char *text, char out[QR_MEMORY_BYTES + 1]);
#endif

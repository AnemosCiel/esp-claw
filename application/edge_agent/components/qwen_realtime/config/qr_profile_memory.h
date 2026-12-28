// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_memory.h"

bool qr_memory_prune(qr_profile_t *p);
// Pass NULL for validation only. Voice can also request a trimmed copy.
bool qr_profile_memory_text(const char *text, char out[QR_MEMORY_BYTES + 1]);
bool qr_profile_auto_text(const char *text, char out[QR_MEMORY_BYTES + 1]);

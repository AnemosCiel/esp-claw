// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(S31_WAVE4) && S31_WAVE4 == 1
// Publish only after the boot timezone is installed and SNTP sets the clock.
void qr_time_mark_synced(void);
#endif

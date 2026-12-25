// SPDX-License-Identifier: Apache-2.0
#pragma once

// Publish only after the boot timezone is installed and SNTP sets the clock.
void qr_time_mark_synced(void);

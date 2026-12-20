// SPDX-License-Identifier: Apache-2.0
#pragma once

#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t level;
    bool muted;
    bool saved; // Confirmed on DATA, including readback. False while pending or failed.
} qr_volume_state_t;

// Boot only, after DATA startup and before starting clients. Defaults to 100, unmuted.
void qr_volume_init(void);
// One lock-free load, suitable for the render path.
qr_volume_state_t qr_volume_get(void);
// Task context. -1 preserves a field. A successful return means applied in RAM.
// Optional current(ctx) is rechecked in a critical section. It must be
// bounded and lock-free, with no I/O, side effects or re-entry.
bool qr_volume_set_guarded(int level, int muted, bool (*current)(void *), void *ctx);
// Call periodically from a non-realtime task. May wait for the DATA owner.
void qr_volume_poll(void);

#ifdef __cplusplus
}
#endif
#endif

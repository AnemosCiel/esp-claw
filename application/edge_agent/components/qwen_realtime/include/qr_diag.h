/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One physical wake, including reconnects. No identifiers or user content.
 * All counters saturate. A zero output_hz means no session has become ready. */
typedef struct {
    uint32_t output_hz;
    uint32_t connections;
    uint32_t vad_interrupts;
    uint32_t max_gap_ms;
    uint32_t dropped_frames;
    uint32_t stalls;
    uint32_t stall_ms;
    uint32_t worst_stall_ms;
    uint32_t overflows;
} qr_diag_t;

/* Snapshot of completed reporting intervals, retained through local sleep. */
void qr_diag_get(qr_diag_t *out);

/* RX owns the wake/connection lifecycle. Report each interval once, after
 * releasing audio locks and before the next wake. Times are milliseconds. */
void qr_diag_wake(void);
void qr_diag_connected(uint32_t output_hz);
void qr_diag_turn(uint32_t max_gap_ms, bool vad_interrupted);
void qr_diag_audio(uint32_t dropped_frames, uint32_t stalls, uint32_t stall_ms,
                   uint32_t worst_stall_ms, uint32_t overflows);

#ifdef __cplusplus
}
#endif

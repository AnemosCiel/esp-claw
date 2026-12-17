/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Stable numeric values exposed through the read-only diagnostics object. */
typedef enum {
    QR_WAKE_NONE = 0, QR_WAKE_PENDING = 1, QR_WAKE_READY = 2, QR_WAKE_IDLE = 3,
    QR_WAKE_TOOL = 4, QR_WAKE_FAILED = 5,
} qr_wake_state_t;

typedef enum {
    QR_ISSUE_NONE = 0, QR_ISSUE_WIFI = 1, QR_ISSUE_CLOCK = 2, QR_ISSUE_DNS = 3,
    QR_ISSUE_LINK = 4, QR_ISSUE_AUTH = 5, QR_ISSUE_LIMIT = 6, QR_ISSUE_RESERVED = 7,
    QR_ISSUE_HANDSHAKE = 8, QR_ISSUE_REPLY = 9, QR_ISSUE_TX = 10, QR_ISSUE_RX = 11,
    QR_ISSUE_LOCAL = 12, QR_ISSUE_ENDPOINT = 13,
} qr_issue_t;

/* Elapsed software intervals. The maxima can belong to different turns.
 * None of these timestamps measures acoustic onset at the speaker. */
typedef enum {
    QR_TIMING_CUE,    // Local wake hit to first cloud PCM block submitted to I2S.
    QR_TIMING_REPLY,  // Server speech end to first response audio event.
    QR_TIMING_BUFFER, // PCM enqueue to first response block submitted to I2S.
    QR_TIMING_STOP,   // Local interrupt hit to PA mute request.
} qr_timing_t;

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
    uint32_t wake_state;
    uint32_t last_issue; // Most recent issue this wake, even after recovery.
    uint32_t local_interrupts;
    uint32_t wake_cue_ms;
    uint32_t max_reply_ms;
    uint32_t max_buffer_ms;
    uint32_t max_stop_ms;
} qr_diag_t;

/* Boot-lifetime saturating counters. No persistent storage or content. */
typedef struct {
    uint32_t local_interrupts;
    uint32_t vad_interrupts;
    uint32_t stalls;
    uint32_t overflows;
    uint32_t server_cancelled;
    uint32_t server_incomplete;
    uint32_t link_errors; // Network or reply failure while QR_WAKE_READY.
} qr_interrupt_totals_t;

/* Snapshot of completed reporting intervals, retained through local sleep. */
void qr_diag_get(qr_diag_t *out);
void qr_diag_snapshot(qr_diag_t *out, qr_interrupt_totals_t *totals);
void qr_diag_server_stop(bool incomplete);

/* RX owns the wake/connection lifecycle. Report each interval once, after
 * releasing audio locks and before the next wake. Times are milliseconds. */
void qr_diag_wake(void);
void qr_diag_issue(qr_issue_t issue);
void qr_diag_end(bool by_tool);
void qr_diag_connected(uint32_t output_hz);
void qr_diag_turn(uint32_t max_gap_ms, bool vad_interrupted);
/* One report per observed interval. CUE records the first cloud playback per wake.
 * Every other interval requires a ready session. Each STOP increments local_interrupts.
 * Times round up to milliseconds, 0 on the wire means no observation. */
void qr_diag_timing(qr_timing_t kind, uint32_t elapsed_ms);
void qr_diag_audio(uint32_t dropped_frames, uint32_t stalls, uint32_t stall_ms,
                   uint32_t worst_stall_ms, uint32_t overflows);

#ifdef __cplusplus
}
#endif

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdatomic.h>
#include "ctrl_link.h"

// No arbitrary text enters this ring, even on malformed input.
typedef enum {
    CTRL_CONNECTED, CTRL_DISCONNECTED, CTRL_REQUEST, CTRL_STOP, CTRL_REJECTED,
    CTRL_BUSY, CTRL_TIMEOUT, CTRL_TX_FAILED, CTRL_REPLY_DROPPED
} ctrl_event_t;

enum { CTRL_LOG_COUNT = 64 };
typedef struct {
    // RX is the sole writer. Use only 32-bit atomics on the MCU.
    uint64_t next;
    atomic_uint version, lo, hi;
    struct {
        atomic_uint ms, event;
    } ring[CTRL_LOG_COUNT];
} ctrl_diag_t;

void ctrl_diag_init(ctrl_diag_t *diag);
void ctrl_diag_event(ctrl_diag_t *diag, ctrl_event_t event, uint32_t now_ms);
bool ctrl_diag_read(const ctrl_diag_t *diag, const char *line, ctrl_metrics_fn metrics,
                    char *out, size_t cap);

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdatomic.h>
#include "qr_protocol.h"

typedef struct qr_voice_job qr_voice_job_t;
typedef struct {
    _Atomic(qr_voice_job_t *) active; // RX owns this reference.
    _Atomic(qr_voice_job_t *) tx;     // RX publishes, TX consumes.
    const atomic_int *fault;
    const atomic_uint *packets;
    int64_t (*now_us)(void);
} qr_voice_lane_t;

typedef enum {
    QR_VOICE_IDLE, QR_VOICE_PENDING, QR_VOICE_RESUMED, QR_VOICE_STALE, QR_VOICE_ALLOC
} qr_voice_state_t;

// Lane and fault slot live for the entire service. RX invalidates before reset,
// before replacing a turn, and before joining TX. It never joins the VM.
void qr_voice_init(qr_voice_lane_t *lane, const atomic_int *fault, const atomic_uint *packets,
                   int64_t (*now_us)(void));
uint32_t qr_voice_epoch(void);
qr_voice_state_t qr_voice_submit(qr_voice_lane_t *lane, qr_session_t *s,
                                 uint32_t epoch, int64_t deadline_us);
void qr_voice_cancel(qr_voice_lane_t *lane);
bool qr_voice_holds(const qr_voice_lane_t *lane);
// RX calls before parsing a packet and after draining the queue (arrival_us = 0). Older packets
// cannot acknowledge a response.create issued after their arrival.
qr_voice_state_t qr_voice_poll(qr_voice_lane_t *lane, qr_session_t *s, int64_t arrival_us);

// TX only. False means a write failed, never a reason to repeat a tool.
bool qr_voice_transmit(qr_voice_lane_t *lane, bool (*send)(void *, const char *, size_t), void *ctx);

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdatomic.h>
#include "qr_protocol.h"
#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include "qr_persona.h"
#include "qr_indicator.h"
#endif

typedef struct qr_voice_job qr_voice_job_t;
typedef struct {
    _Atomic(qr_voice_job_t *) active; // RX owns this reference.
    _Atomic(qr_voice_job_t *) tx;     // RX publishes, TX consumes.
    const atomic_int *fault;
    const atomic_uint *packets;
    int64_t (*now_us)(void);
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    qr_persona_t *persona; // RX only. Never borrowed by a cancelled worker.
    const char *default_city; // RX wake snapshot. Copied into each retained job.
    bool reload_profile;
#endif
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
#if defined(S31_WAVE4) && S31_WAVE4 == 1
// RX display only. A physical clip takes precedence over the network.
// Never treat synthetic cache traffic as a foreground user turn.
qr_indicator_voice_t qr_voice_indicator(const qr_voice_lane_t *lane, const qr_session_t *s, bool ready,
                                        bool refreshing, bool playing, int64_t now_us);
// Bind after reset, before the first packet. Observe revocation before
// decrementing the pending-packet counter, including delayed ASR failures.
void qr_voice_bind(qr_voice_lane_t *lane, qr_session_t *s, qr_action_history_t *history,
                   qr_persona_t *persona);
void qr_voice_observe(qr_voice_lane_t *lane, const qr_session_t *s);
// RX, after joining TX and before preparing a reconnect on the same wake.
void qr_voice_reload(qr_voice_lane_t *lane, const qr_config_t *cfg);
#endif
bool qr_voice_holds(const qr_voice_lane_t *lane);
// RX calls before parsing a packet and after draining the queue (arrival_us = 0). Older packets
// cannot acknowledge a response.create issued after their arrival.
qr_voice_state_t qr_voice_poll(qr_voice_lane_t *lane, qr_session_t *s, int64_t arrival_us);

// TX only. False means a write failed, never a reason to repeat a tool.
bool qr_voice_transmit(qr_voice_lane_t *lane, bool (*send)(void *, const char *, size_t), void *ctx);

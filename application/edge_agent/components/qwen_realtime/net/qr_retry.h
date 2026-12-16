// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#include "qr_protocol.h"
#include "../include/qr_diag.h"

typedef enum {
    NET_OK, NET_LINK, NET_AUTH, NET_LIMIT, NET_REPLY, NET_HANDSHAKE,
    NET_FRAME, NET_BACKLOG, NET_TX, NET_ALLOC, NET_REDIRECT, NET_LOG, NET_DNS, NET_SLEEP, NET_VOICE, NET_WIFI,
} net_fault_t;

// Expiry during a handshake is distinct from silence after a ready session.
// Only an explicit resolver or voice registration failure names that subsystem.
static inline qr_issue_t qr_session_issue(net_fault_t fault, bool ready, bool by_tool)
{
    if (by_tool) {
        return QR_ISSUE_NONE;
    }
    switch (fault) {
    case NET_OK: return QR_ISSUE_NONE;
    case NET_SLEEP: return ready ? QR_ISSUE_NONE : QR_ISSUE_HANDSHAKE;
    case NET_WIFI: return QR_ISSUE_WIFI;
    case NET_DNS: return QR_ISSUE_DNS;
    case NET_LINK: return QR_ISSUE_LINK;
    case NET_AUTH: return QR_ISSUE_AUTH;
    case NET_LIMIT: return QR_ISSUE_LIMIT;
    case NET_VOICE: return QR_ISSUE_VOICE;
    case NET_HANDSHAKE: return QR_ISSUE_HANDSHAKE;
    case NET_REPLY: return QR_ISSUE_REPLY;
    case NET_TX: return QR_ISSUE_TX;
    case NET_FRAME:
    case NET_BACKLOG: return QR_ISSUE_RX;
    case NET_ALLOC:
    case NET_LOG: return QR_ISSUE_LOCAL;
    case NET_REDIRECT: return QR_ISSUE_ENDPOINT;
    }
    return QR_ISSUE_NONE;
}

// Once connected, a lost video turn requires another local wake. A command
// that missed the ASR grace period cannot affect a later reconnect.
static inline bool qr_video_needs_wake(const qr_session_t *s, bool video)
{
    return video || (s->asr == QR_ASR_ACCEPTED && s->followup.request == QR_VIDEO_MODE &&
                     s->followup.hold_uplink);
}

// Preserve the original handshake and watchdog limits. On follow-ups
// only, allow a packet already in the receive queue before expiry to claim
// its arrival time. A stalled RX task cannot revive an old conversation.
static inline net_fault_t qr_receive_deadline(qr_dialog_t *dialog, int64_t now_us,
                                              bool speaking, bool playing, int64_t handshake_us,
                                              int64_t arrival_us)
{
    int64_t check_us = now_us;
    if (!handshake_us && !speaking && !playing && arrival_us > 0 &&
        arrival_us < dialog->followup_deadline_us && now_us >= dialog->followup_deadline_us &&
        now_us - arrival_us <= 250000) {
        check_us = arrival_us;
    }
    if (!qr_dialog_poll(dialog, check_us, speaking, playing)) {
        return NET_SLEEP;
    }
    return handshake_us && now_us >= handshake_us ? NET_HANDSHAKE : NET_OK;
}

static inline uint32_t qr_reply_elapsed_ms(int64_t speech_end_us, int64_t first_delta_us)
{
    if (speech_end_us <= 0 || first_delta_us < speech_end_us) {
        return 0;
    }
    uint64_t ms = ((uint64_t)(first_delta_us - speech_end_us) + 999) / 1000;
    return ms > UINT32_MAX ? UINT32_MAX : ms ? (uint32_t)ms : 1;
}

static inline void qr_first_fault(atomic_int *fault, net_fault_t reason)
{
    int ok = NET_OK;
    atomic_compare_exchange_strong(fault, &ok, (int)reason);
}

typedef struct {
    unsigned general_sec;
    unsigned dns_sec;
} qr_retry_t;

// DNS failures can already spend seconds inside lwIP. Bound only the extra
// delay and keep unrelated failures on their existing backoff schedule.
static inline unsigned qr_retry_delay(qr_retry_t *retry, net_fault_t fault, bool stable)
{
    enum { RETRY_MIN_SEC = 2, RETRY_MAX_SEC = 60, DNS_MAX_SEC = 8 };
    if (stable) {
        *retry = (qr_retry_t){0};
    }
    if (fault == NET_DNS) {
        unsigned delay = retry->dns_sec ? retry->dns_sec : RETRY_MIN_SEC;
        retry->dns_sec = delay < DNS_MAX_SEC ? delay * 2 : DNS_MAX_SEC;
        return delay;
    }
    retry->dns_sec = 0;
    unsigned delay = retry->general_sec ? retry->general_sec : RETRY_MIN_SEC;
    if (fault == NET_AUTH || fault == NET_LIMIT || fault == NET_REDIRECT || fault == NET_REPLY) {
        delay = RETRY_MAX_SEC;
    }
    retry->general_sec = delay < RETRY_MAX_SEC / 2 ? delay * 2 : RETRY_MAX_SEC;
    return delay;
}

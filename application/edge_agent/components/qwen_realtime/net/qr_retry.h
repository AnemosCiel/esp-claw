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

// Check the previous turn state before dispatch. An onset or handshake
// queued while the task slept must not revive an expired connection.
static inline net_fault_t qr_receive_deadline(qr_dialog_t *dialog, int64_t now_us,
                                              bool speaking, bool playing, int64_t handshake_us)
{
    if (!qr_dialog_poll(dialog, now_us, speaking, playing)) {
        return NET_SLEEP;
    }
    return handshake_us && now_us >= handshake_us ? NET_HANDSHAKE : NET_OK;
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

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdatomic.h>

typedef enum {
    NET_OK, NET_LINK, NET_AUTH, NET_LIMIT, NET_REPLY, NET_HANDSHAKE,
    NET_FRAME, NET_BACKLOG, NET_TX, NET_ALLOC, NET_REDIRECT, NET_LOG, NET_DNS,
} net_fault_t;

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

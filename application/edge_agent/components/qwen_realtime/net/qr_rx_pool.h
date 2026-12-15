// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_protocol.h"

enum { QR_RX_SLOTS = 12 };

typedef struct {
    char slots[QR_RX_SLOTS][QR_MESSAGE_MAX + 1];
    int16_t decoded[QR_MESSAGE_MAX * 3 / 4 / sizeof(int16_t)];
} qr_rx_pool_t;

// RX owns the pool for a whole wake, including any WSS retries. Callers
// must join the callback and retire all slot references before release.
static inline bool qr_rx_pool_acquire(qr_rx_pool_t **pool, void *(*allocate)(size_t))
{
    if (!*pool) {
        *pool = allocate(sizeof(**pool));
    }
    return *pool != NULL;
}

static inline void qr_rx_pool_release(qr_rx_pool_t **pool, void (*dispose)(void *))
{
    qr_rx_pool_t *old = *pool;
    *pool = NULL;
    if (old) {
        dispose(old);
    }
}

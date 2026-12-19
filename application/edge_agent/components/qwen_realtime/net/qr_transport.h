// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#ifdef ESP_PLATFORM
#include "esp_transport.h"
#endif

typedef struct qr_transport qr_transport_t;
typedef struct {
    unsigned tls_ms, ws_ms;
    bool ticket_attempt, cold_retry;
} qr_connect_stats_t;
typedef struct {
    bool tx_timeout, rx_timeout, nodelay;
} qr_io_stats_t;

// RX owns this single-service gate. Always close after joining WS and TX,
// including a failed open. The returned WS parent is borrowed until close.
qr_transport_t *qr_transport_create(void);
void qr_transport_destroy(qr_transport_t *link);
void qr_transport_reset(qr_transport_t *link);
esp_transport_handle_t qr_transport_open(qr_transport_t *link, atomic_int *fault,
                                         const char *url, bool prefetch);
void qr_transport_stop(qr_transport_t *link);
qr_io_stats_t qr_transport_stats(const qr_transport_t *link);
void qr_transport_close(qr_transport_t *link, const char *save_url);
void qr_transport_expire(qr_transport_t *link, const char *url); // NULL discards any saved ticket.

// WS callback only.
bool qr_transport_redirected(const qr_transport_t *link);
qr_connect_stats_t qr_transport_connected(qr_transport_t *link);
void qr_transport_frame_progress(qr_transport_t *link, int offset, int total, int count);

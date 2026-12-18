// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#include "qr_retry.h"

#ifdef ESP_PLATFORM
#include <fcntl.h>
#include <sys/select.h>
#include "lwip/sockets.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "esp_transport.h"
#include "esp_transport_ssl.h"
#include "esp_crt_bundle.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static bool qr_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static bool qr_nodelay(int fd)
{
    int on = 1;
    return setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on)) == 0;
}

static int qr_wait_socket(int fd, int ms, bool write)
{
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(fd, &fds);
    struct timeval tv = {.tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000};
    return select(fd + 1, write ? NULL : &fds, write ? &fds : NULL, NULL, &tv);
}
#endif

#if defined(CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS) && defined(CONFIG_MBEDTLS_SSL_PROTO_TLS1_2) && \
    !defined(CONFIG_MBEDTLS_SSL_PROTO_TLS1_3)
#define QR_TLS_CACHE 1
#else
#define QR_TLS_CACHE 0
#endif

static inline bool qr_ticket_valid(const char *saved, const char *url, int64_t expires, int64_t now)
{
    return now < expires && !strcmp(saved, url);
}

// qr_net_start reserves one service until reboot. IDF 6.1.1 CLOSE directly
// interprets the WS parent's context as a native TLS context. Keep application
// state out of that slot and never own or cast the borrowed TLS context.
typedef struct {
    esp_transport_handle_t tls;
    esp_transport_handle_t gate;
    SemaphoreHandle_t io;
    atomic_int *fault;          // session owner joins WS before resetting this slot
    atomic_bool stopped;
    atomic_bool tx_pending;     // exclusive mbedTLS retry, even while select is unlocked
    int64_t tx_deadline_us;     // WS TX lock serializes poll -> header -> optional payload
    bool attempted;             // WebSocket task only
    bool prefetch;              // Immutable until the WS task exits.
    bool ticket_attempt;
    bool cold_retry;
    int64_t ticket_expires;
    int64_t connect_us, tls_us;
    bool redirected;
    bool nodelay;
    atomic_bool tx_timeout;
    atomic_bool rx_timeout;
    int fd;
    int64_t deadline_us;        // reset on Upgrade and each complete wire frame
} qr_transport_t;

static qr_transport_t qr_link;

#ifdef ESP_PLATFORM
static esp_transport_handle_t qr_new_tls(void)
{
    esp_transport_handle_t tls = esp_transport_ssl_init();
    if (tls) {
        esp_transport_ssl_crt_bundle_attach(tls, esp_crt_bundle_attach);
    }
    return tls;
}
#endif

#if QR_TLS_CACHE
// Only inside the first connect callback, before Upgrade or any WS writes.
// The gate borrows the native context, so replace it before freeing the old one.
static bool qr_replace_tls(void)
{
    esp_transport_handle_t fresh = qr_new_tls();
    if (!fresh) return false;
    void *ctx = esp_transport_get_context_data(fresh);
    if (!ctx || esp_transport_set_context_data(qr_link.gate, ctx) != ESP_OK) {
        esp_transport_destroy(fresh);
        return false;
    }
    esp_transport_destroy(qr_link.tls);
    qr_link.tls = fresh;
    return true;
}
#endif

static int qr_connect_once(esp_transport_handle_t t, const char *host, int port, int timeout)
{
    if (t != qr_link.gate || atomic_load(&qr_link.stopped)) {
        return -1;
    }
    // Client 1.8 follows 3xx even when auto reconnect is off.
    if (qr_link.attempted) {
        qr_link.redirected = true;
        return -1;
    }
    qr_link.attempted = true;
    qr_link.connect_us = esp_timer_get_time();
#if QR_TLS_CACHE
    if (qr_link.ticket_expires && qr_link.connect_us >= qr_link.ticket_expires) {
        if (!qr_replace_tls()) return -1;
    } else {
        qr_link.ticket_attempt = qr_link.ticket_expires != 0;
    }
#endif
    int result = esp_transport_connect(qr_link.tls, host, port, timeout);
#if QR_TLS_CACHE
    if (result < 0 && qr_link.ticket_attempt && timeout > 0) {
        esp_tls_error_handle_t err = esp_transport_get_error_handle(qr_link.tls);
        int64_t deadline = qr_link.connect_us + (int64_t)timeout * 1000;
        // set_session can fail without setting an ESP error in IDF 6.1.1.
        if (err && !err->esp_tls_flags && (err->last_error == ESP_OK ||
            err->last_error == ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED) &&
            !atomic_load(&qr_link.stopped) && esp_timer_get_time() < deadline && qr_replace_tls()) {
            int left = (int)((deadline - esp_timer_get_time()) / 1000);
            if (left > 0 && !atomic_load(&qr_link.stopped)) {
                qr_link.cold_retry = true;
                result = esp_transport_connect(qr_link.tls, host, port, left);
            }
        }
    }
#endif
    qr_link.tls_us = esp_timer_get_time();
    if (result < 0) {
        // IDF copies the connect error into the TLS foundation. The custom
        // gate has no foundation, so the later WS event loses this detail.
        esp_tls_error_handle_t error = esp_transport_get_error_handle(qr_link.tls);
        if (error && error->last_error == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
            qr_first_fault(qr_link.fault, NET_DNS);
        }
        return -1;
    }
    qr_link.fd = esp_transport_get_socket(qr_link.tls);
    if (qr_link.fd < 0 || !qr_nonblock(qr_link.fd)) {
        return -1;
    }
    // IDF transport_ws writes the frame header and body separately. A
    // platform lacking TCP_NODELAY may still carry a normal conversation.
    qr_link.nodelay = qr_nodelay(qr_link.fd);
    return 0;
}

static int qr_time_left_ms(int64_t deadline)
{
    int64_t us = deadline - esp_timer_get_time();
    return us > 0 ? (int)((us + 999) / 1000) : 0;
}

// Socket waits run outside the mbedTLS lock. A readable TCP socket may
// contain only part of a TLS record, so the actual I/O must be nonblocking.
static int qr_tls_poll_read(esp_transport_handle_t t, int timeout)
{
    if (t != qr_link.gate || timeout < 0 || atomic_load(&qr_link.stopped)) {
        return -1;
    }
    if (xSemaphoreTake(qr_link.io, pdMS_TO_TICKS(timeout)) != pdTRUE) {
        return 0;
    }
    if (atomic_load(&qr_link.tx_pending)) {
        xSemaphoreGive(qr_link.io);
        if (timeout > 0) {
            vTaskDelay(1);
        }
        return 0;
    }
    int ready = esp_transport_poll_read(qr_link.tls, 0); // includes cached plaintext
    xSemaphoreGive(qr_link.io);
    // An idle client normally sleeps in select for a second. Keep the
    // speculative connection interruptible when a real wake needs RX.
    if (qr_link.prefetch && timeout > 50) timeout = 50;
    return ready || timeout <= 0 ? ready : qr_wait_socket(qr_link.fd, timeout, false);
}

static int qr_tls_read(esp_transport_handle_t t, char *buf, int len, int timeout)
{
    if (t != qr_link.gate || timeout <= 0 || len <= 0) {
        return -1;
    }
    if (!qr_link.deadline_us) {
        qr_link.deadline_us = esp_timer_get_time() + (int64_t)timeout * 1000;
    }
    while (!atomic_load(&qr_link.stopped) && esp_timer_get_time() < qr_link.deadline_us) {
        if (xSemaphoreTake(qr_link.io, pdMS_TO_TICKS(qr_time_left_ms(qr_link.deadline_us))) != pdTRUE) {
            return -1;
        }
        // A pending mbedTLS write must resume with the same data. In
        // particular, RX cannot consume a record requested by WANT_READ.
        if (atomic_load(&qr_link.tx_pending)) {
            xSemaphoreGive(qr_link.io);
            vTaskDelay(1);
            continue;
        }
        int n = atomic_load(&qr_link.stopped) || esp_timer_get_time() >= qr_link.deadline_us
                ? -1 : esp_transport_read(qr_link.tls, buf, len, 0);
        xSemaphoreGive(qr_link.io);
        if (n != 0) {
            return n;
        }
        int64_t left = qr_link.deadline_us - esp_timer_get_time();
        if (left <= 0) break;
        int ms = (int)((left + 999) / 1000);
        bool slice = qr_link.prefetch && ms > 50;
        int ready = qr_wait_socket(qr_link.fd, slice ? 50 : ms, false);
        if (ready < 0 || (!ready && !slice)) break;
    }
    // ws_read_payload passes 0 through unchanged, and client 1.8 loops
    // without advancing payload_offset. Only idle poll may return timeout 0.
    if (esp_timer_get_time() >= qr_link.deadline_us) {
        atomic_store(&qr_link.rx_timeout, true);
    }
    return -1;
}

static void qr_tls_frame_progress(int offset, int total, int count)
{
    if (offset >= 0 && total >= offset && count == total - offset) {
        qr_link.deadline_us = 0;
    }
}

static int qr_tls_poll_write(esp_transport_handle_t t, int timeout)
{
    if (t != qr_link.gate || timeout < 0 || atomic_load(&qr_link.stopped)) {
        return -1;
    }
    // IDF _ws_write polls exactly once per frame, including header-only
    // control frames. The next poll replaces the previous frame's deadline.
    qr_link.tx_deadline_us = esp_timer_get_time() + (int64_t)timeout * 1000;
    int ready = qr_wait_socket(qr_link.fd, timeout, true);
    if (!ready && timeout > 0) {
        atomic_store(&qr_link.tx_timeout, true);
    }
    return ready;
}

static int qr_tls_write(esp_transport_handle_t t, const char *buf, int len, int timeout)
{
    if (t != qr_link.gate || len < 0 || (!buf && len) || atomic_load(&qr_link.stopped)) {
        return -1;
    }
    if (!len) {
        return 0;
    }
    // Upgrade directly writes its request without a preceding WS poll.
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout * 1000;
    if (qr_link.tx_deadline_us && qr_link.tx_deadline_us < deadline) {
        deadline = qr_link.tx_deadline_us;
    }
    int offset = 0;
    while (!atomic_load(&qr_link.stopped)) {
        int ms = qr_time_left_ms(deadline);
        if (!ms || xSemaphoreTake(qr_link.io, pdMS_TO_TICKS(ms)) != pdTRUE) {
            break;
        }
        int n = -1;
        if (!atomic_load(&qr_link.stopped) && esp_timer_get_time() < deadline) {
            n = esp_transport_write(qr_link.tls, buf + offset, len - offset, 0);
        }
        bool complete = n == len - offset;
        atomic_store(&qr_link.tx_pending, !complete);
        xSemaphoreGive(qr_link.io);
        if (complete) {
            if (!atomic_load(&qr_link.stopped) && esp_timer_get_time() <= deadline) {
                return len;
            }
            break;
        }
        // esp_mbedtls_write may return bytes already accepted, or WANT
        // without consuming any. Never report a partial WS frame upstream.
        if (n > 0 && n < len - offset) {
            offset += n;
        } else if (n != 0 && n != ESP_TLS_ERR_SSL_WANT_WRITE && n != ESP_TLS_ERR_SSL_WANT_READ) {
            break;
        }
        ms = qr_time_left_ms(deadline);
        if (!ms || atomic_load(&qr_link.stopped) ||
            qr_wait_socket(qr_link.fd, ms, n != ESP_TLS_ERR_SSL_WANT_READ) <= 0) {
            break;
        }
        // A spuriously ready fd must not busy-loop on a zero-progress write.
        if (n <= 0 && qr_time_left_ms(deadline) == ms && !atomic_load(&qr_link.stopped)) {
            vTaskDelay(1);
        }
    }
    // Never resume RX on a connection with a half-written frame.
    if (esp_timer_get_time() >= deadline) {
        atomic_store(&qr_link.tx_timeout, true);
    }
    atomic_store(&qr_link.stopped, true);
    atomic_store(&qr_link.tx_pending, false);
    return -1;
}

static int qr_tls_close(esp_transport_handle_t t)
{
    if (t != qr_link.gate) {
        return -1;
    }
    // Either client task can abort. Only RX destroys TLS after TX and WS exit.
    atomic_store(&qr_link.stopped, true);
    return 0;
}

static void qr_tls_reset_observations(void)
{
    qr_link.ticket_expires = 0;
    qr_link.ticket_attempt = qr_link.cold_retry = false;
    qr_link.nodelay = false;
    atomic_store(&qr_link.rx_timeout, false);
    atomic_store(&qr_link.tx_timeout, false);
}

static bool qr_tls_bind(atomic_int *fault)
{
    qr_link.fault = fault;
    qr_link.tx_deadline_us = 0;
    atomic_store(&qr_link.tx_pending, false);
    qr_link.attempted = false;
    qr_link.redirected = false;
    qr_tls_reset_observations();
    qr_link.deadline_us = 0;
    atomic_store(&qr_link.stopped, false);
    void *ctx = esp_transport_get_context_data(qr_link.tls);
    return ctx && esp_transport_set_context_data(qr_link.gate, ctx) == ESP_OK &&
           esp_transport_set_func(qr_link.gate, qr_connect_once, qr_tls_read, qr_tls_write,
                                  qr_tls_close, qr_tls_poll_read, qr_tls_poll_write, NULL) == ESP_OK;
}

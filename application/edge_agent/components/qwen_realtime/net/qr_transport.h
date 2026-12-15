// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>

#ifdef ESP_PLATFORM
#include <fcntl.h>
#include <sys/select.h>
#include "esp_timer.h"
#include "esp_transport.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static bool qr_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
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

// qr_net_start reserves one service until reboot. IDF 6.1.1 CLOSE directly
// interprets the WS parent's context as a native TLS context. Keep application
// state out of that slot and never own or cast the borrowed TLS context.
typedef struct {
    esp_transport_handle_t tls;
    esp_transport_handle_t gate;
    SemaphoreHandle_t io;
    atomic_bool stopped;
    bool attempted;             // WebSocket task only
    bool redirected;
    int fd;
    int64_t deadline_us;        // reset on Upgrade and each complete wire frame
} qr_transport_t;

static qr_transport_t qr_link;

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
    if (esp_transport_connect(qr_link.tls, host, port, timeout) < 0) {
        return -1;
    }
    qr_link.fd = esp_transport_get_socket(qr_link.tls);
    return qr_link.fd >= 0 && qr_nonblock(qr_link.fd) ? 0 : -1;
}

// Socket waits run outside the mbedTLS lock. A readable TCP socket may
// contain only part of a TLS record, so the actual I/O must be nonblocking.
static int qr_tls_poll_read(esp_transport_handle_t t, int timeout)
{
    if (t != qr_link.gate || atomic_load(&qr_link.stopped) ||
        xSemaphoreTake(qr_link.io, portMAX_DELAY) != pdTRUE) {
        return -1;
    }
    int ready = esp_transport_poll_read(qr_link.tls, 0); // includes cached plaintext
    xSemaphoreGive(qr_link.io);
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
        if (xSemaphoreTake(qr_link.io, portMAX_DELAY) != pdTRUE) {
            return -1;
        }
        int n = esp_transport_read(qr_link.tls, buf, len, 0);
        xSemaphoreGive(qr_link.io);
        if (n != 0) {
            return n;
        }
        int64_t left = qr_link.deadline_us - esp_timer_get_time();
        if (left <= 0 || qr_wait_socket(qr_link.fd, (int)((left + 999) / 1000), false) <= 0) {
            break;
        }
    }
    // ws_read_payload passes 0 through unchanged, and client 1.8 loops
    // without advancing payload_offset. Only idle poll may return timeout 0.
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
    return t == qr_link.gate && timeout >= 0 && !atomic_load(&qr_link.stopped)
           ? qr_wait_socket(qr_link.fd, timeout, true) : -1;
}

static int qr_tls_write(esp_transport_handle_t t, const char *buf, int len, int timeout)
{
    if (t != qr_link.gate || timeout <= 0 || atomic_load(&qr_link.stopped) ||
        xSemaphoreTake(qr_link.io, pdMS_TO_TICKS(timeout)) != pdTRUE) {
        return -1;
    }
    int n = atomic_load(&qr_link.stopped) ? -1 : esp_transport_write(qr_link.tls, buf, len, 0);
    xSemaphoreGive(qr_link.io);
    // A short write has already committed a different WS payload length.
    return n == len ? n : -1;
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

static bool qr_tls_bind(void)
{
    qr_link.attempted = false;
    qr_link.redirected = false;
    qr_link.deadline_us = 0;
    atomic_store(&qr_link.stopped, false);
    void *ctx = esp_transport_get_context_data(qr_link.tls);
    return ctx && esp_transport_set_context_data(qr_link.gate, ctx) == ESP_OK &&
           esp_transport_set_func(qr_link.gate, qr_connect_once, qr_tls_read, qr_tls_write,
                                  qr_tls_close, qr_tls_poll_read, qr_tls_poll_write, NULL) == ESP_OK;
}

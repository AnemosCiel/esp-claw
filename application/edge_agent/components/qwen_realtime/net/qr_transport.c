// SPDX-License-Identifier: Apache-2.0
#include "qr_transport.h"
#include "qr_config.h"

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
struct qr_transport {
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
#if QR_TLS_CACHE
    esp_transport_handle_t cached_tls;
    int64_t expires_us;
    char ticket_url[sizeof(((qr_config_t *)0)->ws_url)];
#endif
};

// Only the IDF gate callbacks need a singleton lookup. The borrowed native
// context cannot hold a back pointer. qr_net_start admits just one service.
static qr_transport_t service;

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
    if (!ctx || esp_transport_set_context_data(service.gate, ctx) != ESP_OK) {
        esp_transport_destroy(fresh);
        return false;
    }
    esp_transport_destroy(service.tls);
    service.tls = fresh;
    return true;
}
#endif

static int qr_connect_once(esp_transport_handle_t t, const char *host, int port, int timeout)
{
    if (t != service.gate || atomic_load(&service.stopped)) {
        return -1;
    }
    // Client 1.8 follows 3xx even when auto reconnect is off.
    if (service.attempted) {
        service.redirected = true;
        return -1;
    }
    service.attempted = true;
    service.connect_us = esp_timer_get_time();
#if QR_TLS_CACHE
    if (service.ticket_expires && service.connect_us >= service.ticket_expires) {
        if (!qr_replace_tls()) return -1;
    } else {
        service.ticket_attempt = service.ticket_expires != 0;
    }
#endif
    int result = esp_transport_connect(service.tls, host, port, timeout);
#if QR_TLS_CACHE
    if (result < 0 && service.ticket_attempt && timeout > 0) {
        esp_tls_error_handle_t err = esp_transport_get_error_handle(service.tls);
        int64_t deadline = service.connect_us + (int64_t)timeout * 1000;
        // set_session can fail without setting an ESP error in IDF 6.1.1.
        if (err && !err->esp_tls_flags && (err->last_error == ESP_OK ||
            err->last_error == ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED) &&
            !atomic_load(&service.stopped) && esp_timer_get_time() < deadline && qr_replace_tls()) {
            int left = (int)((deadline - esp_timer_get_time()) / 1000);
            if (left > 0 && !atomic_load(&service.stopped)) {
                service.cold_retry = true;
                result = esp_transport_connect(service.tls, host, port, left);
            }
        }
    }
#endif
    service.tls_us = esp_timer_get_time();
    if (result < 0) {
        // IDF copies the connect error into the TLS foundation. The custom
        // gate has no foundation, so the later WS event loses this detail.
        esp_tls_error_handle_t error = esp_transport_get_error_handle(service.tls);
        if (error && error->last_error == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
            qr_first_fault(service.fault, NET_DNS);
        }
        return -1;
    }
    service.fd = esp_transport_get_socket(service.tls);
    if (service.fd < 0 || !qr_nonblock(service.fd)) {
        return -1;
    }
    // IDF transport_ws writes the frame header and body separately. A
    // platform lacking TCP_NODELAY may still carry a normal conversation.
    service.nodelay = qr_nodelay(service.fd);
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
    if (t != service.gate || timeout < 0 || atomic_load(&service.stopped)) {
        return -1;
    }
    if (xSemaphoreTake(service.io, pdMS_TO_TICKS(timeout)) != pdTRUE) {
        return 0;
    }
    if (atomic_load(&service.tx_pending)) {
        xSemaphoreGive(service.io);
        if (timeout > 0) {
            vTaskDelay(1);
        }
        return 0;
    }
    int ready = esp_transport_poll_read(service.tls, 0); // includes cached plaintext
    xSemaphoreGive(service.io);
    // An idle client normally sleeps in select for a second. Keep the
    // speculative connection interruptible when a real wake needs RX.
    if (service.prefetch && timeout > 50) timeout = 50;
    return ready || timeout <= 0 ? ready : qr_wait_socket(service.fd, timeout, false);
}

static int qr_tls_read(esp_transport_handle_t t, char *buf, int len, int timeout)
{
    if (t != service.gate || timeout <= 0 || len <= 0) {
        return -1;
    }
    if (!service.deadline_us) {
        service.deadline_us = esp_timer_get_time() + (int64_t)timeout * 1000;
    }
    while (!atomic_load(&service.stopped) && esp_timer_get_time() < service.deadline_us) {
        if (xSemaphoreTake(service.io, pdMS_TO_TICKS(qr_time_left_ms(service.deadline_us))) != pdTRUE) {
            return -1;
        }
        // A pending mbedTLS write must resume with the same data. In
        // particular, RX cannot consume a record requested by WANT_READ.
        if (atomic_load(&service.tx_pending)) {
            xSemaphoreGive(service.io);
            vTaskDelay(1);
            continue;
        }
        int n = atomic_load(&service.stopped) || esp_timer_get_time() >= service.deadline_us
                ? -1 : esp_transport_read(service.tls, buf, len, 0);
        xSemaphoreGive(service.io);
        if (n != 0) {
            return n;
        }
        int64_t left = service.deadline_us - esp_timer_get_time();
        if (left <= 0) break;
        int ms = (int)((left + 999) / 1000);
        bool slice = service.prefetch && ms > 50;
        int ready = qr_wait_socket(service.fd, slice ? 50 : ms, false);
        if (ready < 0 || (!ready && !slice)) break;
    }
    // ws_read_payload passes 0 through unchanged, and client 1.8 loops
    // without advancing payload_offset. Only idle poll may return timeout 0.
    if (esp_timer_get_time() >= service.deadline_us) {
        atomic_store(&service.rx_timeout, true);
    }
    return -1;
}

void qr_transport_frame_progress(qr_transport_t *link, int offset, int total, int count)
{
    if (offset >= 0 && total >= offset && count == total - offset) {
        link->deadline_us = 0;
    }
}

static int qr_tls_poll_write(esp_transport_handle_t t, int timeout)
{
    if (t != service.gate || timeout < 0 || atomic_load(&service.stopped)) {
        return -1;
    }
    // IDF _ws_write polls exactly once per frame, including header-only
    // control frames. The next poll replaces the previous frame's deadline.
    service.tx_deadline_us = esp_timer_get_time() + (int64_t)timeout * 1000;
    int ready = qr_wait_socket(service.fd, timeout, true);
    if (!ready && timeout > 0) {
        atomic_store(&service.tx_timeout, true);
    }
    return ready;
}

static int qr_tls_write(esp_transport_handle_t t, const char *buf, int len, int timeout)
{
    if (t != service.gate || len < 0 || (!buf && len) || atomic_load(&service.stopped)) {
        return -1;
    }
    if (!len) {
        return 0;
    }
    // Upgrade directly writes its request without a preceding WS poll.
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout * 1000;
    if (service.tx_deadline_us && service.tx_deadline_us < deadline) {
        deadline = service.tx_deadline_us;
    }
    int offset = 0;
    while (!atomic_load(&service.stopped)) {
        int ms = qr_time_left_ms(deadline);
        if (!ms || xSemaphoreTake(service.io, pdMS_TO_TICKS(ms)) != pdTRUE) {
            break;
        }
        int n = -1;
        if (!atomic_load(&service.stopped) && esp_timer_get_time() < deadline) {
            n = esp_transport_write(service.tls, buf + offset, len - offset, 0);
        }
        bool complete = n == len - offset;
        atomic_store(&service.tx_pending, !complete);
        xSemaphoreGive(service.io);
        if (complete) {
            if (!atomic_load(&service.stopped) && esp_timer_get_time() <= deadline) {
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
        if (!ms || atomic_load(&service.stopped) ||
            qr_wait_socket(service.fd, ms, n != ESP_TLS_ERR_SSL_WANT_READ) <= 0) {
            break;
        }
        // A spuriously ready fd must not busy-loop on a zero-progress write.
        if (n <= 0 && qr_time_left_ms(deadline) == ms && !atomic_load(&service.stopped)) {
            vTaskDelay(1);
        }
    }
    // Never resume RX on a connection with a half-written frame.
    if (esp_timer_get_time() >= deadline) {
        atomic_store(&service.tx_timeout, true);
    }
    atomic_store(&service.stopped, true);
    atomic_store(&service.tx_pending, false);
    return -1;
}

static int qr_tls_close(esp_transport_handle_t t)
{
    if (t != service.gate) {
        return -1;
    }
    // Either client task can abort. Only RX destroys TLS after TX and WS exit.
    atomic_store(&service.stopped, true);
    return 0;
}

void qr_transport_reset(qr_transport_t *link)
{
    link->ticket_expires = 0;
    link->ticket_attempt = link->cold_retry = false;
    link->nodelay = false;
    atomic_store(&link->rx_timeout, false);
    atomic_store(&link->tx_timeout, false);
}

static bool qr_tls_bind(qr_transport_t *link, atomic_int *fault)
{
    link->fault = fault;
    link->tx_deadline_us = 0;
    atomic_store(&link->tx_pending, false);
    link->attempted = false;
    link->redirected = false;
    qr_transport_reset(link);
    link->deadline_us = 0;
    atomic_store(&link->stopped, false);
    void *ctx = esp_transport_get_context_data(link->tls);
    return ctx && esp_transport_set_context_data(link->gate, ctx) == ESP_OK &&
           esp_transport_set_func(link->gate, qr_connect_once, qr_tls_read, qr_tls_write,
                                  qr_tls_close, qr_tls_poll_read, qr_tls_poll_write, NULL) == ESP_OK;
}

qr_transport_t *qr_transport_create(void)
{
    if (service.io) return NULL;
    service.io = xSemaphoreCreateMutex();
    return service.io ? &service : NULL;
}

void qr_transport_expire(qr_transport_t *link, const char *url)
{
#if QR_TLS_CACHE
    if (link->cached_tls && (!url || !qr_ticket_valid(link->ticket_url, url, link->expires_us,
                                                      esp_timer_get_time()))) {
        esp_transport_destroy(link->cached_tls);
        link->cached_tls = NULL;
        link->expires_us = 0;
    }
#else
    (void)link;
    (void)url;
#endif
}

esp_transport_handle_t qr_transport_open(qr_transport_t *link, atomic_int *fault,
                                         const char *url, bool prefetch)
{
    qr_transport_expire(link, url);
#if QR_TLS_CACHE
    link->tls = link->cached_tls;
    int64_t expires = link->tls ? link->expires_us : 0;
    link->cached_tls = NULL;
    link->expires_us = 0;
#endif
    if (!link->tls) link->tls = qr_new_tls();
    if (!link->tls) return NULL;
    link->gate = esp_transport_init();
    if (!link->gate || !qr_tls_bind(link, fault)) return NULL;
    link->prefetch = prefetch;
#if QR_TLS_CACHE
    link->ticket_expires = expires;
#endif
    return link->gate;
}

void qr_transport_stop(qr_transport_t *link)
{
    atomic_store(&link->stopped, true);
}

bool qr_transport_redirected(const qr_transport_t *link)
{
    return link->redirected;
}

qr_connect_stats_t qr_transport_connected(qr_transport_t *link)
{
    link->deadline_us = 0;
    return (qr_connect_stats_t){
        .tls_ms = (unsigned)((link->tls_us - link->connect_us) / 1000),
        .ws_ms = (unsigned)((esp_timer_get_time() - link->tls_us) / 1000),
        .ticket_attempt = link->ticket_attempt,
        .cold_retry = link->cold_retry,
    };
}

qr_io_stats_t qr_transport_stats(const qr_transport_t *link)
{
    return (qr_io_stats_t){
        .tx_timeout = atomic_load(&link->tx_timeout),
        .rx_timeout = atomic_load(&link->rx_timeout),
        .nodelay = link->nodelay,
    };
}

void qr_transport_close(qr_transport_t *link, const char *save_url)
{
    if (link->gate) {
        esp_transport_destroy(link->gate);
        link->gate = NULL;
    }
    qr_transport_expire(link, NULL);
#if QR_TLS_CACHE
    // SAVE may succeed with NULL. USE checks it and arms cfg.client_session.
    // Never SAVE again on that object, as doing so would invalidate cfg.
    if (save_url && strlen(save_url) < sizeof(link->ticket_url) && link->tls &&
        !link->redirected && !link->ticket_expires &&
        !atomic_load(&link->tx_timeout) && !atomic_load(&link->rx_timeout) &&
        esp_transport_ssl_session_ticket_operation(link->tls, ESP_TRANSPORT_SESSION_TICKET_SAVE) == ESP_OK &&
        esp_transport_ssl_session_ticket_operation(link->tls, ESP_TRANSPORT_SESSION_TICKET_USE) == ESP_OK &&
        esp_transport_close(link->tls) == 0) {
        strcpy(link->ticket_url, save_url);
        link->expires_us = esp_timer_get_time() + 5 * 60 * 1000000LL;
        link->cached_tls = link->tls;
        link->tls = NULL;
    }
#else
    (void)save_url;
#endif
    if (link->tls) {
        esp_transport_destroy(link->tls);
        link->tls = NULL;
    }
}

void qr_transport_destroy(qr_transport_t *link)
{
    if (!link) return;
    qr_transport_close(link, NULL);
    vSemaphoreDelete(link->io);
    link->io = NULL;
}

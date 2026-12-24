// SPDX-License-Identifier: Apache-2.0
#include "qr_probe.h"

#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include "qwen_realtime.h"
#include "s31_json.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef QR_PROBE_HOST
#include "esp_crt_bundle.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "esp_tls_crypto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/dns.h"
#include "lwip/sockets.h"
#include "lwip/tcpip.h"
#endif

// One synchronous HTTPS request owns its own TLS connection and receive
// buffer. RX never takes a lock or waits for it. A completed short prefetch
// also revokes probes started before it.
static atomic_uint voice_epoch;
static atomic_flag probing = ATOMIC_FLAG_INIT;

void qr_probe_voice_active(bool active)
{
    unsigned epoch = atomic_load(&voice_epoch);
    if ((epoch & 1u) != (unsigned)active) atomic_fetch_add(&voice_epoch, 1);
}

enum { PROBE_CAP = 8192 };
typedef struct {
    unsigned epoch;
    int64_t deadline;
    char host[96];
    char data[PROBE_CAP + 1];
    size_t used;
} probe_t;

static bool live(const probe_t *p)
{
    return atomic_load(&voice_epoch) == p->epoch && esp_timer_get_time() < p->deadline;
}

static const char *event_result(const char *json, size_t len)
{
    cJSON *root = s31_json_parse(json, len, PROBE_CAP, 16, 512);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "type"));
    const char *result = "network";
    if (type && !strcmp(type, "session.created")) {
        result = "ok";
    } else if (type && !strcmp(type, "error")) {
        const cJSON *err = cJSON_GetObjectItemCaseSensitive(root, "error");
        const char *code = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(err, "code"));
        if (code && (!strcmp(code, "InvalidApiKey") || !strcmp(code, "InvalidApiKeyError") ||
                     !strcmp(code, "invalid_api_key") || !strcmp(code, "AccessDenied"))) result = "auth";
        if (code && (!strcmp(code, "Throttling") || !strcmp(code, "RateLimitExceeded") ||
                     !strcmp(code, "QuotaExceeded") || !strcmp(code, "insufficient_quota"))) result = "quota";
    }
    cJSON_Delete(root);
    return result;
}

// Return NULL only while waiting for more data. Never pass through header
// text or follow a Location. The one permitted upgrade must answer our nonce.
static const char *upgrade(probe_t *p, const char *accept)
{
    p->data[p->used] = 0;
    char *end = strstr(p->data, "\r\n\r\n");
    if (!end) return NULL;
    if (strncmp(p->data, "HTTP/1.1 ", 9) || end - p->data < 12 ||
        (p->data[12] != ' ' && p->data[12] != '\r')) return "network";
    const char *status = p->data + 9;
    if (!strncmp(status, "401", 3) || !strncmp(status, "403", 3)) return "auth";
    if (!strncmp(status, "429", 3)) return "quota";
    if (strncmp(status, "101", 3)) return "network";
    bool matched = false, ws = false, connection = false;
    char *line = strstr(p->data, "\r\n") + 2;
    while (line < end) {
        char *next = strstr(line, "\r\n");
        *next = 0;
        char *value = strchr(line, ':');
        if (!value) return "network";
        *value++ = 0;
        value += strspn(value, " \t");
        for (char *tail = next; tail > value && (tail[-1] == ' ' || tail[-1] == '\t'); ) *--tail = 0;
        if (!strcasecmp(line, "Sec-WebSocket-Accept")) {
            if (matched || strcmp(value, accept)) return "network";
            matched = true;
        } else if (!strcasecmp(line, "Upgrade")) {
            ws = !strcasecmp(value, "websocket");
        } else if (!strcasecmp(line, "Connection")) {
            while (*value) {
                value += strspn(value, ", \t");
                size_t n = strcspn(value, ", \t");
                if (n == 7 && !strncasecmp(value, "upgrade", n)) connection = true;
                value += n;
            }
        }
        line = next + 2;
    }
    if (!matched || !ws || !connection) return "network";
    p->used -= (size_t)(end + 4 - p->data);
    memmove(p->data, end + 4, p->used);
    return "upgraded";
}

// Collect just the first unmasked text message, including continuation
// frames and a frame coalesced with the HTTP response.
static const char *first_event(probe_t *p, size_t *payload, bool *started)
{
    while (p->used - *payload >= 2) {
        unsigned char *frame = (unsigned char *)p->data + *payload;
        unsigned opcode = frame[0] & 15;
        bool fin = frame[0] & 128;
        size_t header = 2, len = frame[1];
        if ((frame[0] & 112) || len >= 127 || opcode != (*started ? 0u : 1u)) return "network";
        if (len == 126) {
            if (p->used - *payload < 4) return NULL;
            header = 4;
            len = frame[2] * 256u + frame[3];
            if (len < 126) return "network";
        }
        if (len + header > PROBE_CAP - *payload) return "network";
        if (len + header > p->used - *payload) return NULL;
        p->used -= header;
        memmove(frame, frame + header, p->used - *payload);
        *payload += len;
        *started = true;
        if (fin) return event_result(p->data, *payload);
    }
    return NULL;
}

// DNS can outlive a request. Keep the callback's address storage independent
// of the HTTPS stack and free it when both owners have finished.
typedef struct {
    atomic_uint refs;
    atomic_bool done;
    char host[96], ip[IPADDR_STRLEN_MAX];
} lookup_t;

static void release_lookup(lookup_t *lookup)
{
    if (atomic_fetch_sub(&lookup->refs, 1) == 1) free(lookup);
}

static void resolved(const char *name, const ip_addr_t *addr, void *arg)
{
    (void)name;
    lookup_t *lookup = arg;
    if (addr) ipaddr_ntoa_r(addr, lookup->ip, sizeof(lookup->ip));
    atomic_store(&lookup->done, true);
    release_lookup(lookup);
}

static void start_dns(void *arg)
{
    lookup_t *lookup = arg;
    ip_addr_t addr;
    err_t rc = dns_gethostbyname(lookup->host, &addr, resolved, lookup);
    if (rc != ERR_INPROGRESS) resolved(NULL, rc == ERR_OK ? &addr : NULL, lookup);
}

static bool resolve(const probe_t *p, char *ip)
{
    lookup_t *lookup = calloc(1, sizeof(*lookup));
    if (!lookup) return false;
    atomic_init(&lookup->refs, 2);
    atomic_init(&lookup->done, false);
    strcpy(lookup->host, p->host);
    if (tcpip_try_callback(start_dns, lookup) != ERR_OK) {
        free(lookup);
        return false;
    }
    while (live(p) && !atomic_load(&lookup->done)) vTaskDelay(1);
    bool ok = atomic_load(&lookup->done) && lookup->ip[0];
    if (ok) strcpy(ip, lookup->ip);
    release_lookup(lookup);
    return ok;
}

static bool retry_io(int n)
{
    return n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE;
}

// Use the SDK's cryptographic primitives with a fresh RFC 6455 nonce.
// The generic WS transport can log the entire request on write failure.
static bool send_upgrade(probe_t *p, esp_tls_t *tls, const qr_config_t *cfg, char *accept)
{
    unsigned char nonce[16], key[25] = {0}, digest[20];
    char challenge[61];
    size_t n;
    esp_fill_random(nonce, sizeof(nonce));
    if (esp_crypto_base64_encode(key, sizeof(key), &n, nonce, sizeof(nonce)) || n != 24) return false;
    snprintf(challenge, sizeof(challenge), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", (char *)key);
    if (esp_crypto_sha1((const unsigned char *)challenge, 60, digest) ||
        esp_crypto_base64_encode((unsigned char *)accept, 29, &n, digest, sizeof(digest)) || n != 28) return false;
    accept[28] = 0;
    int len = snprintf(p->data, sizeof(p->data),
                       "GET %s HTTP/1.1\r\nHost: %s\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n"
                       "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: %s\r\nAuthorization: Bearer %s\r\n\r\n",
                       strchr(cfg->ws_url + 6, '/'), p->host, (char *)key, cfg->api_key);
    if (len <= 0 || len > PROBE_CAP) return false;
    int sent = 0;
    while (sent < len && live(p)) {
        int rc = esp_tls_conn_write(tls, p->data + sent, len - sent);
        if (rc > 0) sent += rc;
        else if (retry_io(rc)) vTaskDelay(1);
        else return false;
    }
    memset(p->data, 0, len);
    return sent == len;
}

static const char *exchange(probe_t *p, esp_tls_t *tls, const qr_config_t *cfg)
{
    char ip[IPADDR_STRLEN_MAX], accept[29];
    if (!resolve(p, ip)) return "dns";
    // Connect to the resolved address so no unbounded synchronous name
    // lookup occurs. Keep the original host for SNI and CA verification.
    esp_tls_cfg_t options = {.crt_bundle_attach = esp_crt_bundle_attach, .common_name = p->host,
                             .non_block = true};
    int rc = 0;
    while (!rc && live(p)) {
        int left = (int)((p->deadline - esp_timer_get_time()) / 1000);
        if (left <= 0) return "network";
        options.timeout_ms = left;
        rc = esp_tls_conn_new_async(ip, strlen(ip), 443, &options, tls);
        if (!rc) vTaskDelay(1);
    }
    if (rc != 1) return "tls";
    if (!send_upgrade(p, tls, cfg, accept)) return "network";
    bool upgraded = false, started = false;
    size_t payload = 0;
    while (p->used < PROBE_CAP && live(p)) {
        rc = esp_tls_conn_read(tls, p->data + p->used, PROBE_CAP - p->used);
        if (retry_io(rc)) {
            vTaskDelay(1);
            continue;
        }
        if (rc <= 0) break;
        p->used += rc;
        if (!upgraded) {
            const char *status = upgrade(p, accept);
            if (!status) continue;
            if (strcmp(status, "upgraded")) return status;
            upgraded = true;
        }
        const char *result = first_event(p, &payload, &started);
        if (result) return result;
    }
    return "network";
}

const char *qr_probe_connection(const qr_config_t *cfg)
{
    if (!qr_config_valid(cfg) || qr_config_needs_workspace(cfg) || !cfg->api_key[0]) return "invalid";
    unsigned epoch = atomic_load(&voice_epoch);
    if ((epoch & 1u) || atomic_flag_test_and_set(&probing)) return "busy";
    const char *result = "network";
    probe_t *p = calloc(1, sizeof(*p));
    if (p) {
        p->epoch = epoch;
        p->deadline = esp_timer_get_time() + 5400000; // Reserve one TCP slow tick for teardown.
        const char *host = cfg->ws_url + 6;
        size_t len = (size_t)(strchr(host, '/') - host);
        esp_tls_t *tls = esp_tls_init();
        if (tls && len < sizeof(p->host) && live(p)) {
            memcpy(p->host, host, len);
            result = exchange(p, tls, cfg);
        }
        if (tls) {
#ifndef QR_PROBE_HOST
            // Even a nonblocking lwIP close can wait for a FIN allocation
            // when out of memory. Limit its retry to the next TCP poll.
            int fd;
            if (esp_tls_get_conn_sockfd(tls, &fd) == ESP_OK && fd >= 0) {
                struct timeval tv = {.tv_usec = 1000};
                setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            }
#endif
            esp_tls_conn_destroy(tls);
        }
        if (!live(p)) result = atomic_load(&voice_epoch) == epoch ? "network" : "busy";
        volatile unsigned char *bytes = (volatile unsigned char *)p;
        for (size_t i = 0; i < sizeof(*p); ++i) bytes[i] = 0;
        free(p);
    }
    atomic_flag_clear(&probing);
    return result;
}
#endif

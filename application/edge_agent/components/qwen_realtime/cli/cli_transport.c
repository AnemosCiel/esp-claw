// SPDX-License-Identifier: Apache-2.0
#include "cli_internal.h"
#include "driver/uart.h"
#include "engine.h"
#include "s31_json.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "lwip/sockets.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CLIENTS = 3, EVENT_COUNT = 32, PORT = 2323 };
typedef enum { COMMAND, MESSAGE, RESPONSE, EVENT } action_t;
typedef struct {
    uint32_t source, epoch;
    action_t action;
    char line[];
} work_t;

static QueueHandle_t commands, io;
static _Atomic(claw_cli_send_fn) adapters[CLI_SERVER + 1];
static pthread_mutex_t event_lock = PTHREAD_MUTEX_INITIALIZER;
static cJSON *events[EVENT_COUNT];
static uint64_t last_seq;

void claw_cli_bind(unsigned kind, claw_cli_send_fn send)
{
    atomic_store(&adapters[kind], send);
}

static void remember(const char *text)
{
    cJSON *msg = s31_json_parse(text, strlen(text), 2 * CLI_LINE_MAX, 1, 5);
    if (!msg) return;
    pthread_mutex_lock(&event_lock);
    size_t pos = last_seq % EVENT_COUNT;
    cJSON_AddNumberToObject(msg, "seq", ++last_seq);
    cJSON_Delete(events[pos]);
    events[pos] = msg;
    pthread_mutex_unlock(&event_lock);
}

cJSON *claw_cli_events(uint64_t since)
{
    cJSON *out = cli_ok();
    cJSON *list = cJSON_AddArrayToObject(out, "events");
    pthread_mutex_lock(&event_lock);
    if (since > last_seq) since = 0;
    if (last_seq - since > EVENT_COUNT) since = last_seq - EVENT_COUNT;
    while (since < last_seq) cJSON_AddItemToArray(list, cJSON_Duplicate(events[since++ % EVENT_COUNT], true));
    cJSON_AddNumberToObject(out, "seq", last_seq);
    pthread_mutex_unlock(&event_lock);
    return out;
}

static bool post(uint32_t source, action_t action, const char *line, size_t len)
{
    QueueHandle_t queue = action == COMMAND ? commands : io;
    if (!queue) return false;
    work_t *work = malloc(sizeof(*work) + len + 1);
    if (!work) return false;
    work->source = source;
    work->epoch = engine_epoch();
    work->action = action;
    memcpy(work->line, line, len);
    work->line[len] = 0;
    if (xQueueSend(queue, &work, 0)) return true;
    free(work);
    return false;
}

bool cli_event(uint32_t source, const char *json)
{
    return post(source, EVENT, json, strlen(json));
}

static void response(uint32_t source, const char *json)
{
    post(source, RESPONSE, json, strlen(json));
}

bool claw_cli_submit(uint32_t source, const char *line, size_t len)
{
    if (!line || !len || len > CLI_LINE_MAX || memchr(line, 0, len)) {
        response(source, "{\"ok\":false,\"error\":\"invalid_line\"}");
        return false;
    }
    // Lua messages must also reach a synchronous cli exec waiting in cli.recv.
    bool msg = line[0] == '{' || (len >= 4 && !memcmp(line, "lua ", 4));
    if (post(source, msg ? MESSAGE : COMMAND, line, len)) return true;
    response(source, "{\"ok\":false,\"error\":\"busy\"}");
    return false;
}

static void send_json(uint32_t source, const char *json)
{
    unsigned kind = claw_cli_kind(source);
    for (unsigned i = CLI_UART; i <= CLI_SERVER; ++i) {
        claw_cli_send_fn send = atomic_load(&adapters[i]);
        if (send && (!source || kind == i)) send(source, json);
    }
}

static void worker(void *arg)
{
    QueueHandle_t queue = arg;
    work_t *w;
    for (;;) {
        if (!xQueueReceive(queue, &w, portMAX_DELAY)) continue;
        if (w->action == COMMAND || w->action == MESSAGE) {
            if (w->epoch != engine_epoch()) response(w->source, "{\"ok\":false,\"error\":\"stopped\"}");
            else claw_cli_dispatch(w->source, w->line, w->action == MESSAGE ? send_json : response);
        } else {
            if (w->action == EVENT && (!w->source || w->source == CLI_WEB)) remember(w->line);
            send_json(w->source, w->line);
        }
        free(w);
    }
}

typedef struct {
    size_t used;
    char line[CLI_LINE_MAX + 1];
} reader_t;

static void feed(reader_t *r, uint32_t source, const char *buf, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        char c = buf[i];
        if (c == '\n' || c == '\r') {
            r->line[r->used > CLI_LINE_MAX ? CLI_LINE_MAX : r->used] = 0;
            if (r->used && (source != CLI_UART || claw_cli_recognizes(r->line)))
                claw_cli_submit(source, r->line, r->used);
            r->used = 0;
        } else if (r->used < CLI_LINE_MAX) {
            r->line[r->used++] = c;
        } else r->used = CLI_LINE_MAX + 1;
    }
}

static void uart_send(uint32_t source, const char *json)
{
    (void)source;
    printf("%s\n", json);
}

static void uart_task(void *arg)
{
    (void)arg;
    // Keep the boot console's pins, baud rate and VFS log sink unchanged.
    if (!uart_is_driver_installed(UART_NUM_0) &&
        uart_driver_install(UART_NUM_0, 8192, 0, 0, NULL, 0) != ESP_OK) {
        ESP_LOGW("claw_cli", "UART0 RX unavailable");
        vTaskDeleteWithCaps(NULL);
        return;
    }
    claw_cli_bind(CLI_UART, uart_send);
    reader_t r = {0};
    char buf[256];
    for (;;) {
        int n = uart_read_bytes(UART_NUM_0, buf, sizeof(buf), portMAX_DELAY);
        if (n > 0) feed(&r, CLI_UART, buf, n);
    }
}

typedef struct { int fd; uint32_t source; reader_t reader; } peer_t;
static peer_t *peers;
static pthread_mutex_t peers_lock = PTHREAD_MUTEX_INITIALIZER;

static void tcp_send(uint32_t source, const char *json)
{
    pthread_mutex_lock(&peers_lock);
    for (unsigned i = 0; i < CLIENTS; ++i) {
        peer_t *peer = &peers[i];
        if (!peer->source || (source && source != peer->source)) continue;
        const char *data = json;
        size_t left = strlen(data);
        while (left) {
            int n = send(peer->fd, data, left, 0);
            if (n <= 0) break;
            left -= n;
            data += n;
        }
        if (left || send(peer->fd, "\n", 1, 0) != 1) shutdown(peer->fd, SHUT_RDWR);
    }
    pthread_mutex_unlock(&peers_lock);
}

static void accept_peer(int listener)
{
    int fd = accept(listener, NULL, NULL);
    if (fd < 0) return;
    struct timeval timeout = {.tv_usec = 200000};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    pthread_mutex_lock(&peers_lock);
    for (unsigned i = 0; i < CLIENTS; ++i) {
        if (peers[i].source) continue;
        peers[i].source = claw_cli_connect(CLI_TCP);
        if (!peers[i].source) break;
        peers[i].fd = fd;
        peers[i].reader.used = 0;
        fd = -1;
        break;
    }
    pthread_mutex_unlock(&peers_lock);
    if (fd >= 0) close(fd);
}

static void tcp_task(void *arg)
{
    (void)arg;
    peers = calloc(CLIENTS, sizeof(*peers));
    int listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY),
                               .sin_port = htons(PORT)};
    if (listener < 0 || !peers || bind(listener, (struct sockaddr *)&addr, sizeof(addr)) ||
        listen(listener, CLIENTS)) {
        if (listener >= 0) close(listener);
        free(peers);
        ESP_LOGW("claw_cli", "TCP 2323 unavailable");
        vTaskDeleteWithCaps(NULL);
        return;
    }
    claw_cli_bind(CLI_TCP, tcp_send);
    for (;;) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(listener, &set);
        int max_fd = listener;
        for (unsigned i = 0; i < CLIENTS; ++i) {
            if (!peers[i].source) continue;
            FD_SET(peers[i].fd, &set);
            if (peers[i].fd > max_fd) max_fd = peers[i].fd;
        }
        if (select(max_fd + 1, &set, NULL, NULL, NULL) < 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        for (unsigned i = 0; i < CLIENTS; ++i) {
            peer_t *peer = &peers[i];
            if (!peer->source || !FD_ISSET(peer->fd, &set)) continue;
            char buf[512];
            int n = recv(peer->fd, buf, sizeof(buf), 0);
            if (n > 0) feed(&peer->reader, peer->source, buf, n);
            else {
                uint32_t source = peer->source;
                pthread_mutex_lock(&peers_lock);
                peer->source = 0;
                pthread_mutex_unlock(&peers_lock);
                close(peer->fd);
                claw_cli_disconnect(source);
            }
        }
        if (FD_ISSET(listener, &set)) accept_peer(listener);
    }
}

void cli_transport_init(void)
{
    commands = xQueueCreate(16, sizeof(work_t *));
    io = xQueueCreate(32, sizeof(work_t *));
}

static bool launch(TaskFunction_t fn, const char *name, unsigned stack, void *arg)
{
    // The command worker writes DATA, luac and NVS with the flash cache disabled.
    unsigned mem = arg == commands ? MALLOC_CAP_INTERNAL : MALLOC_CAP_SPIRAM;
    if (xTaskCreatePinnedToCoreWithCaps(fn, name, stack, arg, 3, NULL, 0,
                                       mem | MALLOC_CAP_8BIT) == pdPASS) return true;
    ESP_LOGW("claw_cli", "%s unavailable", name);
    return false;
}

void claw_cli_start(void)
{
    if (!commands || !io || !launch(worker, "cli_io", 8192, io) ||
        !launch(worker, "cli_cmd", 24576, commands)) return;
    launch(uart_task, "cli_uart", 8192, NULL);
    launch(tcp_task, "cli_tcp", 6144, NULL);
    launch(cli_server_task, "cli_server", 12288, NULL);
}

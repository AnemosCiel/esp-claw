// SPDX-License-Identifier: Apache-2.0
#include <pthread.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_paths.h"
#include "ctrl_usb.h"
#include "ctrl_wire.h"
#include "data_store.h"
#include "engine.h"
#include "mock_board.h"
#include "qr_diag.h"
#include "realtime_control_platform.h"
#include "realtime_lua_cli.h"
#include "s31_json.h"
#include "s31_runtime.h"

static atomic_uint checks;
#define CHECK(x) do { \
    if (!(x)) { fprintf(stderr, "usb failed at %d: %s\n", __LINE__, #x); exit(1); } \
    atomic_fetch_add(&checks, 1); \
} while (0)

#define INFO(id) "{\"v\":1,\"request_id\":\"" id "\",\"method\":\"device.info\",\"params\":{}}\n"
#define REQ(id, parts) "{\"v\":1,\"request_id\":\"" id "\",\"method\":\"fleet.command\",\"params\":{\"parts\":[\"" parts "\"]}}\n"
#define KILL(id) REQ(id, "a2lsbC1hbGw=")
#define STOP(id) REQ(id, "YWxsIHN0b3A=")
#define ARM(id) REQ(id, "YXJt")
#define BEGIN REQ("b", "YmVnaW4=")
#define DATA REQ("d", "ZGF0YQ==")
#define COMMIT REQ("c", "Y29tbWl0")
#define BIG REQ("big", "Ymln")
#define DIAG REQ("diag", "ZGlhZw==")

static ctrl_link_t *link;
static control_session_t session;
static uint32_t now;
static atomic_uint epoch, kills, commands, arms;
static bool quiet;

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
typedef struct { bool blocked, resume; } gate_t;
static gate_t business, writer;

static void block(gate_t *g)
{
    pthread_mutex_lock(&mutex);
    g->blocked = true;
    pthread_cond_broadcast(&changed);
    while (!g->resume) pthread_cond_wait(&changed, &mutex);
    pthread_mutex_unlock(&mutex);
}

static void wait_blocked(gate_t *g)
{
    pthread_mutex_lock(&mutex);
    while (!g->blocked) pthread_cond_wait(&changed, &mutex);
    pthread_mutex_unlock(&mutex);
}

static void release(gate_t *g)
{
    pthread_mutex_lock(&mutex);
    g->resume = true;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&mutex);
}

uint32_t engine_epoch(void) { return atomic_load(&epoch); }
bool engine_quiescent(void) { return quiet; }
uint32_t engine_kill_all(void)
{
    atomic_fetch_add(&kills, 1);
    unsigned value = engine_epoch();
    if (value > 1) atomic_store(&epoch, value + ((value & 1) ? 2 : 1));
    return engine_epoch();
}

bool data_store_ready(void) { abort(); }
esp_err_t claw_paths_join(claw_path_root_t root, const char *rel, char *out, size_t cap)
{
    (void)root; (void)rel; (void)out; (void)cap;
    abort();
}
const char *qr_script_seed(const char *root) { (void)root; abort(); }

static bool hold_arm;
bool s31_runtime_command_at(uint32_t admitted, const char *line, char *out, size_t cap)
{
    CHECK(strcmp(line, "kill-all") && strcmp(line, "all stop"));
    ++commands;
    if (strcmp(line, "arm")) return false;
    if (hold_arm) block(&business);
    if (admitted == engine_epoch() && (admitted & 1)) {
        ++arms;
        ++epoch;
        snprintf(out, cap, "{\"latched\":false}");
    } else {
        snprintf(out, cap, "{\"error\":\"stopped\"}");
    }
    return true;
}

const char *lua_command_at(uint32_t admitted, lua_upload_t *u, char *line,
                           const char *(*workspace)(const char **), char *out, size_t cap)
{
    (void)admitted;
    CHECK(workspace != NULL);
    if (!strcmp(line, "begin")) u->length = 1;
    else if (!strcmp(line, "data")) {
        if (!u->length) return "no_upload";
        u->used = 1;
    } else if (!strcmp(line, "commit")) {
        if (!u->used) return "no_upload";
        memset(u, 0, sizeof(*u));
    } else if (!strcmp(line, "block")) {
        block(&business);
    } else if (!strcmp(line, "big")) {
        memcpy(out, "{\"x\":\"", 6);
        memset(out + 6, 'x', cap - 9);
        memcpy(out + cap - 3, "\"}", 3);
        return NULL;
    } else if (!strcmp(line, "invalid")) {
        memset(out, 'x', cap);
        return NULL;
    } else {
        return "unknown_command";
    }
    snprintf(out, cap, "{\"ok\":true}");
    return NULL;
}

const char *lua_command(lua_upload_t *u, char *line, const char *(*workspace)(const char **),
                        char *out, size_t cap)
{
    return lua_command_at(engine_epoch(), u, line, workspace, out, cap);
}

typedef struct {
    char data[65536];
    size_t used, limit;
    int calls, stall, fail, max_request;
    bool hold;
} sink_t;
static sink_t sink;

static int write_chunk(void *ctx, const char *data, size_t len)
{
    sink_t *s = ctx;
    ++s->calls;
    if (s->hold) block(&writer);
    if (s->calls <= s->stall) return 0;
    if (s->fail == s->calls) return -1;
    if ((int)len > s->max_request) s->max_request = (int)len;
    if (s->limit && len > s->limit) len = s->limit;
    if (s->used + len >= sizeof(s->data)) abort();
    memcpy(s->data + s->used, data, len);
    s->used += len;
    s->data[s->used] = 0;
    return (int)len;
}

static void feed(const char *s)
{
    ctrl_link_feed(link, s, strlen(s), now);
}

static void clear_sink(void) { memset(&sink, 0, sizeof(sink)); }
static bool tx(void) { return ctrl_link_transmit(link, write_chunk, &sink); }
static void drain(void) { while (ctrl_link_command(link) || tx()) {} }

static void expect(const char *key)
{
    drain();
    CHECK(strstr(sink.data, key) != NULL);
    CHECK(sink.used && sink.data[sink.used - 1] == '\n');
    clear_sink();
}

static void exchange(const char *s, const char *key)
{
    feed(s);
    expect(key);
}

static void reset(void)
{
    now = 1;
    quiet = false;
    epoch = 2;
    kills = commands = arms = 0;
    clear_sink();
    CHECK(s31_usb_attach(link, &session, NULL));
}

static void open_link(void)
{
    reset();
    exchange(INFO("open"), "\"phase\":\"local\"");
}

static void framing(void)
{
    reset();
    exchange(ARM("pre"), "HANDSHAKE_REQUIRED");
    CHECK(!commands);
    exchange(STOP("pre"), "\"quiescent\":false");
    CHECK(kills == 1 && !commands);
    quiet = true;
    exchange(KILL("again"), "\"quiescent\":true");
    CHECK(kills == 2);
    epoch = 1;
    exchange(KILL("off"), "engine_unavailable");
    open_link();
    const char *frame = KILL("a");
    for (size_t i = 0; i < strlen(frame) - 1; ++i) {
        ctrl_link_feed(link, frame + i, 1, now);
        if (kills || tx()) abort();
    }
    feed("\n");
    CHECK(kills == 1);
    expect("\"request_id\":\"a\"");
    exchange(REQ("look", "a2lsbC1hbGwg"), "unknown_command");
    exchange(REQ("look", "a2lsbC1hbGx="), "INVALID_PARAMS");
    exchange(REQ("look", "a2lsbC1hbGwA"), "INVALID_PARAMS");
    exchange("{\"v\":1,\"v\":1,\"request_id\":\"x\",\"method\":\"fleet.command\","
             "\"params\":{\"parts\":[\"a2lsbC1hbGw=\"]}}\n", "INVALID_REQUEST");
    CHECK(kills == 1);
    char long_line[4097];
    memset(long_line, ' ', sizeof(long_line));
    ctrl_link_feed(link, long_line, sizeof(long_line), now);
    exchange(KILL("suffix"), "REQUEST_TOO_LARGE");
    char zero[] = "\0" KILL("zero");
    ctrl_link_feed(link, zero, sizeof(zero) - 1, now);
    expect("INVALID_JSON");
    CHECK(kills == 1);
    exchange("\n\n" STOP("valid"), "\"latched\":true");
    CHECK(kills == 2);
    exchange(REQ("bad", "aW52YWxpZA=="), "RESPONSE_TOO_LARGE");
}

static void sessions(void)
{
    open_link();
    exchange(BEGIN DATA, "\"ok\":true");
    CHECK(session.upload.used);
    exchange(INFO("new"), "local");
    CHECK(!session.upload.used);
    exchange(COMMIT, "no_upload");
    exchange(BEGIN DATA, "\"ok\":true");
    exchange("bad\n", "INVALID_JSON");
    exchange(COMMIT, "no_upload");
    feed(BEGIN DATA);
    now += 10000;
    ctrl_link_feed(link, NULL, 0, now);
    exchange(COMMIT, "no_upload");
    CHECK(!session.upload.used);
    feed(BEGIN DATA COMMIT);
    now += 10000;
    ctrl_link_feed(link, NULL, 0, now);
    drain();
    CHECK(strstr(sink.data, "\"request_id\":\"c\",\"ok\":true,\"result\":{\"error\":\"no_upload\"}"));
    clear_sink();
    feed(BEGIN DATA COMMIT);
    CHECK(ctrl_link_command(link) && ctrl_link_command(link));
    CHECK(session.upload.used && !ctrl_link_command(link));
    now += 10000;
    ctrl_link_feed(link, NULL, 0, now);
    CHECK(!ctrl_link_command(link) && !session.upload.used);
    expect("no_upload");
    now = UINT32_MAX - 500;
    exchange(BEGIN DATA, "\"ok\":true");
    now += 9999;
    exchange(COMMIT, "\"ok\":true");
    now = UINT32_MAX - 500;
    exchange(BEGIN DATA, "\"ok\":true");
    now += 10000;
    exchange(COMMIT, "no_upload");
    feed("{\"v\":");
    now += 10000;
    exchange(INFO("fresh"), "\"fresh\"");
    feed(BEGIN DATA ARM("old") KILL("oldstop") "{\"v\":");
    unsigned calls = commands;
    ctrl_link_disconnect(link);
    feed(ARM("old2"));
    expect("HANDSHAKE_REQUIRED");
    CHECK(commands == calls && !arms);
    exchange(INFO("fresh") COMMIT, "no_upload");
    feed(BEGIN);
    CHECK(ctrl_link_command(link));
    feed(INFO("switched") COMMIT);
    drain();
    CHECK(strstr(sink.data, "switched") && strstr(sink.data, "no_upload"));
    CHECK(!strstr(sink.data, "\"request_id\":\"b\""));
    clear_sink();
}

static void pressure(void)
{
    open_link();
    for (int i = 0; i < 40; ++i) feed(ARM("queued"));
    feed(STOP("first") KILL("last"));
    CHECK(kills == 2 && !commands);
    CHECK(tx() && strstr(sink.data, "\"first\""));
    CHECK(tx() && strstr(sink.data, "\"last\""));
    drain();
    CHECK(strstr(sink.data, "BUSY") && strstr(sink.data, "stopped"));
    CHECK(!arms && !commands);
    clear_sink();
    exchange(ARM("new"), "\"latched\":false");
    CHECK(arms == 1 && kills == 2 && !(epoch & 1));
    for (int i = 0; i < 15; ++i) feed(KILL("obsolete"));
    ctrl_link_disconnect(link);
    for (int i = 0; i < 12; ++i) feed(INFO("obsolete"));
    feed(INFO("live") KILL("urgent"));
    drain();
    CHECK(kills == 18);
    CHECK(strstr(sink.data, "\"live\"") && strstr(sink.data, "\"urgent\""));
    CHECK(!strstr(sink.data, "obsolete"));
    clear_sink();
    for (int i = 0; i < 12; ++i) feed(STOP("stop"));
    feed(KILL("newest"));
    expect("\"newest\"");
    CHECK(kills == 31);
}

static void writes(void)
{
    open_link();
    sink.limit = 73;
    sink.stall = 2;
    feed(BIG);
    drain();
    CHECK(sink.used == CONTROL_RESPONSE_MAX + 1 && sink.max_request == 256);
    CHECK(sink.calls > 100 && sink.data[sink.used - 1] == '\n');
    cJSON *obj = s31_json_parse(sink.data, sink.used - 1, CONTROL_RESPONSE_MAX, 4, 20);
    CHECK(obj != NULL);
    cJSON_Delete(obj);
    clear_sink();
    sink.stall = 99;
    feed(BIG ARM("stale"));
    CHECK(ctrl_link_command(link) && tx());
    CHECK(sink.calls == 3 && !sink.used);
    clear_sink();
    feed(ARM("again"));
    drain();
    CHECK(!arms && sink.data[0] == '\n' && strstr(sink.data, "HANDSHAKE_REQUIRED"));
    clear_sink();
    exchange(INFO("recover"), "recover");
    sink.limit = 23;
    sink.fail = 3;
    feed(BIG);
    drain();
    CHECK(sink.used == 46);
    sink.fail = 0;
    feed(INFO("restart"));
    drain();
    CHECK(sink.data[46] == '\n' && strstr(sink.data + 47, "restart"));
}

static void *one_command(void *arg)
{
    (void)arg;
    CHECK(ctrl_link_command(link));
    return NULL;
}

static void *one_write(void *arg)
{
    (void)arg;
    CHECK(tx());
    return NULL;
}

static void concurrent(void)
{
    open_link();
    pthread_t cmd, send;
    feed(BIG REQ("slow", "YmxvY2s="));
    CHECK(ctrl_link_command(link));
    sink.hold = true;
    CHECK(!pthread_create(&send, NULL, one_write, NULL));
    wait_blocked(&writer);
    CHECK(!pthread_create(&cmd, NULL, one_command, NULL));
    wait_blocked(&business);
    for (int i = 0; i < 15; ++i) feed(ARM("delay"));
    feed(STOP("urgent"));
    CHECK(kills == 1 && (epoch & 1));
    release(&writer);
    CHECK(!pthread_join(send, NULL));
    CHECK(sink.used == CONTROL_RESPONSE_MAX + 1 && sink.data[sink.used - 1] == '\n');
    clear_sink();
    CHECK(tx() && strstr(sink.data, "urgent"));
    ctrl_link_disconnect(link);
    feed(INFO("again"));
    release(&business);
    CHECK(!pthread_join(cmd, NULL));
    drain();
    CHECK(strstr(sink.data, "again") && !strstr(sink.data, "slow") && !arms);
    clear_sink();

    hold_arm = true;
    business = (gate_t){0};
    feed(ARM("inflight"));
    CHECK(!pthread_create(&cmd, NULL, one_command, NULL));
    wait_blocked(&business);
    feed(KILL("later"));
    CHECK(kills == 2 && !arms);
    release(&business);
    CHECK(!pthread_join(cmd, NULL));
    expect("stopped");
    CHECK(!arms);
    hold_arm = false;
    exchange(ARM("valid"), "\"latched\":false");
    CHECK(arms == 1 && kills == 2);

    writer = (gate_t){0};
    sink.hold = true;
    feed(BIG);
    CHECK(ctrl_link_command(link));
    CHECK(!pthread_create(&send, NULL, one_write, NULL));
    wait_blocked(&writer);
    ctrl_link_disconnect(link);
    feed(INFO("return"));
    release(&writer);
    CHECK(!pthread_join(send, NULL));
    drain();
    CHECK(sink.data[256] == '\n' && strstr(sink.data + 257, "\"return\""));
}

static void diagnostics(void)
{
    open_link();
    for (int i = 0; i < 80; ++i) {
        feed(REQ("secret-token", "cGFzc3dvcmQ="));
        drain();
        clear_sink();
    }
    feed(DIAG);
    drain();
    CHECK(strstr(sink.data, "\"cursor\":\"33\"") && strstr(sink.data, "\"more\":true"));
    CHECK(strstr(sink.data, "\"overflow\":17,\"lost\":17"));
    CHECK(!strstr(sink.data, "secret") && !strstr(sink.data, "password") &&
          !strstr(sink.data, "cGFzc3dvcmQ="));
    clear_sink();
    exchange(REQ("m", "bW9uaXRvciAzMw=="), "\"cursor\":\"49\"");
    exchange(REQ("m", "bW9uaXRvciA4MQ=="), "\"events\":[]");
    exchange(REQ("m", "ZGlhZyAtMQ=="), "invalid_cursor");
    exchange(REQ("m", "ZGlhZyA4Mg=="), "invalid_cursor");
    exchange(REQ("m", "ZGlhZyAxODQ0Njc0NDA3MzcwOTU1MTYxNg=="), "invalid_cursor");
}

// Exercise the actual native worker entry points one scheduling slice at a
// time. The Host does not emulate SOF timing, the ISR or physical delivery.
struct worker { void (*run)(void *); void *arg; bool ready; };
static struct worker task[3];
static int fail_task, created, deleted, allocated;
static bool installed, online, tx_timeout;
static int64_t clock_us, cost_us;
static const char *input;
static int reconnect_step;
static jmp_buf slice;

bool usb_serial_jtag_is_driver_installed(void) { return installed; }
esp_err_t usb_serial_jtag_driver_install(usb_serial_jtag_driver_config_t *config)
{
    CHECK(!installed && config->rx_buffer_size == 8192 && config->tx_buffer_size == 1024);
    installed = true;
    return ESP_OK;
}
esp_err_t usb_serial_jtag_driver_uninstall(void)
{
    CHECK(installed && created == deleted);
    installed = false;
    return ESP_OK;
}
bool usb_serial_jtag_is_connected(void) { return online; }

int usb_serial_jtag_read_bytes(void *out, uint32_t max, uint32_t ticks)
{
    // A cable transition must exercise the same RX loop invocation.
    if (reconnect_step == 1) {
        online = false;
        input = INFO("ignore");
        reconnect_step = 2;
    } else if (reconnect_step == 2) {
        online = true;
        input = BEGIN;
        reconnect_step = 0;
    } else if (reconnect_step == -1) {
        reconnect_step = 1;
    }
    if (!input) longjmp(slice, 1);
    size_t len = strlen(input);
    CHECK(len <= max && ticks == 1);
    memcpy(out, input, len);
    input = NULL;
    return (int)len;
}
int usb_serial_jtag_write_bytes(const void *src, size_t len, uint32_t ticks)
{
    CHECK(ticks == 1 && len <= 256);
    return write_chunk(&sink, src, len);
}
esp_err_t usb_serial_jtag_wait_tx_done(uint32_t ticks)
{
    CHECK(ticks > 0 && ticks <= 32);
    clock_us += cost_us;
    return tx_timeout ? -1 : ESP_OK;
}
int64_t esp_timer_get_time(void) { return clock_us; }

int xTaskCreatePinnedToCoreWithCaps(void (*run)(void *), const char *name, int stack, void *arg,
                                   unsigned priority, TaskHandle_t *out, int core, uint32_t caps)
{
    static const char *const names[] = {"ctrl_rx", "ctrl_tx", "ctrl_cmd"};
    static const int stacks[] = {6144, 4096, 32768};
    static const unsigned priorities[] = {14, 5, 3};
    CHECK(created < 3 && core == 0 && arg && !strcmp(names[created], name));
    CHECK(stack == stacks[created] && priority == priorities[created]);
    CHECK(caps == (uint32_t)(MALLOC_CAP_8BIT | (created == 2 ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL)));
    if (fail_task == created) return 0;
    task[created] = (struct worker){run, arg, false};
    *out = &task[created++];
    return pdPASS;
}
void vTaskDeleteWithCaps(TaskHandle_t t)
{
    CHECK(!t->ready);
    ++deleted;
}
void xTaskNotifyGive(TaskHandle_t t)
{
    CHECK(!t->ready && installed && created == 3);
    t->ready = true;
}
void ulTaskNotifyTake(int clear, unsigned ticks) { CHECK(clear && ticks == portMAX_DELAY); }
void vTaskDelay(unsigned ticks)
{
    CHECK(ticks == 1);
    longjmp(slice, 1);
}

static void *allocations[2];
void *heap_caps_calloc(size_t count, size_t size, uint32_t caps)
{
    CHECK(allocated < 2 && caps == (MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM));
    return allocations[allocated++] = calloc(count, size);
}
void heap_caps_free(void *ptr) { free(ptr); --allocated; }
uint32_t heap_caps_get_free_size(uint32_t caps) { return 100 + caps; }
uint32_t heap_caps_get_minimum_free_size(uint32_t caps) { return 50 + caps; }
uint32_t heap_caps_get_largest_free_block(uint32_t caps) { return 20 + caps; }
void qr_diag_snapshot(qr_diag_t *current, qr_interrupt_totals_t *total)
{
    *current = (qr_diag_t){.dropped_frames = 7, .max_gap_ms = 66};
    *total = (qr_interrupt_totals_t){.stalls = 8, .overflows = 9};
}

static void run_worker(int n)
{
    CHECK(task[n].ready);
    if (!setjmp(slice)) task[n].run(task[n].arg);
}

static void board_input(const char *frame)
{
    input = frame;
    run_worker(0);
    run_worker(2);
    run_worker(1);
}

static void board(void)
{
    clear_sink();
    for (fail_task = 0; fail_task < 3; ++fail_task) {
        created = deleted = 0;
        realtime_lua_cli_start();
        CHECK(!installed && !allocated && created == deleted && created == fail_task);
    }
    created = deleted = 0;
    realtime_lua_cli_start();
    CHECK(installed && allocated == 2 && created == 3 && !ctrl_usb_start(link));
    online = true;
    board_input(INFO("open") DIAG);
    CHECK(strstr(sink.data, "\"internal_free\":103,\"internal_min\":53,\"internal_largest\":23"));
    CHECK(strstr(sink.data, "\"psram_free\":106,\"psram_min\":56"));
    CHECK(strstr(sink.data, "\"dropped_frames\":7,\"stalls\":8,\"overflows\":9,\"max_gap_ms\":66"));
    clear_sink();
    reconnect_step = -1;
    board_input("{\"v\":");
    CHECK(strstr(sink.data, "HANDSHAKE_REQUIRED") && !strstr(sink.data, "ignore"));
    clear_sink();
    tx_timeout = true;
    board_input(INFO("fail"));
    tx_timeout = false;
    clear_sink();
    board_input(BEGIN);
    CHECK(sink.data[0] == '\n' && strstr(sink.data, "HANDSHAKE_REQUIRED"));
    clear_sink();
    board_input(INFO("ok"));
    clear_sink();
    cost_us = 25000;
    board_input(BIG);
    CHECK(sink.used == 17 * 256);
    cost_us = 0;
    clear_sink();
    board_input(INFO("back"));
    CHECK(sink.data[0] == '\n' && strstr(sink.data, "\"back\""));
    heap_caps_free(allocations[1]);
    heap_caps_free(allocations[0]);
}

static bool write_legacy(void *ctx, const char *data, size_t len)
{
    return write_chunk(ctx, data, len) == (int)len;
}

static void legacy(void)
{
    clear_sink();
    CHECK(!s31_control_open(&session, CONTROL_WIFI, false, write_legacy, &sink));
    CHECK(s31_control_open(&session, CONTROL_USB, true, write_legacy, &sink));
    const char *frames = INFO("legacy") BEGIN DATA COMMIT;
    CHECK(control_feed(&session, frames, strlen(frames), 0));
    CHECK(strstr(sink.data, "legacy") && !strstr(sink.data, "error"));
    control_close(&session);
}

static int wire_corpus(void)
{
    char hex[9000], raw[4500];
    ctrl_request_t r;
    while (fgets(hex, sizeof(hex), stdin)) {
        size_t len = strcspn(hex, "\r\n") / 2;
        for (size_t i = 0; i < len; ++i) {
            char bytes[3] = {hex[i * 2], hex[i * 2 + 1], 0};
            raw[i] = (char)strtoul(bytes, NULL, 16);
        }
        if (ctrl_wire_decode(raw, len, &r)) puts("-");
        else {
            for (size_t j = 0; r.command[j]; ++j) printf("%02x", (unsigned char)r.command[j]);
            putchar('\n');
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--wire")) return wire_corpus();
    link = calloc(1, ctrl_link_size());
    CHECK(link && !s31_usb_attach(link, &session, NULL));
    s31_control_init();
    legacy();
    framing();
    sessions();
    pressure();
    writes();
    concurrent();
    diagnostics();
    board();
    free(link);
    printf("%u\n", atomic_load(&checks));
    return 0;
}

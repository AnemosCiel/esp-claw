// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "claw_paths.h"
#include "data_store.h"
#include "engine_internal.h"
#include "qr_output.h"
#include "qr_profile.h"
#include "realtime_control_platform.h"
#include "s31_json.h"
#include "s31_runtime.h"
#include <pthread.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static atomic_uint checks;
#define CHECK(x) do { \
    if (!(x)) { fprintf(stderr, "runtime FAIL line %d: %s\n", __LINE__, #x); exit(1); } \
    atomic_fetch_add(&checks, 1); \
} while (0)

static void tick(void)
{
#ifdef _WIN32
    Sleep(1);
#else
    nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
#endif
}

#define WAIT(x) do { \
    uint64_t end = e_now_us() + 3000000; \
    while (!(x) && e_now_us() < end) tick(); \
    CHECK(x); \
} while (0)

// Simulate an already provisioned DATA volume and delayed owner replies.
// Keep real migration, script seeding, VM, control and safety callbacks.
static bool mounted, booted;
static unsigned seed_checks, profile_checks;
static atomic_uint accesses, safe_calls;
static atomic_bool reading, release_read;
#ifdef TEST_WAVE3_RUNTIME
static bool hold_deleted;
#endif
static data_kv_guard_t current;

data_status_t data_store_start(void)
{
    CHECK(!booted);
    booted = true;
    return mounted ? DATA_OK : DATA_READ_ONLY;
}

bool data_store_ready(void)
{
    atomic_fetch_add(&accesses, 1);
    return booted && mounted;
}

const char *data_store_reason(void) { return mounted ? NULL : "mock_unmounted"; }
const char *data_status_name(data_status_t s) { return s == DATA_NOT_FOUND ? "not_found" : "io"; }

esp_err_t claw_paths_join(claw_path_root_t root, const char *rel, char *out, size_t cap)
{
    CHECK(root == CLAW_PATH_DATA && !strcmp(rel, "scripts") && cap >= sizeof("data/scripts"));
    strcpy(out, "data/scripts");
    return ESP_OK;
}

data_status_t data_marked(data_marker_t marker, bool *done)
{
    CHECK(data_store_ready());
    if (marker == DATA_SEED_DONE) ++seed_checks;
    else {
        CHECK(marker == DATA_QRP1_DONE && seed_checks);
        ++profile_checks;
    }
    *done = true;
    return DATA_OK;
}

data_status_t data_mark(data_marker_t marker) { (void)marker; abort(); }
data_status_t data_write(const char *rel, const void *buf, size_t len,
                         uint64_t revision, bool create_only)
{
    (void)rel; (void)buf; (void)len; (void)revision; (void)create_only;
    abort();
}

#define PERSON "{\"relation\":\"private_profile\",\"care\":\"\"," \
               "\"memories\":[\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\",\"\"]}"
static const char profile[] =
    "{\"version\":\"QRP2\",\"revision\":\"9\",\"active\":2,\"soul\":\"private_soul\","
    "\"people\":[" PERSON "," PERSON "," PERSON "],\"styles\":[\"\",\"\",\"\"]}";
static const char roundtrip[] =
    "-- private_source\n"
    "if not kv.set('token','private_value') then missing() end "
    "if kv.get('token') ~= 'private_value' then missing() end";

data_status_t data_read(const char *rel, void *buf, size_t cap, size_t *len)
{
    CHECK(data_store_ready());
    const char *src;
    if (!strcmp(rel, "profile/people.json")) src = profile;
#ifdef TEST_WAVE3_RUNTIME
    else if (hold_deleted && !strcmp(rel, "scripts/hold.lua")) return DATA_NOT_FOUND;
    else if (!strcmp(rel, "scripts/abcdefghijklmnopqrstuvwxyz123456.lua")) src = "sleep(60000)";
#endif
    else if (!strcmp(rel, "scripts/echo.lua")) src = roundtrip;
    else if (!strcmp(rel, "scripts/hold.lua")) src = "sleep(60000)";
    else if (!strcmp(rel, "scripts/bad.lua")) src = "local private_syntax = )";
    else if (!strcmp(rel, "scripts/crash.lua")) src = "private_exception()";
    else if (!strcmp(rel, "scripts/slow.lua")) {
        atomic_store(&reading, true);
        WAIT(atomic_load(&release_read));
        src = roundtrip;
    } else if (!strcmp(rel, "scripts/absent.lua")) return DATA_NOT_FOUND;
    else abort();
    *len = strlen(src);
    CHECK(*len <= cap);
    memcpy(buf, src, *len);
    return DATA_OK;
}

void data_kv_set_guard(data_kv_guard_t guard)
{
    CHECK(booted && guard && !current && !engine_epoch());
    CHECK(seed_checks == (unsigned)mounted && profile_checks == (unsigned)mounted);
    current = guard;
}

// Single outstanding request per test. Publication transfers a copy to
// the test thread. The owner may complete it after kill and a fresh start.
typedef struct {
    uint64_t id;
    uint8_t slot;
    char script[DATA_SCRIPT_MAX + 1];
    bool write;
    data_kv_done_t done;
} request_t;
static request_t mailbox;
static atomic_bool pending;

bool data_kv_submit(uint64_t id, uint8_t slot, const char *script, const char *key,
                    bool write, const char *value, size_t length, data_kv_done_t done)
{
    CHECK(data_store_ready() && !atomic_load(&pending) && current && current(id) && done);
    CHECK(slot < ENGINE_LANES && strlen(script) <= DATA_SCRIPT_MAX && !strcmp(key, "token"));
    CHECK(write ? length == strlen("private_value") && !memcmp(value, "private_value", length)
                : !length);
    mailbox = (request_t){.id = id, .slot = slot, .write = write, .done = done};
    strcpy(mailbox.script, script);
    atomic_store(&pending, true);
    return true;
}

static request_t take(unsigned lane, bool write)
{
    WAIT(atomic_load(&pending));
    request_t r = mailbox;
    atomic_store(&pending, false);
    CHECK(current(r.id) && r.slot == lane && !strcmp(r.script, "echo") && r.write == write);
    return r;
}

bool qr_light_safe_off(void)
{
    CHECK(engine_latched());
    atomic_fetch_add(&safe_calls, 1);
    return true;
}

static unsigned log_count;
void runtime_log(const char *tag, const char *fmt, ...)
{
    (void)tag;
    char text[256];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    CHECK(n >= 0 && (size_t)n < sizeof(text) && !strstr(text, "private_"));
    ++log_count;
}

static control_session_t session;
static char response[CONTROL_RESPONSE_MAX + 2];
static unsigned locks;

static bool refuse_lock(void) { ++locks; return false; }
static void unexpected_unlock(void) { abort(); }

static bool capture(void *ctx, const char *bytes, size_t len)
{
    (void)ctx;
    CHECK(!response[0] && len && len < sizeof(response) && bytes[len - 1] == '\n');
    memcpy(response, bytes, len);
    response[len] = 0;
    CHECK(!memchr(bytes, 0, len) && !strstr(response, "private_"));
    return true;
}

// One short base64 part, delivered as two byte streams over the real parser.
static cJSON *send_command(const char *line)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t len = strlen(line), used = 0;
    char part[121], frame[256];
    CHECK(len && len <= 90);
    for (size_t i = 0; i < len; i += 3) {
        unsigned word = (unsigned char)line[i] << 16;
        if (i + 1 < len) word |= (unsigned char)line[i + 1] << 8;
        if (i + 2 < len) word |= (unsigned char)line[i + 2];
        part[used++] = abc[word >> 18];
        part[used++] = abc[(word >> 12) & 63];
        part[used++] = i + 1 < len ? abc[(word >> 6) & 63] : '=';
        part[used++] = i + 2 < len ? abc[word & 63] : '=';
    }
    part[used] = 0;
    int n = snprintf(frame, sizeof(frame),
                     "{\"request_id\":\"rt\",\"v\":1,\"method\":\"fleet.command\","
                     "\"params\":{\"parts\":[\"%s\"]}}\n", part);
    CHECK(n > 1 && (size_t)n < sizeof(frame));
    response[0] = 0;
    CHECK(control_feed(&session, frame, n - 1, 10) && !response[0]);
    CHECK(control_feed(&session, "\n", 1, 11) && response[0]);
    cJSON *obj = s31_json_parse(response, strlen(response), sizeof(response), 8, 64);
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, "request_id"));
    CHECK(id && !strcmp(id, "rt"));
    return obj;
}

static void expect(const char *line, const char *json)
{
    cJSON *obj = send_command(line);
    cJSON *result = cJSON_GetObjectItemCaseSensitive(obj, "result");
    cJSON *expected = cJSON_Parse(json);
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(obj, "ok")) ||
        !expected || !cJSON_Compare(expected, result, true)) {
        fprintf(stderr, "Unexpected result for %s\n", line);
        exit(1);
    }
    CHECK(cJSON_IsObject(result));
    cJSON_Delete(expected);
    cJSON_Delete(obj);
}

static void expect_state(unsigned lane, const char *state)
{
    char line[32];
    snprintf(line, sizeof(line), "instance %u get", lane + 1);
    cJSON *obj = send_command(line);
    cJSON *r = cJSON_GetObjectItemCaseSensitive(obj, "result");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(obj, "ok")) && cJSON_GetArraySize(r) == 7);
    CHECK(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(r, "slot")) == lane + 1);
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "state"));
    CHECK(name && !strcmp(name, state));
    CHECK(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(r, "slices")));
    CHECK(cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(r, "peak_bytes")));
    CHECK(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(r, "configured_script")));
    CHECK(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(r, "running_script")));
    CHECK(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(r, "last_error")));
    cJSON_Delete(obj);
}

static engine_lane_state_t state_of(unsigned lane)
{
    engine_lane_status_t s;
    if (!engine_fleet_status(lane, &s)) abort();
    return s.state;
}

#define ARMED "{\"latched\":false,\"quiescent\":false}"
#define QUIET "{\"latched\":true,\"quiescent\":true}"
#define ACCEPTED "{\"accepted\":true}"
#define ERROR_JSON(code) "{\"error\":\"" code "\"}"

static void check_transport(void)
{
    CHECK(!s31_control_open(&session, CONTROL_USB, false, capture, NULL));
    CHECK(!control_feed(&session, "\n", 1, 0));
    CHECK(s31_control_open(&session, CONTROL_USB, true, capture, NULL));
    control_ops_t ops = session.ops;
    ops.runtime = s31_runtime_command;
    unsigned before = atomic_load(&accesses);
    for (int i = CONTROL_UART; i <= CONTROL_WIFI; ++i) {
        // Even a mistakenly installed hook must not run on another link.
        CHECK(control_open(&session, (control_transport_t)i, true, &ops));
        expect("all stop", ERROR_JSON("unknown_command"));
        expect("instance 1 start echo", ERROR_JSON("unknown_command"));
        CHECK(!engine_latched() && state_of(0) == ENGINE_IDLE);
    }
    CHECK(before == atomic_load(&accesses));
    CHECK(s31_control_open(&session, CONTROL_USB, true, capture, NULL));
    // Mirror realtime_lua_cli.c after a successful physical USB open.
    session.ops.runtime = s31_runtime_command;
    expect("all status", ARMED);
    session.ops.lock = refuse_lock;
    session.ops.unlock = unexpected_unlock;
    cJSON *blocked = send_command("script list");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(blocked, "ok")) && locks == 1);
    CHECK(strstr(response, "\"code\":\"BUSY\""));
    cJSON_Delete(blocked);
}

static void check_safety(void)
{
    unsigned before = atomic_load(&accesses), off = atomic_load(&safe_calls);
    CHECK(engine_output_begin(engine_epoch()));
    expect("kill-all", "{\"latched\":true,\"quiescent\":false}");
    CHECK(engine_latched() && !engine_quiescent() && off == atomic_load(&safe_calls));
    expect("arm", ERROR_JSON("not_quiescent"));
    expect("instance 1 start echo", ERROR_JSON("stopped"));
    engine_output_end();
    WAIT(engine_quiescent());
    CHECK(atomic_load(&safe_calls) == off + 1);
    expect("all status", QUIET);
    expect("all arm", ARMED);
    CHECK(before == atomic_load(&accesses) && locks == 1);
}

static void stop_and_arm(void)
{
    unsigned before = atomic_load(&accesses);
    cJSON *obj = send_command("all stop");
    cJSON *r = cJSON_GetObjectItemCaseSensitive(obj, "result");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "latched")));
    CHECK(cJSON_IsBool(cJSON_GetObjectItemCaseSensitive(r, "quiescent")));
    cJSON_Delete(obj);
    WAIT(engine_quiescent());
    expect("arm", ARMED);
    CHECK(before == atomic_load(&accesses) && locks == 1);
}

static void *delayed_start(void *arg)
{
    char *out = arg;
    CHECK(s31_runtime_command("instance 2 start slow", out, 256));
    return NULL;
}

static void check_epoch(void)
{
    char out[256] = {0};
    pthread_t reader;
    CHECK(!pthread_create(&reader, NULL, delayed_start, out));
    WAIT(atomic_load(&reading));
    stop_and_arm();
    atomic_store(&release_read, true);
    CHECK(!pthread_join(reader, NULL));
    CHECK(!strcmp(out, ERROR_JSON("stopped")) || !strcmp(out, ERROR_JSON("cancelled")));
    CHECK(state_of(1) == ENGINE_IDLE && !atomic_load(&pending));

    expect("instance 4 start echo", ACCEPTED);
    request_t old = take(3, true);
    stop_and_arm();
    CHECK(!current(old.id) && state_of(3) == ENGINE_STOPPED);
    expect("instance 4 start echo", ACCEPTED);
    request_t fresh = take(3, true);
    CHECK(fresh.id != old.id && !current(old.id));
    old.done(old.id, false, NULL, 0);
    CHECK(current(fresh.id));
    fresh.done(fresh.id, false, NULL, 0);
    WAIT(state_of(3) == ENGINE_FAILED);
    expect_state(3, "failed");
}

static void check_scripts(void)
{
    expect("instance 0 get", ERROR_JSON("invalid_args"));
    expect("instance 5 stop", ERROR_JSON("invalid_args"));
    expect("instance 01 start echo", ERROR_JSON("invalid_args"));
    expect("instance 2 start ../private_path", ERROR_JSON("invalid_name"));
    expect("instance 2 start echo 0", ERROR_JSON("invalid_name"));
    expect("instance 2 start absent", ERROR_JSON("not_found"));
    expect("instance 2 start bad", ERROR_JSON("syntax"));
    CHECK(state_of(1) == ENGINE_IDLE);
    expect("instance 2 start crash", ACCEPTED);
    WAIT(state_of(1) == ENGINE_FAILED);
    expect_state(1, "failed");

    expect("instance 1 start hold", ACCEPTED);
    WAIT(state_of(0) == ENGINE_SLEEPING);
    expect("instance 1 start echo", ERROR_JSON("busy"));
    expect_state(0, "sleeping");
    expect("instance 1 stop", "{\"requested\":true}");
    WAIT(state_of(0) == ENGINE_STOPPED);
    expect("instance 1 stop", "{\"requested\":false}");

    for (unsigned lane = 0; lane < ENGINE_LANES; ++lane) {
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "instance %u start echo", lane + 1);
        expect(cmd, ACCEPTED);
        request_t set = take(lane, true);
        WAIT(state_of(lane) == ENGINE_WAIT_KV);
        expect_state(lane, "wait_kv");
        set.done(set.id, true, NULL, 0);
        request_t get = take(lane, false);
        CHECK(!current(set.id) && set.id != get.id);
        char value[] = "private_value";
        get.done(get.id, true, value, strlen(value));
        memset(value, 0, sizeof(value));
        WAIT(state_of(lane) == ENGINE_DONE);
        expect_state(lane, "done");
    }
}

#ifdef TEST_WAVE3_RUNTIME
#include "wave3_cases.h"
#endif

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    mounted = !strcmp(argv[1], "mounted");
    char out[256];
    CHECK(s31_runtime_command("all status", out, sizeof(out)) &&
          !strcmp(out, ERROR_JSON("engine_unavailable")));
    CHECK(!s31_runtime_command("script list", out, sizeof(out)));
    s31_runtime_init();
    CHECK(booted && current && engine_epoch_valid(engine_epoch()));
    CHECK(seed_checks == (unsigned)mounted && profile_checks == (unsigned)mounted);
    qr_profile_t user;
    memset(&user, 0x55, sizeof(user));
    if (mounted) {
        CHECK(qr_profile_load(&user) == QR_PROFILE_OK && user.active == 2 && user.revision == 9);
        CHECK(!strcmp(user.soul, "private_soul") && !strcmp(user.people[1].relation, "private_profile"));
    } else {
        CHECK(log_count && qr_profile_load(&user) == QR_PROFILE_ERROR);
        CHECK(!user.active && !user.revision && !user.soul[0] && !user.people[1].relation[0]);
    }
    s31_control_init();
    check_transport();
    check_safety();
#ifdef TEST_WAVE3_RUNTIME
    check_wave3();
#endif
    if (mounted) {
        check_epoch();
        check_scripts();
    } else {
        expect("instance 1 start echo", ERROR_JSON("storage_unavailable"));
        expect_state(0, "idle");
    }
    CHECK(locks == 1 && !atomic_load(&pending));
    control_close(&session);
    engine_host_shutdown();
    printf("%u\n", atomic_load(&checks));
    return 0;
}

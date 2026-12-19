// SPDX-License-Identifier: Apache-2.0
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "engine_internal.h"
#include "qr_voice_job.h"
#include "qr_retry.h"
#include "qr_update.h"
#include "qr_config.h"
#include "qr_light.h"
#include "cJSON.h"

static atomic_uint checks, live, lights, executions;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "%d: %s\n", __LINE__, #cond); abort(); \
} atomic_fetch_add(&checks, 1); } while (0)

static atomic_bool pause_vm, inside_vm, pause_tx, inside_tx, light_error;
static atomic_int fault;
static atomic_uint packets, clock_us;
static qr_voice_lane_t lane;
static qr_session_t session;
static unsigned fail_alloc, turn;

static void yield_cpu(void)
{
    const struct timespec ts = {.tv_nsec = 1000000};
    nanosleep(&ts, NULL);
}

static int64_t now_us(void) { return atomic_load(&clock_us); }
bool e_fleet_round(void) { return false; } // Fleet is outside this integration test.

#define CONFIG_QWEN_REALTIME_ONLY 1
#include "mock_rmt.h"
#include "qr_light.c"

static void *count_alloc(size_t count, size_t size)
{
    if (fail_alloc && !--fail_alloc) return NULL;
    void *p = calloc(count, size);
    if (p) ++live;
    return p;
}

static void count_free(void *p)
{
    if (p) CHECK(atomic_fetch_sub(&live, 1) > 0);
    free(p);
}

// Pause inside the real engine worker before invoking the real skill.
// Only job allocation and this scheduling point are instrumented.
static bool run_tool(const qr_call_t *call, bool authorized,
                     bool (*light)(uint8_t, uint8_t, uint8_t), char *result)
{
    CHECK(engine_voice_epoch() != 0);
    ++executions;
    atomic_store(&inside_vm, true);
    while (atomic_load(&pause_vm)) yield_cpu();
    atomic_store(&inside_vm, false);
    return qr_tool_run(call, authorized, light, result);
}
#define calloc count_alloc
#define free count_free
#define qr_tool_run run_tool
#include "qr_voice_job.c"
#undef qr_tool_run
#undef free
#undef calloc

static void wait_idle(void)
{
    for (;;) {
        e_lock();
        bool idle = !e_service.voice_job;
        e_unlock();
        if (idle) return;
        yield_cpu();
    }
}

static void reset(void)
{
    qr_voice_cancel(&lane);
    qr_session_reset(&session);
    session.phase = QR_READY;
    atomic_store(&fault, NET_OK);
    atomic_store(&packets, 0);
    atomic_store(&clock_us, 100);
}

static bool receive(const char *text, qr_action_t expected)
{
    qr_event_t event;
    qr_action_t action = qr_session_receive(&session, text, strlen(text), &event);
    if (action != expected) fprintf(stderr, "expected %d, got %d for %s\n", expected, action, text);
    CHECK(action == expected);
    bool revoke = event.revoke_tools;
    qr_event_free(&event);
    return revoke;
}

static void begin(void)
{
    char text[200];
    ++turn;
    snprintf(text, sizeof(text), "{\"type\":\"input_audio_buffer.speech_started\",\"item_id\":\"v%u\"}", turn);
    receive(text, QR_MUTE);
    snprintf(text, sizeof(text), "{\"type\":\"input_audio_buffer.speech_stopped\",\"item_id\":\"v%u\"}", turn);
    receive(text, QR_SPEECH_END);
    snprintf(text, sizeof(text), "{\"type\":\"response.created\",\"response\":{\"id\":\"r%u\"}}", turn);
    receive(text, QR_BEGIN);
}

static void stage(const char *id, const char *name, const char *args)
{
    char text[768];
    snprintf(text, sizeof(text), "{\"type\":\"response.function_call_arguments.done\","
             "\"response_id\":\"r%u\",\"call_id\":\"%s\",\"name\":\"%s\",\"arguments\":\"%s\"}",
             turn, id, name, args);
    receive(text, QR_IGNORE);
}

static bool finish(const char *status, qr_action_t expected)
{
    char text[256];
    snprintf(text, sizeof(text), "{\"type\":\"response.done\",\"response\":{\"id\":\"r%u\","
             "\"status\":\"%s\"}}", turn, status);
    return receive(text, expected);
}

static void light(const char *id)
{
    stage(id, "set_light", "{\\\"red\\\":3,\\\"green\\\":4,\\\"blue\\\":5}");
}

static void batch(void)
{
    begin();
    light("lamp");
    finish("completed", QR_TOOLS);
}

static void submit(void)
{
    CHECK(qr_voice_submit(&lane, &session, qr_voice_epoch(), 1000) == QR_VOICE_PENDING);
    CHECK(session.voice_pending && !session.call_count && !session.tools_allowed);
}

static void queue_result(void)
{
    wait_idle();
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_PENDING);
    CHECK(qr_voice_holds(&lane));
}

typedef struct {
    unsigned outputs, resumes, errors;
    bool fail, inject, busy, scene;
} wire_t;

static bool capture(void *arg, const char *text, size_t len)
{
    wire_t *wire = arg;
    CHECK(!engine_voice_epoch() && len == strlen(text));
    atomic_store(&inside_tx, true);
    while (atomic_load(&pause_tx)) yield_cpu();
    atomic_store(&inside_tx, false);
    if (strstr(text, "\"response.create\"")) {
        ++wire->resumes;
    } else {
        ++wire->outputs;
        cJSON *root = cJSON_Parse(text);
        cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "item");
        const char *raw = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "output"));
        CHECK(raw);
        cJSON *result = cJSON_Parse(raw);
        cJSON *ok = cJSON_GetObjectItemCaseSensitive(result, "ok");
        CHECK(cJSON_IsBool(ok));
        if (cJSON_IsFalse(ok)) ++wire->errors;
        if (strstr(raw, "voice_busy")) wire->busy = true;
        if (strstr(raw, "50%")) wire->scene = true;
        cJSON_Delete(result);
        cJSON_Delete(root);
        if (wire->inject) atomic_store(&packets, 1);
    }
    return !wire->fail;
}

static void *send_worker(void *ctx)
{
    CHECK(qr_voice_transmit(&lane, capture, ctx));
    return NULL;
}

static void normal(void)
{
    unsigned initial_executions = executions;
    turn = 0; // The wake response below uses r0.
    reset();
    qr_session_reset(&session);
    receive("{\"type\":\"session.created\"}", QR_UPDATE);
    char update[QR_UPDATE_CAP];
    CHECK(qr_session_update_context(update, sizeof(update), QR_DEFAULT_MODEL, "Tina",
                                    "server_vad", NULL, NULL, NULL, true));
    CHECK(strstr(update, "skill_light_scene") && strstr(update, "\"turn_detection\":null"));
    qr_session_update_sent(&session);
    receive("{\"type\":\"session.updated\"}", QR_ENABLE);
    session.phase = QR_WAIT_WAKE_COMMIT;
    receive("{\"type\":\"input_audio_buffer.committed\"}", QR_WAKE_COMMITTED);
    session.wake_response = true;
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"r0\"}}", QR_BEGIN);
    light("unsolicited");
    finish("completed", QR_FINISH);
    CHECK(!session.call_count && !session.tools_allowed && !lights);
    CHECK(qr_restore_vad(update, sizeof(update), "server_vad") && !strstr(update, "tools"));
    begin();
    stage("scene", "skill_light_scene", "{\\\"scene\\\":\\\"reading\\\",\\\"brightness\\\":50}");
    light("second");
    light("second");
    finish("completed", QR_TOOLS);
    CHECK(session.call_count == 2);
    submit();
    wait_idle();
    CHECK(lights == 2 && executions == initial_executions + 2);
    atomic_store(&packets, 1);
    CHECK(qr_voice_poll(&lane, &session, 101) == QR_VOICE_PENDING && !qr_voice_holds(&lane));
    atomic_store(&packets, 0);
    queue_result();
    wire_t wire = {.inject = true};
    send_worker(&wire);
    CHECK(wire.scene && wire.outputs == 1 && !wire.resumes);
    atomic_store(&packets, 0);
    wire.inject = false;
    queue_result();
    send_worker(&wire);
    CHECK(wire.outputs == 2 && wire.resumes == 1 && !wire.errors);
    CHECK(qr_voice_poll(&lane, &session, 99) == QR_VOICE_PENDING);
    CHECK(qr_voice_poll(&lane, &session, 100) == QR_VOICE_RESUMED);
    CHECK(session.awaiting_reply && !session.followup.light_ok && !live);
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"follow\"}}", QR_BEGIN);
    CHECK(!session.tools_allowed && session.followup.tool_reply);
    qr_session_interrupt(&session);
    for (unsigned i = 0; i < 20; ++i) {
        char id[20];
        snprintf(id, sizeof(id), "retired%u", i);
        begin();
        light(id);
        qr_session_interrupt(&session);
    }
    begin();
    light("second");
    finish("completed", QR_TOOLS);
    CHECK(session.calls[0].kind == QR_REJECT);
    submit();
    queue_result();
    wire = (wire_t){0};
    send_worker(&wire);
    CHECK(wire.errors == 1 && wire.resumes == 1 && lights == 2);
    reset();
    begin();
    light("no");
    stage("end", "end_conversation", "{}");
    finish("completed", QR_SLEEP);
    CHECK(!session.call_count && qr_voice_submit(&lane, &session, qr_voice_epoch(), 1000) == QR_VOICE_STALE);
    CHECK(!live && lights == 2);
}

static void block_job(void)
{
    reset();
    batch();
    atomic_store(&pause_vm, true);
    submit(); // Must return even though only this thread can release the worker.
    while (!atomic_load(&inside_vm)) yield_cpu();
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_PENDING && !qr_voice_holds(&lane));
}

static void unblock_job(unsigned before)
{
    atomic_store(&pause_vm, false);
    wait_idle();
    CHECK(lights == before && !live);
}

static void revoked(void)
{
    unsigned before = lights;
    block_job();
    atomic_store(&packets, 1); // VAD fragment races the last instruction.
    atomic_store(&pause_vm, false);
    wait_idle();
    CHECK(lights == before && !qr_voice_holds(&lane));
    qr_voice_cancel(&lane);
    CHECK(!live);

    block_job();
    receive("{\"type\":\"input_audio_buffer.speech_started\",\"item_id\":\"barge\"}", QR_MUTE);
    CHECK(session.speaking && !session.voice_pending);
    qr_voice_cancel(&lane);
    unblock_job(before);

    block_job();
    CHECK(finish("cancelled", QR_IGNORE));
    qr_voice_cancel(&lane);
    qr_session_interrupt(&session);
    unblock_job(before);

    block_job();
    atomic_store(&clock_us, 1000);
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_STALE);
    unblock_job(before);

    block_job();
    atomic_store(&fault, NET_LINK);
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_STALE);
    reset(); // A new socket can start before the old job retires.
    batch();
    submit();
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_PENDING);
    wire_t wire = {0};
    send_worker(&wire);
    CHECK(wire.busy && wire.errors == 1 && wire.resumes == 1);
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_RESUMED && !session.followup.light_ok);
    unblock_job(before);

    block_job();
    engine_kill_all();
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_STALE && !engine_arm());
    unblock_job(before);
    while (!engine_quiescent()) yield_cpu();
    CHECK(engine_arm());
    reset();
    uint32_t epoch = qr_voice_epoch();
    batch();
    engine_kill_all();
    while (!engine_quiescent()) yield_cpu();
    CHECK(engine_arm() && qr_voice_epoch() != epoch);
    CHECK(qr_voice_submit(&lane, &session, epoch, 1000) == QR_VOICE_STALE);
    CHECK(!live && lights == before);
}

static void tx_and_errors(void)
{
    reset();
    batch();
    submit();
    queue_result();
    wire_t wire = {0};
    pthread_t tx;
    atomic_store(&pause_tx, true);
    CHECK(!pthread_create(&tx, NULL, send_worker, &wire));
    while (!atomic_load(&inside_tx)) yield_cpu();
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_PENDING);
    CHECK(receive("{\"type\":\"input_audio_buffer.cleared\"}", QR_IGNORE));
    qr_voice_cancel(&lane);
    qr_session_interrupt(&session);
    atomic_store(&pause_tx, false);
    CHECK(!pthread_join(tx, NULL));
    CHECK(wire.outputs == 1 && !wire.resumes && !live);

    reset();
    batch();
    for (unsigned i = 1; i <= 2; ++i) {
        fail_alloc = i;
        CHECK(qr_voice_submit(&lane, &session, qr_voice_epoch(), 1000) == QR_VOICE_ALLOC);
        CHECK(!live && session.call_count == 1);
    }
    fail_alloc = 0;
    atomic_store(&light_error, true);
    submit();
    queue_result();
    atomic_store(&light_error, false);
    wire = (wire_t){0};
    send_worker(&wire);
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_RESUMED && !session.followup.light_ok);
    CHECK(wire.errors == 1 && wire.resumes == 1 && !live);

    reset();
    batch();
    submit();
    queue_result();
    wire = (wire_t){.fail = true};
    CHECK(!qr_voice_transmit(&lane, capture, &wire));
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_STALE && !wire.resumes && !live);

    reset();
    batch();
    submit();
    queue_result();
    engine_kill_all();
    while (!engine_quiescent()) yield_cpu();
    CHECK(engine_arm());
    wire = (wire_t){0};
    send_worker(&wire);
    CHECK(!wire.outputs && !wire.resumes);
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_STALE && !live);
}

enum revoke_reason { VAD, CLEARED, DELETED, PACKET, KILL };

static void output_race(int stage, enum revoke_reason reason, unsigned failures)
{
    reset();
    CHECK(qr_light_safe_off() && !lit);
    unsigned before = lights, black = black_frames;
    uint32_t epoch = qr_voice_epoch();
    batch();
    fail_black = failures;
    atomic_store(&pause_rmt, stage);
    submit();
    while (!atomic_load(&inside_rmt)) yield_cpu();
    CHECK(!qr_light_safe_off() && !engine_output_begin(epoch));
    if (reason == PACKET) {
        atomic_store(&packets, 1);
    } else if (reason == KILL) {
        engine_kill_all();
        CHECK(!engine_arm() && !engine_quiescent());
        CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_STALE);
    } else {
        if (reason == VAD) {
            receive("{\"type\":\"input_audio_buffer.speech_started\",\"item_id\":\"new\"}", QR_MUTE);
            CHECK(!session.voice_pending);
        } else {
            char text[128];
            snprintf(text, sizeof(text), "{\"type\":\"%s\",\"item_id\":\"v%u\"}",
                     reason == CLEARED ? "input_audio_buffer.cleared" : "conversation.item.deleted", turn);
            CHECK(receive(text, QR_IGNORE));
            qr_session_interrupt(&session);
        }
        qr_voice_cancel(&lane); // RX must return before the worker is released.
        CHECK(!atomic_load(&lane.active) && live == 2);
    }
    atomic_store(&pause_rmt, NO_PAUSE);
    wait_idle();
    if (reason == KILL) {
        while (!engine_quiescent()) yield_cpu();
        CHECK(engine_arm() && qr_voice_epoch() != epoch);
    } else {
        CHECK(engine_epoch_valid(epoch));
    }
    bool submitted = stage == TRANSMIT || stage == WAIT_DONE;
    CHECK(lights == before + submitted);
    if (reason == PACKET) {
        CHECK(!receive("{\"type\":\"noop\"}", QR_IGNORE));
        atomic_store(&packets, 0);
        queue_result();
        wire_t wire = {0};
        send_worker(&wire);
        CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_RESUMED);
        CHECK(wire.outputs == 1 && wire.resumes == 1 && wire.errors == !submitted);
        CHECK(black_frames == black && lit == submitted);
    } else {
        CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_IDLE);
        CHECK(black_frames == black + (submitted ? (failures ? 2u : 1u) : 0u));
        CHECK(lit == (failures == 2) && needs_off == lit && !fail_black);
    }
    CHECK(!live && qr_light_safe_off() && !lit && !needs_off);
}

static void malformed(void)
{
    reset();
    receive("{\"type\":\"noop\",\"nested\":{\"x\":1,\"x\":2}}", QR_INVALID);
    receive("{\"type\":\"noop\",\"data\":\"\\u0000\"}", QR_INVALID);
    receive("{\"type\":\"noop\",\"bad\":\"\xc0\xaf\"}", QR_INVALID);
    receive("{\"type\":\"noop\"}x", QR_INVALID);
    char text[2300] = "{\"type\":\"noop\",\"data\":[";
    size_t off = strlen(text);
    for (unsigned i = 0; i < 1024; ++i) {
        text[off++] = '0';
        text[off++] = ',';
    }
    strcpy(text + off - 1, "]}");
    receive(text, QR_INVALID);
}

int main(void)
{
    CHECK(engine_init(&(engine_config_t){.safe_outputs = qr_light_safe_off}));
    qr_voice_init(&lane, &fault, &packets, now_us);
    malformed();
    output_race(SETUP, VAD, 0);
    normal();
    revoked();
    tx_and_errors();
    output_race(ENABLE, CLEARED, 0);
    output_race(ENABLE, PACKET, 0);
    output_race(TRANSMIT, DELETED, 0);
    output_race(WAIT_DONE, CLEARED, 1);
    output_race(WAIT_DONE, VAD, 2);
    output_race(WAIT_DONE, PACKET, 0);
    output_race(WAIT_DONE, KILL, 0);
    qr_voice_cancel(&lane);
    engine_host_shutdown();
    CHECK(!live && !atomic_load(&lane.active) && !atomic_load(&lane.tx));
    printf("voice: %u/%u checks PASS\n", checks, checks);
    return 0;
}

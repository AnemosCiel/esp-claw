// SPDX-License-Identifier: Apache-2.0
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "data_store.h"
#include "engine_internal.h"
#include "nvs.h"
#include "qr_light.h"
#include "qr_lua_defaults.h"
#include "qr_retry.h"
#include "qr_voice_job.h"
#include "qr_wake_words.h"
#include "qr_volume.h"
#include "store_host.h"

static unsigned checks;
// No request strings, transcripts or result bodies in logs, even on failure.
#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "voice4 failed at line %d\n", __LINE__); exit(1); \
} ++checks; } while (0)
#define FIELD(o, k) cJSON_GetObjectItemCaseSensitive((o), (k))
#define TEXT(o, k) cJSON_GetStringValue(FIELD(o, k))
#define MEMORY "memory_manage"
#define VOLUME "set_volume"
#define ADD "{\"op\":\"add\",\"text\":\"fixture-A\"}"

static qr_persona_t persona;
static qr_config_t cfg;
static qr_session_t s;
static qr_action_history_t history;
static qr_voice_lane_t lane;
static qr_skill_set_t skills;
static atomic_int fault;
static atomic_uint packets;
static atomic_llong clock_us;
static unsigned turn;
static cJSON *results[QR_CALL_LIMIT];
static unsigned sent, resumes;
static atomic_int pause_at;
static atomic_bool paused;
static char update[QR_UPDATE_CAP];

static int64_t now_us(void) { return clock_us; }
static void yield_cpu(void)
{
    struct timespec ts = {.tv_nsec = 1000000};
    nanosleep(&ts, NULL);
}

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out)
{
    (void)name; (void)mode; (void)out;
    return ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *dst, size_t *size)
{
    (void)h; (void)key; (void)dst; (void)size;
    return ESP_FAIL;
}
esp_err_t nvs_get_used_entry_count(nvs_handle_t h, size_t *used)
{
    (void)h; (void)used;
    return ESP_FAIL;
}
void nvs_close(nvs_handle_t h) { (void)h; }
static bool safe(void) { return true; }
bool qr_light_set_guarded(uint8_t r, uint8_t g, uint8_t b, qr_light_guard_t guard)
{
    (void)r; (void)g; (void)b; (void)guard;
    return false;
}

enum { NONE, BEFORE_PREPARE, AFTER_PREPARE };
data_status_t data_test_cut(const char *stage)
{
    if ((pause_at == BEFORE_PREPARE && !strcmp(stage, "after_data")) ||
        (pause_at == AFTER_PREPARE && !strcmp(stage, "after_prepare"))) {
        paused = true;
        while (pause_at) yield_cpu();
        paused = false;
    }
    return DATA_OK;
}

static void idle(void)
{
    for (;;) {
        e_lock();
        bool done = !e_service.voice_job;
        e_unlock();
        if (done) break;
        yield_cpu();
    }
}

static qr_action_t receive(const char *fmt, ...)
{
    char msg[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    CHECK(n > 0 && (size_t)n < sizeof(msg));
    ++packets;
    qr_event_t event;
    qr_action_t action = qr_session_receive(&s, msg, (size_t)n, &event);
    qr_voice_observe(&lane, &s);
    if (action == QR_MUTE || action == QR_BARGE || action == QR_BEGIN) qr_voice_cancel(&lane);
    if (event.revoke_tools) {
        qr_voice_cancel(&lane);
        qr_session_interrupt(&s);
    }
    if (action == QR_USER_TEXT) qr_persona_stage(&persona, event.value);
    qr_event_free(&event);
    --packets;
    return action;
}

static void reconnect(void)
{
    qr_voice_cancel(&lane);
    qr_session_reset(&s);
    s.phase = QR_READY;
    s.skills = skills;
    qr_voice_bind(&lane, &s, &history, &persona);
    fault = NET_OK;
    clock_us = 100;
}

static qr_action_t input(const char *event, unsigned id)
{
    return receive("{\"type\":\"input_audio_buffer.%s\",\"item_id\":\"i%u\"}", event, id);
}

static void speech(void)
{
    ++turn;
    CHECK(input("speech_started", turn) == QR_MUTE);
    CHECK(input("speech_stopped", turn) == QR_SPEECH_END);
}

static void created(unsigned id)
{
    CHECK(receive("{\"type\":\"response.created\",\"response\":{\"id\":\"r%u\"}}", id) == QR_BEGIN);
}

static void begin(void)
{
    reconnect();
    speech();
    CHECK(input("committed", turn) == QR_IGNORE);
    created(turn);
    CHECK(s.grant.authorized);
}

static void stage(unsigned id, const char *name, const char *args)
{
    cJSON ref = {.type = cJSON_String | cJSON_IsReference, .valuestring = (char *)args};
    char *quoted = cJSON_PrintUnformatted(&ref);
    CHECK(quoted);
    CHECK(receive("{\"type\":\"response.function_call_arguments.done\",\"response_id\":\"r%u\","
                  "\"call_id\":\"c%u\",\"name\":\"%s\",\"arguments\":%s}",
                  turn, id, name, quoted) == QR_IGNORE);
    cJSON_free(quoted);
}

static qr_action_t done(const char *status, const char *output)
{
    return receive("{\"type\":\"response.done\",\"response\":{\"id\":\"r%u\","
                   "\"status\":\"%s\"%s}}", turn, status, output);
}

static void submit(void)
{
    CHECK(qr_voice_submit(&lane, &s, engine_epoch(), 1000) == QR_VOICE_PENDING);
    CHECK(s.voice_pending && !s.tools_allowed && !s.call_count);
    CHECK(qr_voice_submit(&lane, &s, engine_epoch(), 1000) == QR_VOICE_STALE);
}

static bool capture(void *ctx, const char *payload, size_t len)
{
    (void)ctx;
    CHECK(len == strlen(payload) && !strstr(payload, "fixture-"));
    cJSON *root = cJSON_Parse(payload);
    CHECK(root && TEXT(root, "type") && !resumes);
    if (!strcmp(TEXT(root, "type"), "response.create")) {
        ++resumes;
    } else {
        cJSON *item = FIELD(root, "item");
        CHECK(sent < QR_CALL_LIMIT && !strcmp(TEXT(root, "type"), "conversation.item.create") &&
              item && !strcmp(TEXT(item, "type"), "function_call_output"));
        results[sent] = cJSON_Parse(TEXT(item, "output"));
        CHECK(results[sent] && cJSON_IsBool(FIELD(results[sent], "ok")));
        ++sent;
    }
    cJSON_Delete(root);
    return true;
}

static void transmit(unsigned count, bool ok)
{
    idle();
    while (sent) cJSON_Delete(results[--sent]);
    resumes = 0;
    CHECK(qr_voice_poll(&lane, &s, 0) == QR_VOICE_PENDING && qr_voice_holds(&lane));
    CHECK(qr_voice_transmit(&lane, capture, NULL));
    CHECK(qr_voice_transmit(&lane, capture, NULL));
    CHECK(sent == count && resumes == 1);
    CHECK(qr_voice_poll(&lane, &s, 0) == QR_VOICE_RESUMED);
    CHECK(!s.grant.authorized && !s.followup.light_ok);
    for (unsigned i = 0; i < sent; ++i) {
        CHECK(!!cJSON_IsTrue(FIELD(results[i], "ok")) == ok);
    }
}

static void execute(unsigned count, bool ok)
{
    CHECK(done("completed", "") == QR_TOOLS);
    submit();
    transmit(count, ok);
}

static void asr_fail(unsigned id)
{
    CHECK(receive("{\"type\":\"conversation.item.input_audio_transcription.failed\","
                  "\"item_id\":\"i%u\"}", id) == QR_TRANSCRIPTION_ERROR);
}

static qr_indicator_voice_t live_state(void)
{
    return qr_voice_indicator(&lane, &s, true, false, false, now_us());
}

static void indicator(void)
{
    reconnect();
    CHECK(qr_voice_indicator(&lane, &s, false, false, false, 100) == QR_IND_CONNECTING);
    CHECK(qr_voice_indicator(&lane, &s, false, true, false, 100) == QR_IND_LISTENING);
    CHECK(qr_voice_indicator(&lane, &s, false, true, true, 100) == QR_IND_SPEAKING);
    s.history = NULL;
    CHECK(qr_voice_indicator(&lane, &s, false, false, false, 100) == QR_IND_IDLE);
    reconnect();
    s.wake_response = s.silent_wake = true;
    created(++turn);
    CHECK(live_state() == QR_IND_LISTENING);

    reconnect();
    CHECK(live_state() == QR_IND_LISTENING);
    CHECK(input("speech_started", ++turn) == QR_MUTE);
    CHECK(live_state() == QR_IND_LISTENING);
    CHECK(input("speech_stopped", turn) == QR_SPEECH_END);
    s.action_deadline_us = 30000100;
    CHECK(live_state() == QR_IND_CONNECTING);
    CHECK(qr_voice_indicator(&lane, &s, true, false, false, 30000100) == QR_IND_LISTENING);
    CHECK(input("committed", turn) == QR_IGNORE);
    created(turn);
    CHECK(live_state() == QR_IND_CONNECTING);
    CHECK(qr_voice_indicator(&lane, &s, true, false, true, 100) == QR_IND_SPEAKING);
    stage(turn, VOLUME, "{}");
    CHECK(done("completed", "") == QR_TOOLS);
    CHECK(live_state() == QR_IND_CONNECTING);
    submit();
    CHECK(live_state() == QR_IND_CONNECTING);
    transmit(1, false);
    CHECK(live_state() == QR_IND_CONNECTING);
    created(++turn);
    CHECK(live_state() == QR_IND_CONNECTING);
    CHECK(receive("{\"type\":\"response.audio.delta\",\"response_id\":\"r%u\",\"delta\":\"AAAA\"}",
                  turn) == QR_AUDIO);
    CHECK(qr_voice_indicator(&lane, &s, true, false, true, 100) == QR_IND_SPEAKING);
    CHECK(receive("{\"type\":\"response.audio.done\",\"response_id\":\"r%u\"}", turn) == QR_FINISH);
    CHECK(live_state() == QR_IND_LISTENING);
    CHECK(done("completed", "") == QR_IGNORE);
    CHECK(live_state() == QR_IND_LISTENING);
    begin();
    CHECK(input("speech_started", ++turn) == QR_BARGE);
    CHECK(live_state() == QR_IND_LISTENING);
    begin();
    CHECK(done("cancelled", "") == QR_MUTE);
    CHECK(live_state() == QR_IND_LISTENING);
}

static void parser(void)
{
    qr_tool_action_t a;
    const char *bad[] = {
        "{}", "{\"slot\":1,\"op\":\"add\",\"text\":\"x\"}", "{\"op\":\"add\",\"text\":42}",
        "{\"op\":\"add\",\"text\":\"x\",\"\\u0074ext\":\"y\"}", "{\"op\":\"delete\",\"id\":\"1\"}",
        "{\"op\":\"update\",\"text\":\"x\"}", "{\"op\":\"add\",\"text\":\"x\\u0000y\"}",
        "{\"op\":\"add\",\"text\":\"x\",\"id\":\"\"}", "{\"op\":\"clear\"}",
        "{\"op\":\"delete\",\"id\":\"ABCDEF00000000000000000000000000\"}",
        "{\"op\":\"delete\",\"id\":\"abcdef00000000000000000000000000\",\"text\":\"\"}"
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        CHECK(!qr_action_parse(&a, MEMORY, bad[i]) && a.type == QR_ACTION_MEMORY);
    }
    char args[256];
    for (int n = 128; n <= 129; ++n) {
        snprintf(args, sizeof(args), "{\"op\":\"add\",\"text\":\"%0*d\"}", n, 1);
        CHECK(qr_action_parse(&a, MEMORY, args) == (n == 128));
    }
    const char *vol[] = {"{}", "{\"level\":101}", "{\"level\":-0}", "{\"level\":1e-999}",
        "{\"level\":99.9999999999999999}", "{\"muted\":0}", "{\"level\":true}", "{\"level\":null}",
        "{\"level\":1,\"level\":2}", "{\"muted\":true,\"extra\":1}", "{\"level\":1}x"};
    for (unsigned i = 0; i < sizeof(vol) / sizeof(*vol); ++i) CHECK(!qr_action_parse(&a, VOLUME, vol[i]));
    CHECK(qr_action_parse(&a, VOLUME, "{\"level\":0}") && !a.level && a.muted == -1);
    CHECK(qr_action_parse(&a, VOLUME, "{\"level\":100,\"muted\":true}") && a.level == 100 && a.muted == 1);
}

static void check_mapping(unsigned changed)
{
    cJSON *map = FIELD(results[0], "replace_ids");
    CHECK(cJSON_IsArray(map) && cJSON_GetArraySize(map) == QR_MEMORY_COUNT);
    CHECK(cJSON_GetNumberValue(FIELD(results[0], "changed_position")) == changed);
    for (int i = 0; i < QR_MEMORY_COUNT; ++i) {
        char id[QR_MEMORY_ID_CAP];
        cJSON *entry = cJSON_GetArrayItem(map, i);
        if (qr_memory_id(&persona.profile, i, id)) {
            CHECK(cJSON_IsString(entry) && !strcmp(id, entry->valuestring));
        } else CHECK(cJSON_IsNull(entry));
    }
}

static void durable(void)
{
    qr_profile_t disk;
    uint64_t base = persona.profile.revision;
    begin();
    stage(turn, MEMORY, ADD);
    stage(turn, MEMORY, ADD);
    CHECK(s.call_count == 1 && s.asr == QR_ASR_COMMITTED);
    char final[512];
    snprintf(final, sizeof(final), ",\"output\":[{\"type\":\"function_call\",\"name\":\"memory_manage\","
             "\"call_id\":\"c%u\",\"arguments\":\"{\\\"text\\\":\\\"fixture-A\\\",\\\"op\\\":\\\"add\\\"}\"}]", turn);
    CHECK(done("completed", final) == QR_TOOLS);
    submit();
    idle();
    CHECK(done("completed", final) == QR_IGNORE);
    stage(turn, MEMORY, ADD);
    CHECK(s.grant.authorized);
    CHECK(qr_profile_load(&disk) == QR_PROFILE_OK && disk.revision == base + 1);
    CHECK(!strcmp(disk.people[0].memories[0], "fixture-A") && persona.profile.revision == base);
    transmit(1, true);
    CHECK(persona.profile.revision == base + 1 && !persona.prior[QR_HISTORY_TURNS - 1].user[0]);
    check_mapping(1);
    char id[QR_MEMORY_ID_CAP], edit[256];
    CHECK(qr_memory_id(&disk, 0, id));
    snprintf(edit, sizeof(edit), "{\"op\":\"update\",\"id\":\"%s\",\"text\":\"fixture-B\"}", id);
    // A continuation cannot spend the consumed grant.
    created(++turn);
    stage(turn, MEMORY, edit);
    CHECK(!s.call_count && !s.grant.authorized && done("completed", "") == QR_FINISH);
    speech();
    CHECK(input("committed", turn) == QR_IGNORE);
    created(turn);
    stage(turn, MEMORY, edit);
    execute(1, true);
    check_mapping(1);
    CHECK(!strcmp(persona.profile.people[0].memories[0], "fixture-B"));
    begin();
    snprintf(edit, sizeof(edit), "{\"op\":\"delete\",\"id\":\"%s\"}", id);
    stage(turn, MEMORY, edit);
    execute(1, false);
    CHECK(qr_memory_id(&persona.profile, 0, id));
    begin();
    snprintf(edit, sizeof(edit), "{\"op\":\"delete\",\"id\":\"%s\"}", id);
    stage(turn, MEMORY, edit);
    execute(1, true);
    check_mapping(1);
    CHECK(qr_profile_load(&disk) == QR_PROFILE_OK && disk.revision == base + 3 &&
          !disk.people[0].memories[0][0] && disk.people[0].memories[2][0]);
}

static void disallow(void)
{
    stage(turn, MEMORY, ADD);
    execute(1, false);
}

static void ordering(void)
{
    qr_profile_t disk;
    uint64_t base = persona.profile.revision;
    reconnect();
    speech();
    CHECK(receive("{\"type\":\"input_audio_buffer.committed\",\"item_id\":\"i%u\","
                  "\"status\":\"failed\"}", turn) == QR_IGNORE);
    CHECK(input("committed", turn) == QR_IGNORE);
    created(turn);
    disallow();
    reconnect();
    speech();
    CHECK(input("committed", turn) == QR_IGNORE);
    CHECK(receive("{\"type\":\"response.created\",\"response\":{\"id\":\"r%u\","
                  "\"input_item_id\":\"other\"}}", turn) == QR_BEGIN);
    disallow();
    begin();
    stage(turn, MEMORY, ADD);
    CHECK(done("completed", ",\"input_item_id\":\"other\"") == QR_TOOLS);
    submit();
    transmit(1, false);
    begin();
    CHECK(receive("{\"type\":\"conversation.item.input_audio_transcription.completed\","
                  "\"item_id\":\"i%u\",\"transcript\":\"fixture-transcript\"}", turn) == QR_USER_TEXT);
    CHECK(receive("{\"type\":\"conversation.item.input_audio_transcription.completed\","
                  "\"item_id\":\"i%u\",\"status\":\"failed\"}", turn) == QR_IGNORE);
    disallow();
    reconnect();
    speech();
    CHECK(input("committed", turn + 10000) == QR_IGNORE);
    created(turn);
    CHECK(input("committed", turn) == QR_IGNORE);
    disallow();
    reconnect();
    ++turn;
    asr_fail(turn);
    CHECK(input("speech_started", turn) == QR_MUTE);
    CHECK(input("speech_stopped", turn) == QR_SPEECH_END);
    CHECK(input("committed", turn) == QR_IGNORE);
    created(turn);
    disallow();
    reconnect();
    ++turn;
    CHECK(input("speech_started", turn) == QR_MUTE);
    CHECK(input("committed", turn) == QR_IGNORE);
    CHECK(input("speech_stopped", turn) == QR_SPEECH_END);
    CHECK(input("committed", turn) == QR_IGNORE);
    created(turn);
    disallow();
    begin();
    CHECK(receive("{\"type\":\"conversation.item.input_audio_transcription.completed\","
                  "\"item_id\":\"i%u\",\"transcript\":\"fixture-transcript\"}", turn) == QR_USER_TEXT);
    asr_fail(turn);
    CHECK(input("committed", turn) == QR_IGNORE);
    disallow();
    begin();
    stage(turn, MEMORY, ADD);
    CHECK(done("completed", "") == QR_TOOLS);
    asr_fail(turn);
    submit();
    transmit(1, false);
    begin();
    stage(turn, MEMORY, ADD);
    stage(turn + 10000, MEMORY, "{}");
    execute(2, false);
    begin();
    stage(turn, MEMORY, ADD);
    stage(turn + 10000, MEMORY, ADD);
    execute(2, false);
    begin();
    stage(turn, MEMORY, ADD);
    stage(turn + 10000, MEMORY, ADD);
    stage(turn + 20000, "set_light", "{\"red\":1,\"green\":2,\"blue\":3}");
    CHECK(done("completed", "") == QR_TOOLS && s.call_count == 3);
    CHECK(s.calls[0].kind == QR_REJECT && s.calls[1].kind == QR_REJECT && s.calls[2].kind == QR_REJECT);
    submit();
    transmit(3, false);
    begin();
    stage(turn, MEMORY, ADD);
    stage(turn + 10000, MEMORY, ADD);
    stage(turn + 20000, "end_conversation", "{}");
    CHECK(done("completed", "") == QR_SLEEP && !s.call_count);
    begin();
    stage(turn, MEMORY, ADD);
    stage(turn, MEMORY, "{\"op\":\"add\",\"text\":\"fixture-X\"}");
    execute(1, false);
    begin();
    stage(turn, MEMORY, ADD);
    CHECK(done("completed", ",\"output\":[]") == QR_TOOLS);
    submit();
    transmit(1, false);
    begin();
    stage(turn, MEMORY, ADD);
    CHECK(done("cancelled", "") == QR_MUTE);
    unsigned old = turn;
    reconnect();
    speech();
    CHECK(input("committed", turn) == QR_IGNORE);
    created(old);
    CHECK(!s.grant.authorized);
    reconnect();
    CHECK(input("speech_started", old) == QR_MUTE);
    CHECK(input("speech_stopped", old) == QR_SPEECH_END);
    CHECK(input("committed", old) == QR_IGNORE);
    created(++turn);
    disallow();
    begin();
    stage(old, MEMORY, ADD);
    execute(1, false);
    begin();
    stage(turn, MEMORY, ADD);
    CHECK(done("completed", "") == QR_TOOLS);
    CHECK(done("incomplete", "") == QR_IGNORE);
    CHECK(qr_voice_submit(&lane, &s, engine_epoch(), 1000) == QR_VOICE_STALE);
    begin();
    stage(turn, MEMORY, ADD);
    CHECK(done("completed", "") == QR_TOOLS);
    clock_us = 1000;
    CHECK(qr_voice_submit(&lane, &s, engine_epoch(), 1000) == QR_VOICE_STALE);
    begin();
    stage(turn, MEMORY, ADD);
    CHECK(done("completed", "") == QR_TOOLS);
    s.action_deadline_us = 100;
    CHECK(qr_voice_submit(&lane, &s, engine_epoch(), 1000) == QR_VOICE_STALE);
    begin();
    stage(turn, MEMORY, ADD);
    CHECK(receive("{\"type\":\"conversation.item.deleted\",\"item_id\":\"i%u\"}", turn) == QR_IGNORE);
    CHECK(done("completed", "") == QR_IGNORE && !s.grant.authorized);
    reconnect();
    s.history = NULL;
    speech();
    CHECK(input("committed", turn) == QR_IGNORE);
    created(turn);
    disallow();
    reconnect();
    s.wake_response = s.silent_wake = true;
    created(++turn);
    stage(turn, MEMORY, ADD);
    CHECK(!s.call_count && !s.grant.authorized);
    CHECK(qr_profile_load(&disk) == QR_PROFILE_OK && disk.revision == base);
}

static void races(void)
{
    qr_profile_t disk;
    uint64_t base = persona.profile.revision;
    for (int mode = 0; mode < 9; ++mode) {
        begin();
        stage(turn, MEMORY, ADD);
        CHECK(done("completed", "") == QR_TOOLS);
        pause_at = mode == 8 ? AFTER_PREPARE : BEFORE_PREPARE;
        bool slow = mode == 0 || mode == 8;
        if (slow) CHECK(qr_voice_submit(&lane, &s, engine_epoch(), 1000000) == QR_VOICE_PENDING);
        else submit();
        while (!paused) yield_cpu();
        if (slow) {
            clock_us = 600100;
            CHECK(live_state() == QR_IND_CONNECTING);
            ++clock_us;
            CHECK(live_state() == QR_IND_PROCESSING && s.voice_pending);
            CHECK(qr_voice_indicator(&lane, &s, true, false, true, now_us()) == QR_IND_SPEAKING);
            CHECK(qr_voice_poll(&lane, &s, 0) == QR_VOICE_PENDING && !atomic_load(&lane.tx));
        }
        CHECK(qr_profile_save_when_idle(&persona.profile) == QR_PROFILE_BUSY);
        switch (mode) {
        case 0: asr_fail(turn); break;
        case 1: CHECK(input("speech_started", turn + 30000) == QR_MUTE); break;
        case 2: CHECK(done("cancelled", "") == QR_IGNORE); break;
        case 3: clock_us = 1000; break;
        case 4: engine_kill_all(); break;
        case 5: stage(turn, MEMORY, "{\"op\":\"add\",\"text\":\"fixture-X\"}"); break;
        case 6: stage(turn + 20000, MEMORY, ADD); break;
        case 7: CHECK(done("completed", ",\"output\":[]") == QR_IGNORE); break;
        case 8: qr_voice_cancel(&lane); break;
        }
        if (slow) CHECK(live_state() != QR_IND_PROCESSING);
        pause_at = NONE;
        idle();
        if (!mode) transmit(1, false);
        else {
            CHECK(qr_voice_poll(&lane, &s, 0) != QR_VOICE_PENDING);
            CHECK(!atomic_load(&lane.tx));
        }
        if (mode == 4) {
            while (!engine_quiescent()) yield_cpu();
            CHECK(engine_arm());
        }
        CHECK(qr_profile_load(&disk) == QR_PROFILE_OK && disk.revision == base + (mode == 8));
    }
    CHECK(lane.reload_profile && persona.profile.revision == base);
    qr_voice_reload(&lane, &cfg);
    CHECK(persona.loaded && persona.profile.revision == base + 1);
    CHECK(qr_persona_prepare(&persona, &skills, &cfg, update, sizeof(update), false));
    CHECK(strstr(update, "fixture-A") && !strstr(update, "fixture-transcript"));
    // A late error cannot undo durable intent. Withhold the success/map
    // and force authoritative reload rather than reusing stale IDs.
    begin();
    stage(turn, MEMORY, "{\"op\":\"add\",\"text\":\"fixture-D\"}");
    CHECK(done("completed", "") == QR_TOOLS);
    pause_at = AFTER_PREPARE;
    submit();
    while (!paused) yield_cpu();
    asr_fail(turn);
    pause_at = NONE;
    transmit(1, false);
    CHECK(!FIELD(results[0], "replace_ids") && lane.reload_profile);
    CHECK(qr_profile_load(&disk) == QR_PROFILE_OK && disk.revision == base + 2);
    qr_voice_reload(&lane, &cfg);
    CHECK(persona.profile.revision == disk.revision);
}

static void volume(void)
{
    qr_volume_init();
    CHECK(qr_volume_set_guarded(56, 0, NULL, NULL)); // same service as web
    reconnect();
    speech();
    created(turn);
    stage(turn, VOLUME, "{\"muted\":true}");
    execute(1, false);
    CHECK(!qr_volume_get().muted && qr_volume_get().level == 56);
    begin();
    stage(turn, VOLUME, "{\"muted\":true}");
    execute(1, true);
    CHECK(qr_volume_get().muted && qr_volume_get().level == 56 && !qr_volume_get().saved);
    CHECK(cJSON_IsFalse(FIELD(results[0], "saved")));
    begin();
    char out[256];
    snprintf(out, sizeof(out), ",\"output\":[{\"type\":\"function_call\",\"name\":\"set_volume\","
             "\"call_id\":\"c%u\",\"arguments\":\"{\\\"level\\\":21}\"}]", turn);
    CHECK(done("completed", out) == QR_TOOLS);
    submit();
    transmit(1, true);
    CHECK(qr_volume_get().level == 21 && qr_volume_get().muted);
    begin();
    stage(turn, VOLUME, "{\"level\":11}");
    stage(turn + 10000, VOLUME, "{\"level\":45}");
    stage(turn + 20000, "set_light", "{\"red\":4,\"green\":5,\"blue\":6}");
    CHECK(done("completed", "") == QR_TOOLS && s.calls[2].kind == QR_REJECT);
    submit();
    transmit(3, false);
    CHECK(qr_volume_get().level == 21);
    begin();
    stage(turn, VOLUME, "{\"level\":47}");
    stage(turn + 10000, MEMORY, "{\"op\":\"add\",\"text\":\"fixture-E\"}");
    stage(turn + 20000, MEMORY, "{\"op\":\"add\",\"text\":\"fixture-F\"}");
    execute(3, false);
    CHECK(qr_volume_get().level == 21);
    begin();
    stage(turn, VOLUME, "{\"level\":95}");
    asr_fail(turn);
    execute(1, false);
    CHECK(qr_volume_get().level == 21);
}

static void conflicts(void)
{
    qr_profile_t disk = persona.profile;
    CHECK(qr_profile_save_when_idle(&disk) == QR_PROFILE_BUSY);
    begin();
    strcpy(disk.soul, "fixture-management");
    for (unsigned i = 0; i < QR_STYLE_COUNT; ++i) strcpy(disk.styles[i], "fixture-tone");
    CHECK(qr_profile_save_web(&disk, false) == QR_PROFILE_OK);
    stage(turn, MEMORY, "{\"op\":\"add\",\"text\":\"fixture-C\"}");
    execute(1, false);
    CHECK(!strcmp(TEXT(results[0], "error"), "profile_conflict"));
    qr_voice_reload(&lane, &cfg);
    CHECK(persona.loaded && !lane.reload_profile && persona.profile.revision == disk.revision);
    CHECK(qr_persona_prepare(&persona, &skills, &cfg, update, sizeof(update), false));
    CHECK(!strstr(update, "fixture-management") && !strstr(update, "fixture-tone"));

    // A later memory write must keep the saved tone on disk without
    // exposing it in this wake's successful tool ACK or WSS retry.
    begin();
    stage(turn, MEMORY, "{\"op\":\"add\",\"text\":\"fixture-live-memory\"}");
    execute(1, true);
    CHECK(qr_profile_load(&disk) == QR_PROFILE_OK && disk.revision == persona.profile.revision);
    CHECK(!strcmp(disk.soul, "fixture-management"));
    for (unsigned i = 0; i < QR_STYLE_COUNT; ++i) {
        CHECK(!strcmp(disk.styles[i], "fixture-tone") && !persona.profile.styles[i][0]);
    }
    CHECK(qr_persona_prepare(&persona, &skills, &cfg, update, sizeof(update), false));
    CHECK(strstr(update, "fixture-live-memory") && !strstr(update, "fixture-management") &&
          !strstr(update, "fixture-tone"));
    CHECK(qr_persona_close(&persona) == QR_PROFILE_OK);
    qr_persona_open(&persona, &cfg);
    CHECK(qr_persona_prepare(&persona, &skills, &cfg, update, sizeof(update), false));
    CHECK(strstr(update, "fixture-management") && strstr(update, "fixture-tone"));
    begin();
    disk.active = 2;
    CHECK(qr_profile_save(&disk) == QR_PROFILE_OK);
    stage(turn, MEMORY, "{\"op\":\"add\",\"text\":\"fixture-C\"}");
    execute(1, false);
    CHECK(!strcmp(TEXT(results[0], "error"), "profile_conflict"));
    qr_voice_reload(&lane, &cfg);
    CHECK(!persona.loaded && !persona.profile.active);
    CHECK(qr_persona_prepare(&persona, &skills, &cfg, update, sizeof(update), false));
    CHECK(!strstr(update, MEMORY) && !strstr(update, "fixture-") && strstr(update, VOLUME));
    disk.active = 0;
    CHECK(qr_profile_save(&disk) == QR_PROFILE_OK);
    qr_persona_open(&persona, &cfg);
    begin();
    disallow();
    CHECK(qr_persona_close(&persona) == QR_PROFILE_OK);
    qr_profile_t after;
    CHECK(qr_profile_load(&after) == QR_PROFILE_OK && after.revision == disk.revision && !after.active);
}

static void wake_and_idle(void)
{
    static const char *const phrases[] = {"deng yi xia", "zan ting", "ting yi xia"};
    CHECK(QR_WAKE_WORD_COUNT == 3);
    for (int i = 0; i < QR_WAKE_WORD_COUNT; ++i) {
        int ranked[] = {i + 1, i ? 1 : 2};
        CHECK(qr_wake_words[i].id == i + 1 && !strcmp(qr_wake_words[i].syllables, phrases[i]));
        CHECK(qr_wake_words[i].interrupt);
        CHECK(qr_wake_matches(2, ranked, true) && !qr_wake_matches(2, ranked, false));
    }
    CHECK(!qr_wake_matches(2, (int[]){4, 1}, true) && !qr_wake_matches(0, NULL, true));
    qr_dialog_t d;
    const unsigned seconds[] = {0, 10, 15, 30};
    for (unsigned i = 0; i < 4; ++i) {
        qr_dialog_wake(&d, 1);
        CHECK(qr_dialog_poll(&d, 30000000, false, false));
        CHECK(!qr_dialog_poll(&d, 30000001, false, false));
        for (unsigned mode = 0; mode < 4; ++mode) {
            qr_dialog_wake(&d, 1);
            qr_dialog_speech_end(&d, 123);
            d.idle_seconds = seconds[i];
            qr_session_t s = {.has_audio = true, .turn_completed = true,
                              .followup = {.terminal = true, .light_ok = mode & 1, .question = mode & 2}};
            qr_dialog_settle(&d, &s, false, 456);
            CHECK(!d.followup_deadline_us && s.followup.terminal);
            qr_dialog_settle(&d, &s, true, 789);
            unsigned wait = mode & 2 ? 30 : mode & 1 ? 8 : seconds[i] ? seconds[i] : 15;
            CHECK(d.followup_deadline_us == 789 + wait * 1000000LL);
            CHECK(qr_dialog_poll(&d, d.followup_deadline_us - 1, false, false));
            CHECK(!qr_dialog_poll(&d, d.followup_deadline_us, false, false));
            qr_dialog_wake(&d, 1000000); // local interrupt resets the short window
            CHECK(!d.followup_deadline_us && qr_dialog_poll(&d, 30999999, false, false));
            CHECK(!qr_dialog_poll(&d, 31000000, false, false));
        }
    }
}

typedef struct { unsigned writes, fail_at; } farewell_wire_t;

static bool farewell_write(void *ctx, const char *payload, size_t len, bool create)
{
    farewell_wire_t *wire = ctx;
    cJSON *root = cJSON_Parse(payload);
    CHECK(len == strlen(payload) && root && TEXT(root, "type"));
    CHECK(++wire->writes <= 3 && create == (wire->writes == 3));
    if (wire->writes == 1) {
        cJSON *session = FIELD(root, "session");
        CHECK(!strcmp(TEXT(root, "type"), "session.update") && cJSON_IsNull(FIELD(session, "turn_detection")));
        CHECK(cJSON_IsArray(FIELD(session, "tools")) && !cJSON_GetArraySize(FIELD(session, "tools")));
    } else if (wire->writes == 2) {
        cJSON *item = FIELD(root, "item");
        char expected[32];
        snprintf(expected, sizeof(expected), "c%u", turn + 20000);
        CHECK(!strcmp(TEXT(root, "type"), "conversation.item.create") &&
              item && !strcmp(TEXT(item, "type"), "function_call_output") &&
              !strcmp(TEXT(item, "call_id"), expected));
        const char *out = TEXT(item, "output");
        CHECK(out && strstr(out, "人设") && strstr(out, "语境") && strstr(out, "道别") && strstr(out, "不再调用工具"));
    } else {
        CHECK(!strcmp(TEXT(root, "type"), "response.create"));
    }
    cJSON_Delete(root);
    return wire->writes != wire->fail_at;
}

static void farewell(void)
{
    begin();
    CHECK(receive("{\"type\":\"response.audio.delta\",\"response_id\":\"r%u\",\"delta\":\"AAA=\"}", turn) == QR_AUDIO);
    stage(turn, "end_conversation", "{}");
    CHECK(done("completed", "") == QR_SLEEP && s.has_audio);
    CHECK(!qr_farewell_start(&s, 10) && !s.farewell_deadline_us && !s.awaiting_reply);

    const char *const statuses[] = {"completed", "cancelled", "failed", "incomplete", "completed"};
    for (unsigned i = 0; i < 5; ++i) {
        begin();
        stage(turn, VOLUME, "{\"level\":7}");
        stage(turn + 20000, "end_conversation", "{}");
        stage(turn + 10000, MEMORY, ADD);
        CHECK(done("completed", "") == QR_SLEEP && !s.has_audio && !s.call_count && !s.grant.authorized);
        CHECK(qr_farewell_start(&s, 10) && !qr_farewell_start(&s, 3000));
        CHECK(s.awaiting_reply && s.followup.hold_uplink && !s.tools_allowed);
        CHECK(!qr_farewell_finished(&s, 8000009, true) && qr_farewell_finished(&s, 8000010, false));
        CHECK(input("speech_started", turn + 1000) == QR_IGNORE && input("speech_stopped", turn + 1000) == QR_IGNORE);
        CHECK(input("committed", turn) == QR_IGNORE && s.asr == QR_ASR_NONE);
        CHECK(receive("{\"type\":\"conversation.item.input_audio_transcription.completed\","
                      "\"item_id\":\"i%u\",\"transcript\":\"fixture-late\"}", turn) == QR_IGNORE);
        CHECK(receive("{\"type\":\"response.created\",\"response\":{\"id\":\"early\"}}") == QR_IGNORE);
        if (!i) {
            for (unsigned fail_at = 1; fail_at <= 3; ++fail_at) {
                farewell_wire_t w = {.fail_at = fail_at};
                CHECK(!qr_farewell_transmit(&s.calls[0], update, sizeof(update), farewell_write, &w));
                CHECK(w.writes == fail_at);
            }
        }
        farewell_wire_t wire = {0};
        CHECK(qr_farewell_transmit(&s.calls[0], update, sizeof(update), farewell_write, &wire) && wire.writes == 3);
        s.wait_for_speech = false; // RX observed WIRE_FAREWELL at the first fragment.
        CHECK(receive("{\"type\":\"response.created\",\"response\":{\"id\":\"r%u\"}}", turn) == QR_IGNORE);
        created(++turn);
        CHECK(s.active && !s.tools_allowed && !s.awaiting_reply && s.followup.hold_uplink);
        CHECK(!qr_farewell_finished(&s, 1000, true));
        CHECK(receive("{\"type\":\"response.created\",\"response\":{\"id\":\"late\"}}") == QR_IGNORE);
        CHECK(receive("{\"type\":\"response.audio.delta\",\"response_id\":\"r%u\",\"delta\":\"AAA=\"}",
                      turn - 1) == QR_IGNORE && !s.has_audio);
        CHECK(input("speech_started", turn + 1001) == QR_IGNORE && !s.speaking);
        stage(turn, "end_conversation", "{}");
        stage(turn + 10000, VOLUME, "{\"level\":77}");
        CHECK(!s.call_count && !s.grant.authorized);
        if (i == 4) {
            CHECK(receive("{\"type\":\"response.audio.delta\",\"response_id\":\"r%u\",\"delta\":\"AAA=\"}", turn) == QR_AUDIO);
            CHECK(receive("{\"type\":\"response.audio_transcript.done\",\"response_id\":\"r%u\","
                          "\"transcript\":\"fixture?\"}", turn) == QR_ASSISTANT_TEXT && s.followup.question);
            CHECK(!qr_farewell_finished(&s, 3000, true));
            CHECK(receive("{\"type\":\"response.audio.done\",\"response_id\":\"r%u\"}", turn) == QR_FINISH);
            CHECK(!qr_farewell_finished(&s, 4000, false) && qr_farewell_finished(&s, 4000, true));
        }
        qr_action_t action = done(statuses[i], ",\"output\":[{\"type\":\"function_call\","
                                  "\"name\":\"end_conversation\",\"call_id\":\"again\",\"arguments\":\"{}\"}]");
        CHECK(action == (i == 4 ? QR_IGNORE : i == 0 ? QR_FINISH : i == 2 ? QR_SERVER_ERROR : QR_MUTE));
        CHECK(!s.tools_allowed && !s.call_count && !qr_farewell_start(&s, 5000));
        qr_dialog_t dialog;
        qr_dialog_wake(&dialog, 1);
        qr_dialog_settle(&dialog, &s, true, 6000);
        CHECK(s.followup.hold_uplink && !dialog.followup_deadline_us);
        CHECK(qr_farewell_finished(&s, 7000, false) == (i != 4));
        CHECK(qr_farewell_finished(&s, 7000, true) && qr_farewell_finished(&s, 8000010, false));
    }
    // Final-only tool output, then a streaming reply without audio.done.
    // A local stop, server cancellation or timeout must never resume listening.
    for (unsigned i = 0; i < 3; ++i) {
        begin();
        char final[192];
        snprintf(final, sizeof(final), ",\"output\":[{\"type\":\"function_call\",\"call_id\":\"final%u\","
                 "\"name\":\"end_conversation\",\"arguments\":\"{}\"}]", turn);
        CHECK(done("completed", final) == QR_SLEEP && qr_farewell_start(&s, 10));
        s.wait_for_speech = false;
        created(++turn);
        CHECK(receive("{\"type\":\"response.audio.delta\",\"response_id\":\"r%u\",\"delta\":\"AAA=\"}", turn) == QR_AUDIO);
        CHECK(!qr_farewell_finished(&s, 8000009, true) && qr_farewell_finished(&s, 8000010, false));
        if (!i) {
            CHECK(done("completed", "") == QR_FINISH);
            CHECK(!qr_farewell_finished(&s, 7000, false) && qr_farewell_finished(&s, 7000, true));
        } else {
            if (i == 1) CHECK(done("canceled", "") == QR_MUTE);
            else CHECK(qr_session_interrupt(&s));
            CHECK(qr_farewell_finished(&s, 7000, false));
        }
    }
    reconnect();
    CHECK(!s.farewell_deadline_us && !s.followup.hold_uplink);
}

#include "guard_cases.h"
#include "weather_cases.h"

int main(void)
{
    wake_and_idle();
    parser();
    host_volume("volume");
    CHECK(data_store_start() == DATA_OK && qr_profile_migrate() == QR_PROFILE_OK);
    CHECK(engine_init(&(engine_config_t){.safe_outputs = safe}));
    weather_upgrade();
    CHECK(!skill_registry_init(qr_builtins, sizeof(qr_builtins) / sizeof(qr_builtins[0])));
    qr_voice_init(&lane, &fault, &packets, now_us);
    qr_config_defaults(&cfg);
    strcpy(cfg.ws_url, "wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=" QR_DEFAULT_MODEL);
    qr_profile_t disk;
    CHECK(qr_profile_load(&disk) == QR_PROFILE_OK);
    disk.active = 1;
    strcpy(disk.people[0].memories[2], "fixture-keep");
    CHECK(qr_profile_save_when_idle(&disk) == QR_PROFILE_OK);
    qr_profile_session_active(true);
    qr_persona_open(&persona, &cfg);
    skills.snapshot = skill_registry_acquire();
    CHECK(persona.loaded && skills.snapshot);
    CHECK(qr_persona_prepare(&persona, &skills, &cfg, update, sizeof(update), false));
    CHECK(strstr(update, MEMORY) && strstr(update, VOLUME));
    guard_cases();
    weather_cases();
    indicator();
    durable();
    ordering();
    races();
    volume();
    farewell();
    conflicts();
    while (sent) cJSON_Delete(results[--sent]);
    qr_voice_cancel(&lane);
    skill_registry_release(skills.snapshot);
    weather_tombstone();
    qr_profile_session_active(false);
    engine_host_shutdown();
    printf("voice4: %u/%u checks PASS\n", checks, checks);
    return 0;
}

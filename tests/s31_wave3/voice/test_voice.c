// SPDX-License-Identifier: Apache-2.0
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "data_store.h"
#include "store_host.h"
#include "engine_internal.h"
#include "qr_light.h"
#include "qr_lua_defaults.h"
#include "qr_persona.h"
#include "qr_retry.h"
#include "qr_update.h"
#include "qr_voice_job.h"

static atomic_uint checks, lights, packets, clock_us;
static atomic_bool light_error;
static atomic_int fault;
static qr_voice_lane_t lane;
static qr_session_t session;
static qr_config_t cfg;
static char update[QR_UPDATE_CAP];
_Static_assert(QR_UPDATE_CAP == 24 * 1024 && QR_TOOLS_MAX_BYTES == 8192, "wire limits");
#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "voice3 line %d: %s\n", __LINE__, #x); exit(1); \
} ++checks; } while (0)

static void yield_cpu(void)
{
    struct timespec ts = {.tv_nsec = 1000000};
    nanosleep(&ts, NULL);
}

#include "../../s31_wave2/voice/mock_rmt.h"
#include "qr_light.c"

data_status_t data_test_cut(const char *stage) { (void)stage; return DATA_OK; }
static int64_t now_us(void) { return clock_us; }
qr_profile_result_t qr_profile_load(qr_profile_t *p)
{
    qr_profile_defaults(p);
    strcpy(p->soul, "voice3-persona");
    return QR_PROFILE_OK;
}
qr_profile_result_t qr_profile_save(qr_profile_t *p) { (void)p; return QR_PROFILE_ERROR; }

static qr_skill_set_t wake(void)
{
    qr_skill_set_t set = {.snapshot = skill_registry_acquire()};
    CHECK(set.snapshot);
    CHECK(qr_session_update_context(&set, update, sizeof(update), cfg.model, cfg.voice,
                                    cfg.vad_mode, NULL, NULL, NULL, false));
    CHECK(!strstr(update, "PRIVATE_BODY") && !strstr(update, "skill_broken"));
    return set;
}

static uint64_t apply(const skill_edit_t *edits, size_t count)
{
    uint64_t rev;
    const char *error = skill_registry_apply(edits, count, engine_epoch(), &rev);
    if (error) fprintf(stderr, "apply %s: %s\n", edits->name, error);
    CHECK(!error && rev);
    return rev;
}

static uint64_t create(const char *name, const char *source, const char *json)
{
    skill_edit_t pair[] = {
        {.kind = SKILL_SCRIPT, .name = name, .data = source, .size = strlen(source)},
        {.kind = SKILL_MANIFEST, .name = name, .data = json, .size = strlen(json)},
    };
    return apply(pair, 2);
}

static void remove_pair(const char *name, uint64_t script, uint64_t manifest)
{
    skill_edit_t pair[] = {
        {.kind = SKILL_SCRIPT, .name = name, .expected_rev = script, .deleting = true},
        {.kind = SKILL_MANIFEST, .name = name, .expected_rev = manifest, .deleting = true},
    };
    apply(pair, 2);
}

static void receive(const char *text, qr_action_t expected)
{
    qr_event_t event;
    qr_action_t action = qr_session_receive(&session, text, strlen(text), &event);
    if (action != expected) fprintf(stderr, "%s: got %d expected %d\n", text, action, expected);
    CHECK(action == expected);
    qr_event_free(&event);
}

static void reset(qr_skill_set_t set)
{
    qr_voice_cancel(&lane);
    qr_session_reset(&session);
    session.phase = QR_READY;
    session.skills = set;
    clock_us = 100;
    fault = NET_OK;
}

static void begin(qr_skill_set_t set)
{
    reset(set);
    receive("{\"type\":\"input_audio_buffer.speech_started\",\"item_id\":\"v\"}", QR_MUTE);
    receive("{\"type\":\"input_audio_buffer.speech_stopped\",\"item_id\":\"v\"}", QR_SPEECH_END);
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"r\"}}", QR_BEGIN);
}

static void stage(const char *id, const char *name, const char *args)
{
    char text[1024];
    cJSON string = {.type = cJSON_String | cJSON_IsReference, .valuestring = (char *)args};
    char *quoted = cJSON_PrintUnformatted(&string);
    CHECK(quoted);
    int n = snprintf(text, sizeof(text), "{\"type\":\"response.function_call_arguments.done\","
                     "\"response_id\":\"r\",\"call_id\":\"%s\",\"name\":\"%s\",\"arguments\":%s}",
                     id, name, quoted);
    cJSON_free(quoted);
    CHECK(n > 0 && (size_t)n < sizeof(text));
    receive(text, QR_IGNORE);
}

static void submit(void)
{
    receive("{\"type\":\"response.done\",\"response\":{\"id\":\"r\",\"status\":\"completed\"}}", QR_TOOLS);
    CHECK(qr_voice_submit(&lane, &session, qr_voice_epoch(), 1000) == QR_VOICE_PENDING);
    CHECK(session.voice_pending && !session.call_count && !session.tools_allowed);
}

static void idle(void)
{
    for (;;) {
        e_lock();
        bool done = !e_service.voice_job;
        e_unlock();
        if (done) return;
        yield_cpu();
    }
}

static void queue(void)
{
    idle();
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_PENDING && qr_voice_holds(&lane));
}

static cJSON *outputs[QR_CALL_LIMIT];
static unsigned sent, resumed;
#define FIELD(obj, name) cJSON_GetObjectItemCaseSensitive((obj), (name))
#define TEXT(obj, name) cJSON_GetStringValue(FIELD((obj), (name)))
static bool capture(void *ctx, const char *msg, size_t len)
{
    (void)ctx;
    CHECK(len == strlen(msg) && !strstr(msg, "PRIVATE_BODY"));
    cJSON *root = cJSON_Parse(msg);
    CHECK(root && TEXT(root, "type"));
    if (!strcmp(TEXT(root, "type"), "response.create")) {
        ++resumed;
    } else {
        cJSON *item = FIELD(root, "item");
        CHECK(!strcmp(TEXT(root, "type"), "conversation.item.create") &&
              !strcmp(TEXT(item, "type"), "function_call_output"));
        CHECK(sent < QR_CALL_LIMIT && !resumed);
        outputs[sent] = cJSON_Parse(TEXT(item, "output"));
        CHECK(outputs[sent] && cJSON_IsBool(FIELD(outputs[sent], "ok")));
        ++sent;
    }
    cJSON_Delete(root);
    return true;
}

static void transmit(unsigned count)
{
    while (sent) cJSON_Delete(outputs[--sent]);
    resumed = 0;
    CHECK(qr_voice_transmit(&lane, capture, NULL));
    CHECK(sent == count && resumed == 1);
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_RESUMED);
    CHECK(!session.followup.light_ok); // Never infer successful lighting from a skill.
}

static void result(unsigned index, const char *expected)
{
    cJSON *output = outputs[index];
    if (expected) {
        if (!cJSON_IsTrue(FIELD(output, "ok"))) fprintf(stderr, "error: %s\n", TEXT(output, "error"));
        CHECK(cJSON_IsTrue(FIELD(output, "ok")) && !strcmp(TEXT(output, "result"), expected));
    } else {
        CHECK(cJSON_IsFalse(FIELD(output, "ok")) && !FIELD(output, "result"));
    }
}

#define DEMO "demo_calc"
#define TOOL "skill_" DEMO
#define ARGS "{\"x\":41}"
static const char manifest[] =
    "{\"name\":\"" DEMO "\",\"description\":\"Add \\\"one\\\" \\\\ test\","
    "\"realtime\":{\"parameters\":{\"type\":\"object\",\"properties\":{"
    "\"x\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":99}},"
    "\"required\":[\"x\"],\"additionalProperties\":false}}}";
static const char source[] = "return tostring(args.x + 1) -- PRIVATE_BODY";
static const char replacement[] = "return tostring(args.x + 2)";

static void calculate(qr_skill_set_t set, const char *expected)
{
    begin(set);
    stage("calc", TOOL, ARGS);
    stage("calc", TOOL, ARGS);
    CHECK(session.call_count == 1 && session.calls[0].kind == QR_SKILL);
    submit();
    queue();
    transmit(1);
    result(0, expected);
}

static void generations(qr_skill_set_t initial)
{
    uint64_t first = create(DEMO, source, manifest);
    qr_skill_call_t old, newer;
    CHECK(!qr_skill_parse(&initial, TOOL, ARGS, &old));
    qr_skill_set_t a = wake();
    CHECK(qr_skill_parse(&a, TOOL, ARGS, &old));
    calculate(a, "42");
    uint64_t second = apply(&(skill_edit_t){
        .kind = SKILL_SCRIPT, .name = DEMO, .data = replacement,
        .size = sizeof(replacement) - 1, .expected_rev = first,
    }, 1);
    qr_skill_set_t b = wake();
    CHECK(qr_skill_parse(&b, TOOL, ARGS, &newer));
    CHECK(qr_skill_live(&old) && qr_skill_live(&newer) && !qr_skill_equal(&old, &newer));
    calculate(b, "43");
    // A reconnect must rebuild the original tool set, without reacquiring.
    CHECK(qr_session_update_context(&a, update, sizeof(update), cfg.model, cfg.voice,
                                    cfg.vad_mode, NULL, NULL, NULL, true));
    calculate(a, "42");
    begin(a);
    stage("late", TOOL, ARGS);
    stage("list", "list_skills", "{}");
    submit();
    queue();
    remove_pair(DEMO, second, first);
    CHECK(!qr_skill_live(&old) && !qr_skill_live(&newer));
    create(DEMO, source, manifest);
    CHECK(!qr_skill_live(&old) && !qr_skill_live(&newer));
    CHECK(!qr_skill_parse(&b, TOOL, ARGS, &newer));
    skill_registry_release(a.snapshot);
    skill_registry_release(b.snapshot);
    // At TX only the async job still pins A. A recreated name must not revive it.
    transmit(2);
    result(0, NULL);
    CHECK(!strcmp(TEXT(outputs[0], "error"), "skill_revoked"));
    CHECK(cJSON_GetArraySize(FIELD(outputs[1], "skills")) == 6);
    cJSON *item;
    cJSON_ArrayForEach(item, FIELD(outputs[1], "skills")) CHECK(strcmp(TEXT(item, "name"), TOOL));
}

#define LONG_NAME "abcdefghijklmnopqrstuvwxyz123456"
#define LONG_TOOL "skill_" LONG_NAME
static const char flags[] =
    "{\"name\":\"" LONG_NAME "\",\"description\":\"Check flags\","
    "\"realtime\":{\"parameters\":{\"type\":\"object\",\"properties\":{"
    "\"flag\":{\"type\":\"boolean\"},\"mode\":{\"type\":\"string\",\"enum\":[\"yes\",\"no\"]}},"
    "\"required\":[\"flag\",\"mode\"],\"additionalProperties\":false}}}";

static void parameters(void)
{
    create(LONG_NAME, "if args.flag then return args.mode end return 'false'", flags);
    qr_skill_set_t set = wake();
    CHECK(strlen(LONG_TOOL) == 38 && strstr(update, LONG_TOOL));
    calculate(set, "42");
    begin(set);
    stage("long", LONG_TOOL, "{\"mode\":\"yes\",\"flag\":true}");
    stage("bad", LONG_TOOL, "{\"mode\":\"other\",\"flag\":true}");
    stage("bool", LONG_TOOL, "{\"mode\":\"yes\",\"flag\":1}");
    stage("conflict", TOOL, ARGS);
    stage("conflict", TOOL, "{\"x\":42}");
    CHECK(session.calls[0].kind == QR_SKILL);
    CHECK(session.calls[1].kind == QR_REJECT && session.calls[2].kind == QR_REJECT &&
          session.calls[3].kind == QR_REJECT);
    submit();
    queue();
    transmit(4);
    result(0, "yes");
    for (unsigned i = 1; i < 4; ++i) result(i, NULL);
    const char *bad[] = {"{}", "[]", "{\"x\":-1}", "{\"x\":100}", "{\"x\":1e0}",
                         "{\"x\":1.1}", "{\"x\":true}", "{\"x\":\"41\"}", "{\"x\":null}",
                         "{\"x\":1,\"x\":1}", "{\"x\":1,\"y\":0}", "{\"x\":0}x"};
    qr_skill_call_t call;
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
        CHECK(!qr_skill_parse(&set, TOOL, bad[i], &call));
    CHECK(!qr_skill_parse(&set, "list_skills", ARGS, &call));
    CHECK(!qr_skill_parse(&set, "skill_broken", "{}", &call));
    char too_long[258];
    memset(too_long, ' ', 255);
    strcpy(too_long + 255, "{}");
    CHECK(!qr_skill_parse(&set, "list_skills", too_long, &call));
    CHECK(qr_skill_parse(&set, TOOL, ARGS, &call));
    call.values[0] = 100;
    char out[QR_RESULT_CAP];
    CHECK(!qr_skill_invoke(&call, NULL, out, sizeof(out)) && strstr(out, "invalid_call"));

    // An unpaired legacy VAD can converse but must never execute a script.
    reset(set);
    receive("{\"type\":\"input_audio_buffer.speech_started\"}", QR_MUTE);
    receive("{\"type\":\"input_audio_buffer.speech_stopped\"}", QR_SPEECH_END);
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"r\"}}", QR_BEGIN);
    stage("legacy", TOOL, ARGS);
    submit();
    queue();
    transmit(1);
    result(0, NULL);
    CHECK(!strcmp(TEXT(outputs[0], "error"), "fresh voice input required"));
    // A model's spoken continuation after a tool cannot grant itself another tool.
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"next\"}}", QR_BEGIN);
    receive("{\"type\":\"response.function_call_arguments.done\",\"response_id\":\"next\","
            "\"call_id\":\"recursive\",\"name\":\"list_skills\",\"arguments\":\"{}\"}", QR_IGNORE);
    CHECK(!session.tools_allowed && !session.skill_authorized && !session.call_count);
    receive("{\"type\":\"response.done\",\"response\":{\"id\":\"next\",\"status\":\"completed\","
            "\"output\":[{\"type\":\"function_call\",\"name\":\"list_skills\","
            "\"arguments\":\"{}\",\"call_id\":\"recursive\"}]}}", QR_FINISH);
    CHECK(!session.call_count && !session.voice_pending);

    // Wake audio, local playback and retracted input cannot grant a turn.
    reset(set);
    session.wake_response = true;
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"r\"}}", QR_BEGIN);
    stage("wake", TOOL, ARGS);
    receive("{\"type\":\"response.done\",\"response\":{\"id\":\"r\",\"status\":\"completed\"}}", QR_FINISH);
    CHECK(!session.call_count && !session.tools_allowed && !session.skill_authorized);
    reset(set);
    session.input_blocked = true;
    receive("{\"type\":\"input_audio_buffer.speech_started\",\"item_id\":\"local\"}", QR_IGNORE);
    receive("{\"type\":\"input_audio_buffer.speech_stopped\",\"item_id\":\"local\"}", QR_IGNORE);
    session.input_blocked = false;
    CHECK(!session.user_turn && !session.skill_authorized);
    receive("{\"type\":\"input_audio_buffer.speech_started\",\"item_id\":\"cut\"}", QR_MUTE);
    // The matching stop ends VAD timing even when the turn is withdrawn.
    receive("{\"type\":\"input_audio_buffer.speech_stopped\",\"item_id\":\"cut\","
            "\"reason\":\"retracted\"}", QR_SPEECH_END);
    CHECK(!session.speaking && !session.user_turn && !session.skill_authorized);
    receive("{\"type\":\"input_audio_buffer.committed\",\"item_id\":\"cut\"}", QR_IGNORE);
    CHECK(session.asr == QR_ASR_NONE);
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"r\"}}", QR_BEGIN);
    stage("withdrawn", TOOL, ARGS);
    CHECK(!session.tools_allowed && !session.skill_authorized && !session.call_count);
    receive("{\"type\":\"response.done\",\"response\":{\"id\":\"r\",\"status\":\"completed\"}}", QR_FINISH);
    CHECK(!session.call_count && !session.voice_pending);

    // A streamed call and its final representation share one identity.
    begin(set);
    stage("duplicate", TOOL, ARGS);
    receive("{\"type\":\"response.done\",\"response\":{\"id\":\"r\",\"status\":\"completed\","
            "\"output\":[{\"type\":\"function_call\",\"call_id\":\"duplicate\","
            "\"name\":\"" TOOL "\",\"arguments\":\"{\\\"x\\\":41}\"}]}}", QR_TOOLS);
    CHECK(session.call_count == 1 && session.calls[0].kind == QR_SKILL);
    // A staged call cannot borrow a different wake's authority or tool mask.
    session.skills.offered = 0;
    CHECK(qr_voice_submit(&lane, &session, qr_voice_epoch(), 1000) == QR_VOICE_PENDING);
    queue();
    transmit(1);
    result(0, NULL);

    begin(set);
    stage("clock", TOOL, ARGS);
    submit();
    queue();
    clock_us = 1000;
    unsigned before = sent;
    CHECK(qr_voice_transmit(&lane, capture, NULL) && before == sent);
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_STALE);
    begin(set);
    stage("kill", TOOL, ARGS);
    submit();
    queue();
    uint32_t epoch = engine_epoch();
    engine_kill_all();
    while (!engine_quiescent()) yield_cpu();
    CHECK(engine_arm() && engine_epoch() != epoch);
    CHECK(qr_voice_transmit(&lane, capture, NULL) && before == sent);
    CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_STALE);
    skill_registry_release(set.snapshot);
}

// Compare the complete wire array, including brackets, fixed tools, separators
// and every escape, against the serial worker's actual list_skills reply.
static size_t catalog(qr_skill_set_t set)
{
    cJSON *root = cJSON_Parse(update);
    cJSON *tools = FIELD(FIELD(root, "session"), "tools");
    CHECK(cJSON_IsArray(tools));
    int count = cJSON_GetArraySize(tools);
    CHECK(count >= 3 && count <= 16 - 2); // Two reserved system slots are vacant.
    char *json = cJSON_PrintUnformatted(tools);
    const char *raw = strstr(update, "\"tools\":[");
    CHECK(raw && json);
    raw += strlen("\"tools\":");
    size_t size = strlen(raw) - 2;
    CHECK(size == strlen(json) && !memcmp(raw, json, size) && size <= 8192);
    CHECK(strstr(json, "\"end_conversation\"") && strstr(json, "\"set_light\"") &&
          strstr(json, "\"list_skills\"") && !strstr(json, "PRIVATE_BODY"));
    begin(set);
    stage("list", "list_skills", "{}");
    submit();
    queue();
    transmit(1);
    cJSON *list = FIELD(outputs[0], "skills");
    CHECK(cJSON_IsTrue(FIELD(outputs[0], "ok")) && cJSON_GetArraySize(list) == count - 3);
    for (int i = 3; i < count; ++i) {
        cJSON *function = FIELD(cJSON_GetArrayItem(tools, i), "function");
        cJSON *item = cJSON_GetArrayItem(list, i - 3);
        CHECK(!strcmp(TEXT(function, "name"), TEXT(item, "name")));
        CHECK(!strcmp(TEXT(function, "description"), TEXT(item, "description")));
        CHECK(cJSON_GetArraySize(item) == 2 && cJSON_IsObject(FIELD(function, "parameters")));
    }
    cJSON_free(json);
    cJSON_Delete(root);
    return size;
}

static void persona(void)
{
    qr_skill_set_t set = wake();
    CHECK(catalog(set) > 3000);
    uint16_t all = set.offered;
    qr_persona_t p;
    qr_persona_open(&p, &cfg);
    CHECK(p.loaded && qr_persona_prepare(&p, &set, &cfg, update, sizeof(update), false));
    size_t cap = strlen(update) + 1;
    strcpy(p.prior.user, "prior-question");
    strcpy(p.prior.reply, "prior-answer");
    CHECK(qr_persona_prepare(&p, &set, &cfg, update, sizeof(update), false));
    CHECK(strstr(update, "prior-question") && strstr(update, "prior-answer"));
    CHECK(qr_persona_prepare(&p, &set, &cfg, update, cap, false));
    CHECK(strlen(update) + 1 == cap && !strstr(update, "prior-question") && p.loaded &&
          strstr(update, "voice3-persona") && set.offered == all);
    CHECK(qr_persona_prepare(&p, &set, &cfg, update, cap - 1, false));
    CHECK(strlen(update) < cap - 1 && !strstr(update, "prior-question") && set.offered != all);
    CHECK(!strstr(update, LONG_TOOL));
    qr_skill_call_t call;
    CHECK(!qr_skill_parse(&set, LONG_TOOL, "{\"mode\":\"yes\",\"flag\":true}", &call));
    catalog(set);
    CHECK(qr_persona_close(&p) == QR_PROFILE_OK);
    skill_registry_release(set.snapshot);
    set = (qr_skill_set_t){0};
    CHECK(qr_session_update_context(&set, update, sizeof(update), cfg.model, cfg.voice,
                                    cfg.vad_mode, NULL, NULL, NULL, false));
    CHECK(!set.offered && catalog(set) > 0);
    CHECK(qr_prefetch_update(update, sizeof(update), cfg.model, cfg.voice));
    CHECK(!strstr(update, "\"tools\""));
}

static void escaped(char *dst, size_t bytes)
{
    CHECK(bytes && bytes <= 480);
    while (bytes > 1) {
        *dst++ = '\\';
        *dst++ = (bytes & 2) ? '\\' : '"';
        bytes -= 2;
    }
    if (bytes) *dst++ = 'x';
    *dst = 0;
}

// Select a precise encoded function length without padding the wire with
// insignificant whitespace. Most bytes here are escaped quotes/backslashes.
static void sized(const char *name, size_t length, bool fresh)
{
    static const char fmt[] = "{\"name\":\"%s\",\"description\":\"%s\","
        "\"realtime\":{\"parameters\":{\"type\":\"object\",\"properties\":{"
        "\"q\":{\"type\":\"boolean\",\"description\":\"%s\"}},"
        "\"required\":[],\"additionalProperties\":false}}}";
    char json[SKILL_MANIFEST_MAX_BYTES + 1], a[481], b[481];
    int n = snprintf(json, sizeof(json), fmt, name, "a", "b");
    skill_manifest_t m;
    CHECK(n > 0 && skill_manifest_parse(name, json, n, false, &m));
    size_t pad = length + 2 - skill_manifest_tool_json(&m, NULL, 0);
    escaped(a, pad / 2);
    escaped(b, pad - pad / 2);
    n = snprintf(json, sizeof(json), fmt, name, a, b);
    CHECK(n > 0 && (size_t)n < sizeof(json) && skill_manifest_parse(name, json, n, false, &m));
    CHECK(skill_manifest_tool_json(&m, NULL, 0) == length);
    if (fresh) {
        create(name, "return 'PRIVATE_BODY'", json);
    } else {
        skill_entry_t info;
        CHECK(!skill_registry_read(SKILL_MANIFEST, name, 0, NULL, 0, &info));
        apply(&(skill_edit_t){.kind = SKILL_MANIFEST, .name = name, .expected_rev = info.rev,
                              .data = json, .size = (size_t)n}, 1);
    }
}

static void budget(size_t factory, size_t status_bytes)
{
    sized("device_status", 700, false);
    size_t room = QR_TOOLS_MAX_BYTES - (factory - status_bytes + 700);
    size_t width = room / 5 - 1;
    sized(DEMO, width, false);
    sized(LONG_NAME, width, false);
    sized("third", width, true);
    sized("fourth", width, true);
    size_t tail = room - 4 * (width + 1) - 1;
    sized("tail", tail, true);
    qr_skill_set_t set = wake();
    CHECK(skill_snapshot_count(set.snapshot) == 11 && set.offered == 0x7ff);
    CHECK(catalog(set) == QR_TOOLS_MAX_BYTES);
    size_t full = strlen(update) + 1;
    skill_registry_release(set.snapshot);
    sized("tail", tail + 1, false);
    set = wake();
    CHECK(set.offered == 0x3ff && !strstr(update, "skill_tail"));
    CHECK(catalog(set) == QR_TOOLS_MAX_BYTES - tail - 1);
    qr_skill_call_t call;
    CHECK(!qr_skill_parse(&set, "skill_tail", "{}", &call));
    skill_registry_release(set.snapshot);
    sized("tail", tail - 100, false);
    set = wake();
    // Insufficient envelope space for fourth; a later, smaller tool still fits.
    size_t cap = full - tail - 2;
    CHECK(qr_session_update_context(&set, update, cap, cfg.model, cfg.voice,
                                    cfg.vad_mode, NULL, NULL, NULL, false));
    CHECK(strlen(update) < cap && !strstr(update, "skill_fourth") && strstr(update, "skill_tail"));
    CHECK(!qr_skill_parse(&set, "skill_fourth", "{}", &call));
    CHECK(qr_skill_parse(&set, "skill_tail", "{}", &call));
    catalog(set);
    skill_registry_release(set.snapshot);
}

static void light_race(int pause, uint64_t rev)
{
    qr_skill_set_t set = wake();
    begin(set);
    stage("scene", "skill_light_scene", "{\"scene\":\"reading\"}");
    CHECK(session.calls[0].kind == QR_SKILL);
    unsigned before = lights, black = black_frames;
    pause_rmt = pause;
    submit();
    while (!inside_rmt) yield_cpu();
    remove_pair("light_scene", rev, rev);
    skill_registry_release(set.snapshot);
    if (pause == TRANSMIT) {
        // Retire RX while a cancelled worker still holds the old snapshot.
        // A fresh wake must be able to submit immediately, even on a busy VM.
        qr_voice_cancel(&lane);
        qr_skill_set_t fresh = wake();
        CHECK(!strstr(update, "skill_light_scene"));
        begin(fresh);
        stage("busy", "list_skills", "{}");
        submit();
        CHECK(qr_voice_poll(&lane, &session, 0) == QR_VOICE_PENDING && qr_voice_holds(&lane));
        transmit(1);
        result(0, NULL);
        CHECK(!strcmp(TEXT(outputs[0], "error"), "voice_busy"));
        skill_registry_release(fresh.snapshot);
    }
    pause_rmt = NO_PAUSE;
    idle();
    CHECK(!lit && !needs_off);
    if (pause == ENABLE) {
        CHECK(lights == before && black_frames == black);
        queue();
        transmit(1);
        result(0, NULL);
        CHECK(!strcmp(TEXT(outputs[0], "error"), "skill_revoked"));
    } else {
        CHECK(lights == before + 1 && black_frames == black + 1);
    }
}

int main(void)
{
    host_volume("volume");
    CHECK(data_store_start() == DATA_OK);
    CHECK(engine_init(&(engine_config_t){.safe_outputs = qr_light_safe_off}));
    CHECK(!skill_registry_init(qr_builtins, sizeof(qr_builtins) / sizeof(qr_builtins[0])));
    qr_voice_init(&lane, &fault, &packets, now_us);
    qr_config_defaults(&cfg);
    strcpy(cfg.ws_url, "wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=" QR_DEFAULT_MODEL);
    qr_session_reset(&session);
    qr_skill_set_t initial = wake();
    CHECK(skill_snapshot_count(initial.snapshot) == 6 && initial.offered == 63);
    size_t factory = catalog(initial), status_bytes = 0;
    for (size_t i = 0; i < skill_snapshot_count(initial.snapshot); ++i) {
        const skill_manifest_t *m = skill_snapshot_at(initial.snapshot, i)->manifest;
        if (!strcmp(m->name, "device_status")) status_bytes = skill_manifest_tool_json(m, NULL, 0);
    }
    CHECK(status_bytes);
    generations(initial);
    skill_registry_release(initial.snapshot);
    parameters();
    persona();
    budget(factory, status_bytes);
    light_race(ENABLE, 1);
    const skill_builtin_t *scene = NULL;
    for (size_t i = 0; i < sizeof(qr_builtins) / sizeof(qr_builtins[0]); ++i) {
        if (!strcmp(qr_builtins[i].name, "light_scene")) scene = &qr_builtins[i];
    }
    CHECK(scene);
    light_race(TRANSMIT, create(scene->name, scene->source, scene->manifest));
    while (sent) cJSON_Delete(outputs[--sent]);
    qr_voice_cancel(&lane);
    engine_host_shutdown();
    CHECK(!atomic_load(&lane.active) && !atomic_load(&lane.tx));
    printf("voice3: %u/%u checks PASS\n", checks, checks);
    return 0;
}

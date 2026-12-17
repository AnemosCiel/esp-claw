// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "qr_config.h"
#include "qr_protocol.h"

#define CHECK(expr) do { ++checks; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(EXIT_FAILURE); \
} } while (0)
#define GET cJSON_GetObjectItemCaseSensitive

static unsigned checks, lights, replies, resumes;
static qr_session_t session;
static char scratch[QR_UPDATE_CAP];
static cJSON *output;
static bool light_error, send_error;
static const char scene[] = "{\"scene\":\"reading\",\"brightness\":50}";

qr_profile_result_t qr_profile_load(qr_profile_t *p) { (void)p; return QR_PROFILE_ERROR; }
qr_profile_result_t qr_profile_save(qr_profile_t *p) { (void)p; return QR_PROFILE_ERROR; }

static bool light(uint8_t red, uint8_t green, uint8_t blue)
{
    ++lights;
    CHECK(red == 32 && green == 24 && blue == 15);
    return !light_error;
}

static bool capture(void *ctx, const char *text, size_t length)
{
    CHECK(length == strlen(text));
    if (!strcmp(text, "{\"type\":\"response.create\"}")) {
        ++resumes;
        return true;
    }
    ++replies;
    cJSON *message = cJSON_ParseWithOpts(text, NULL, true);
    cJSON *item = GET(message, "item");
    CHECK(cJSON_IsString(GET(item, "call_id")) && !strcmp(GET(item, "call_id")->valuestring, ctx));
    CHECK(cJSON_IsString(GET(item, "output")));
    cJSON_Delete(output);
    output = cJSON_ParseWithOpts(GET(item, "output")->valuestring, NULL, true);
    CHECK(cJSON_IsObject(output) && cJSON_IsBool(GET(output, "ok")));
    cJSON_Delete(message);
    return !send_error;
}

static void receive(const char *json, qr_action_t expected)
{
    qr_event_t event;
    CHECK(qr_session_receive(&session, json, strlen(json), &event) == expected);
    qr_event_free(&event);
}

static void begin(const char *id, bool asr)
{
    char json[256];
    snprintf(json, sizeof(json), "{\"type\":\"input_audio_buffer.speech_started\",\"item_id\":\"%s\"}", id);
    receive(json, QR_MUTE);
    snprintf(json, sizeof(json), "{\"type\":\"input_audio_buffer.speech_stopped\",\"item_id\":\"%s\"}", id);
    receive(json, QR_SPEECH_END);
    if (asr) {
        snprintf(json, sizeof(json), "{\"type\":\"input_audio_buffer.committed\",\"item_id\":\"%s\"}", id);
        receive(json, QR_IGNORE);
        snprintf(json, sizeof(json), "{\"type\":\"conversation.item.input_audio_transcription.completed\","
                 "\"item_id\":\"%s\",\"transcript\":\"请帮我调一下\"}", id);
        receive(json, QR_USER_TEXT);
    }
    snprintf(json, sizeof(json), "{\"type\":\"response.created\",\"response\":{\"id\":\"r%u\"}}", checks);
    receive(json, QR_BEGIN);
}

static void stage(const char *id, const char *name, const char *args)
{
    char json[1024];
    cJSON *value = cJSON_CreateStringReference(args);
    char *encoded = cJSON_PrintUnformatted(value);
    CHECK(encoded);
    snprintf(json, sizeof(json), "{\"type\":\"response.function_call_arguments.done\","
             "\"response_id\":\"%s\",\"call_id\":\"%s\",\"name\":\"%s\",\"arguments\":%s}",
             session.response_id, id, name, encoded);
    cJSON_free(encoded);
    cJSON_Delete(value);
    receive(json, QR_IGNORE);
}

static void finish(qr_action_t expected)
{
    char json[256];
    snprintf(json, sizeof(json), "{\"type\":\"response.done\",\"response\":{\"id\":\"%s\","
             "\"status\":\"completed\"}}", session.response_id);
    receive(json, expected);
}

static void dispatch(const char *id, bool success)
{
    unsigned before = replies;
    CHECK(qr_dispatch_tools(&session, light, capture, (void *)id));
    CHECK(!qr_dispatch_tools(&session, light, capture, (void *)id));
    CHECK(replies == before + 1 && resumes == replies && !session.followup.light_ok);
    CHECK(!!cJSON_IsTrue(GET(output, "ok")) == success);
    if (!success) CHECK(cJSON_IsString(GET(output, "error")));
}

static void execute(const char *id, bool success)
{
    finish(QR_TOOLS);
    dispatch(id, success);
}

static const char *unique_description(const cJSON *items, const char *name, bool tools)
{
    const cJSON *item;
    const char *description = NULL;
    cJSON_ArrayForEach(item, items) {
        const cJSON *entry = tools ? GET(item, "function") : item;
        const char *key = cJSON_GetStringValue(GET(entry, "name"));
        if (key && !strcmp(key, name)) {
            CHECK(!description);
            description = cJSON_GetStringValue(GET(entry, "description"));
            CHECK(description && *description);
        }
    }
    CHECK(description);
    return description;
}

static void check_tools(const cJSON *catalog)
{
    CHECK(qr_session_update(scratch, sizeof(scratch), QR_DEFAULT_MODEL, "Tina", "server_vad", NULL));
    cJSON *update = cJSON_ParseWithOpts(scratch, NULL, true);
    cJSON *tools = GET(GET(update, "session"), "tools");
    const char *names[] = {"set_light", "end_conversation", "list_skills", "skill_light_scene",
                           "skill_device_status", "skill_local_time"};
    CHECK(cJSON_IsArray(catalog) && cJSON_IsArray(tools));
    // Only set_light, end_conversation and list_skills live outside the catalog.
    CHECK(cJSON_GetArraySize(tools) == cJSON_GetArraySize(catalog) + 3);
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        unique_description(tools, names[i], true);
    }
    const cJSON *skill;
    cJSON_ArrayForEach(skill, catalog) {
        const char *name = cJSON_GetStringValue(GET(skill, "name"));
        CHECK(name && !strncmp(name, "skill_", 6) && name[6]);
        CHECK(!strcmp(unique_description(tools, name, true), unique_description(catalog, name, false)));
    }
    cJSON_Delete(update);
}

int main(void)
{
    qr_session_reset(&session);
    session.phase = QR_READY;
    session.tool_scratch = scratch;
    session.wake_response = true;
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"wake\"}}", QR_BEGIN);
    stage("wake", "skill_light_scene", scene);
    finish(QR_FINISH);
    CHECK(!session.call_count && !lights);

    begin("ask", false);
    stage("list", "list_skills", "{}");
    execute("list", true);
    check_tools(GET(output, "skills"));
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"follow\"}}", QR_BEGIN);
    stage("follow", "skill_light_scene", scene);
    finish(QR_FINISH);
    CHECK(!session.call_count && !lights);

    begin("read", true);
    stage("lamp", "skill_light_scene", scene);
    stage("lamp", "skill_light_scene", "{\"brightness\":50,\"scene\":\"reading\"}");
    CHECK(!qr_dispatch_tools(&session, light, capture, NULL) && !lights);
    execute("lamp", true);
    CHECK(lights == 1 && cJSON_IsString(GET(output, "result")) && strstr(GET(output, "result")->valuestring, "50%"));

    receive("{\"type\":\"input_audio_buffer.speech_started\",\"item_id\":\"read\"}", QR_IGNORE);
    receive("{\"type\":\"input_audio_buffer.speech_stopped\",\"item_id\":\"read\"}", QR_IGNORE);
    CHECK(session.awaiting_reply && !session.user_turn);
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"repeat\"}}", QR_BEGIN);
    stage("repeat", "skill_light_scene", scene);
    finish(QR_FINISH);
    CHECK(!session.call_count && lights == 1);
    receive("{\"type\":\"input_audio_buffer.speech_started\"}", QR_MUTE);
    receive("{\"type\":\"input_audio_buffer.speech_stopped\"}", QR_SPEECH_END);
    receive("{\"type\":\"response.created\",\"response\":{\"id\":\"legacy\"}}", QR_BEGIN);
    stage("legacy", "skill_light_scene", scene);
    execute("legacy", false);
    CHECK(!strcmp(GET(output, "error")->valuestring, "fresh voice input required"));
    begin("another", false);
    stage("lamp", "skill_light_scene", scene);
    execute("lamp", false);
    begin("conflict", false);
    stage("conflict", "skill_light_scene", scene);
    stage("conflict", "skill_light_scene", "{\"scene\":\"night\"}");
    execute("conflict", false);
    begin("bad", false);
    stage("bad", "skill_light_scene", "{\"scene\":\"reading\",\"brightness\":101}");
    execute("bad", false);
    begin("code", false);
    stage("code", "skill_device_status", "{\"script\":\"return 1\"}");
    execute("code", false);
    begin("stop", false);
    stage("skip", "skill_light_scene", scene);
    stage("stop", "end_conversation", "{}");
    finish(QR_SLEEP);
    CHECK(!qr_dispatch_tools(&session, light, capture, NULL));
    begin("tail", false);
    stage("cancel", "skill_light_scene", scene);
    finish(QR_TOOLS);
    qr_session_interrupt(&session);
    CHECK(!qr_dispatch_tools(&session, light, capture, NULL) && lights == 1);

    begin("status", false);
    char done[384];
    snprintf(done, sizeof(done), "{\"type\":\"response.done\",\"response\":{\"id\":\"%s\","
             "\"status\":\"completed\",\"output\":[{\"type\":\"function_call\",\"call_id\":\"status\","
             "\"name\":\"skill_device_status\",\"arguments\":\"{}\"}]}}", session.response_id);
    receive(done, QR_TOOLS);
    dispatch("status", true);
    CHECK(cJSON_IsString(GET(output, "result")) && strstr(GET(output, "result")->valuestring, "PSRAM"));
    begin("time", false);
    stage("time", "skill_local_time", "{}");
    execute("time", true);
    CHECK(cJSON_IsString(GET(output, "result")) && strstr(GET(output, "result")->valuestring, "北京时间"));
    light_error = true;
    begin("fail", false);
    stage("fail", "skill_light_scene", scene);
    execute("fail", false);
    CHECK(lights == 2);
    light_error = false;
    send_error = true;
    begin("offline", false);
    stage("offline", "skill_light_scene", scene);
    finish(QR_TOOLS);
    CHECK(!qr_dispatch_tools(&session, light, capture, "offline"));
    CHECK(!qr_dispatch_tools(&session, light, capture, "offline") && lights == 3 && replies == resumes + 1);
    memset(session.speech_history, 0xff, sizeof(session.speech_history));
    begin("unseen", false);
    CHECK(!session.tools_allowed && !session.skill_authorized);
    stage("ambiguous", "skill_light_scene", scene);
    finish(QR_FINISH);
    CHECK(!session.call_count && lights == 3);
    cJSON_Delete(output);
    printf("skills: %u/%u checks PASS\n", checks, checks);
    return 0;
}

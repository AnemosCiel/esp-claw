// SPDX-License-Identifier: Apache-2.0
// Only the audio worker's final RAM write is stubbed. Commands use the real
// registry, isolated Lua VM, voice worker and function_call_output path.
#include "qr_wake_guard.h"

#define GUARD "skill_wake_guard"
#define GUARD_SCRIPT "return device.wake_guard('strict', 123)"
static atomic_uint guard_writes;
static atomic_int guard_minutes;

int qr_wake_guard_set(bool strict, int minutes)
{
    int applied = qr_guard_minutes(strict, minutes);
    guard_minutes = applied;
    ++guard_writes;
    return applied;
}

static void guard_schema(const cJSON *fn)
{
    cJSON *p = FIELD(fn, "parameters"), *props = FIELD(p, "properties");
    cJSON *required = FIELD(p, "required"), *minutes = FIELD(props, "minutes");
    CHECK(cJSON_IsFalse(FIELD(p, "additionalProperties")) && cJSON_GetArraySize(props) == 3);
    CHECK(cJSON_GetArraySize(required) == 1 && !strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(required, 0)), "mode"));
    CHECK(cJSON_GetArraySize(FIELD(FIELD(props, "mode"), "enum")) == 2);
    CHECK(cJSON_GetArraySize(FIELD(FIELD(props, "reason"), "enum")) == 4);
    CHECK(!strcmp(TEXT(minutes, "type"), "integer") &&
          cJSON_GetNumberValue(FIELD(minutes, "minimum")) == 5 &&
          cJSON_GetNumberValue(FIELD(minutes, "maximum")) == 480);
}

static void guard_reply(void)
{
    begin();
    stage(turn, GUARD, "{\"mode\":\"strict\"}");
    execute(1, true);
    CHECK(s.awaiting_reply && s.followup.guard_end);
    created(++turn);
    CHECK(!s.tools_allowed && s.followup.guard_end && !s.grant.authorized);
}

static void guard_continuations(void)
{
    begin();
    stage(turn, GUARD, "{\"mode\":\"normal\"}");
    execute(1, true);
    CHECK(s.awaiting_reply && !s.followup.guard_end);
    created(++turn);
    stage(turn, "end_conversation", "{}");
    CHECK(done("completed", "") == QR_FINISH && !s.call_count);

    guard_reply();
    stage(turn, "end_conversation", "{}");
    CHECK(done("completed", "") == QR_SLEEP && !s.followup.guard_end);
    CHECK(qr_farewell_start(&s, 10) && !qr_farewell_start(&s, 20));

    guard_reply();
    CHECK(receive("{\"type\":\"response.audio.delta\",\"response_id\":\"r%u\",\"delta\":\"AAA=\"}",
                  turn) == QR_AUDIO);
    stage(turn, VOLUME, "{\"level\":7}");
    CHECK(done("completed", ",\"output\":[{\"type\":\"function_call\",\"call_id\":\"endAck\","
               "\"name\":\"end_conversation\",\"arguments\":\"{}\"}]") == QR_SLEEP);
    CHECK(!s.followup.guard_end && !s.call_count && !s.sealed_count && !qr_farewell_start(&s, 10));

    guard_reply();
    unsigned before = guard_writes;
    stage(turn, GUARD, "{\"mode\":\"normal\"}");
    stage(turn + 10000, VOLUME, "{\"level\":7}");
    CHECK(done("completed", "") == QR_FINISH && !s.tools_allowed && !s.call_count && !s.sealed_count);
    CHECK(guard_writes == before && !s.followup.guard_end && !s.turn_completed);
    created(++turn);
    stage(turn, "end_conversation", "{}");
    CHECK(done("completed", "") == QR_FINISH && !s.followup.guard_end);

    guard_reply();
    CHECK(done("completed", "") == QR_FINISH && !s.followup.guard_end && s.followup.tool_reply);
    guard_reply();
    stage(turn, "end_conversation", "{}");
    CHECK(done("cancelled", "") == QR_MUTE && !s.followup.guard_end && !s.call_count);
    guard_reply();
    qr_session_interrupt(&s);
    CHECK(!s.followup.guard_end && !s.tools_allowed);
    guard_reply();
    CHECK(input("speech_started", ++turn) == QR_BARGE && !s.followup.guard_end);
    begin();
    stage(turn, GUARD, "{\"mode\":\"strict\"}");
    stage(turn + 10000, "end_conversation", "{}");
    before = guard_writes;
    CHECK(done("completed", "") == QR_SLEEP && !s.followup.guard_end && guard_writes == before);
}

static void guard_cases(void)
{
    const char *invalid[] = {
        "{}", "{\"mode\":\"STRICT\"}", "{\"mode\":\"strict\",\"reason\":\"other\"}",
        "{\"mode\":\"normal\",\"extra\":true}", "{\"mode\":\"strict\",\"minutes\":4}",
        "{\"mode\":\"strict\",\"minutes\":481}", "{\"mode\":\"strict\",\"minutes\":10.5}",
        "{\"mode\":\"strict\",\"minutes\":\"60\"}", "{\"mode\":\"strict\",\"mode\":\"normal\"}"
    };
    qr_skill_call_t call;
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        CHECK(!qr_skill_parse(&skills, GUARD, invalid[i], &call));

    static const struct { const char *args; int minutes; } cases[] = {
        {"{\"mode\":\"strict\",\"reason\":\"media\"}", 120},
        {"{\"mode\":\"strict\",\"reason\":\"call\"}", 30},
        {"{\"mode\":\"strict\",\"reason\":\"false_wake\"}", 45},
        {"{\"mode\":\"strict\",\"reason\":\"manual\"}", 60},
        {"{\"mode\":\"strict\"}", 60},
        {"{\"mode\":\"strict\",\"reason\":\"media\",\"minutes\":30}", 30},
        {"{\"mode\":\"strict\",\"minutes\":5}", 5},
        {"{\"mode\":\"strict\",\"minutes\":480}", 480},
        {"{\"mode\":\"normal\",\"minutes\":480}", 0}
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        begin();
        stage(turn, GUARD, cases[i].args);
        execute(1, true);
        CHECK(guard_writes == i + 1 && guard_minutes == cases[i].minutes);
        const char *result = TEXT(results[0], "result");
        CHECK(result);
        if (cases[i].minutes) {
            char duration[32];
            snprintf(duration, sizeof(duration), "%d分钟", cases[i].minutes);
            CHECK(strstr(result, duration) && strstr(result, "连喊两声 Sophia"));
        } else {
            CHECK(strstr(result, "恢复正常单次唤醒"));
        }
    }
    guard_continuations();
    unsigned before = guard_writes;
    // An uploaded fleet script gets only the public denial, even with the factory name.
    CHECK(!engine_fleet_start(0, 1, "wake_guard", GUARD_SCRIPT, strlen(GUARD_SCRIPT)));
    engine_lane_status_t st = {0};
    for (unsigned i = 0; i < 2000; ++i) {
        if (!engine_fleet_status(0, &st) || st.state == ENGINE_FAILED) break;
        yield_cpu();
    }
    CHECK(st.state == ENGINE_FAILED && st.error && !strcmp(st.error, "wake_guard_denied"));
    skill_entry_t script;
    CHECK(!skill_registry_read(SKILL_SCRIPT, "wake_guard", 0, NULL, 0, &script));
    skill_edit_t swap = {.kind = SKILL_SCRIPT, .name = "wake_guard", .expected_rev = script.rev,
                         .data = GUARD_SCRIPT, .size = strlen(GUARD_SCRIPT)};
    uint64_t rev;
    const char *error = skill_registry_apply(&swap, 1, engine_epoch(), &rev);
    CHECK(error && !strcmp(error, "invalid_manifest"));
    const char *forged[] = {
        "{\"name\":\"wake_guard\",\"description\":\"x\",\"realtime\":{",
        "{\"name\":\"wake_guard\",\"description\":\"x\",\"libs\":[\"test\"],\"realtime\":{\"allow_wake_guard\":true,",
        "{\"name\":\"other\",\"description\":\"x\",\"realtime\":{\"allow_wake_guard\":true,"
    };
    for (unsigned i = 0; i < sizeof(forged) / sizeof(*forged); ++i) {
        char json[512];
        snprintf(json, sizeof(json), "%s\"parameters\":{\"type\":\"object\",\"properties\":{},"
                 "\"required\":[],\"additionalProperties\":false}}}", forged[i]);
        skill_manifest_t parsed;
        CHECK(!skill_manifest_parse(i == 2 ? "other" : "wake_guard", json, strlen(json), true, &parsed));
        CHECK(!parsed.allow_wake_guard);
    }
    CHECK(guard_writes == before);
}

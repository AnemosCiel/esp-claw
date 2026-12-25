// SPDX-License-Identifier: Apache-2.0
// Only the outbound query is stubbed. The DATA owner, registry, voice lane,
// Lua runtime, manifest projection and transmitted tool result are production.
#include "data_catalog.h"
#include "qr_script_store.h"
#include "qr_weather.h"

#define WEATHER "skill_local_weather"
#define WEATHER_FILE "scripts/local_weather.lua"
#define WEATHER_META "skills/local_weather.json"
static const char scripts_root[] = "volume/scripts";
static const char *query_error;
static int condition;
static atomic_uint queries;
static atomic_bool block_query, query_started, query_stopped;

const char *qr_weather_query(const char *city, const char *fallback,
                             bool (*current)(void *), void *ctx, qr_weather_result_t *out)
{
    ++queries;
    query_started = true;
    while (block_query && current(ctx)) yield_cpu();
    if (!current(ctx)) {
        query_stopped = true;
        return "cancelled";
    }
    if (query_error) return query_error;
    *out = (qr_weather_result_t){
        .source = *city ? "voice" : *fallback ? "default" : "ip",
        .temperature = -5, .apparent = -12, .humidity = 66, .wind = 20, .code = condition,
        .days = {{.low = -15, .high = 1, .code = 73}, {.low = -8, .high = 3, .code = 99}}
    };
    strcpy(out->city, *city ? city : *fallback ? fallback : "重庆");
    return NULL;
}

static void weather_upgrade(void)
{
    data_catalog_entry_t before, after;
    CHECK(data_mark(DATA_SEED_DONE) == DATA_OK);
    CHECK(data_catalog_read(WEATHER_FILE, 0, NULL, 0, &before) == DATA_NOT_FOUND);
    CHECK(data_catalog_read("scripts/wake_guard.lua", 0, NULL, 0, &before) == DATA_NOT_FOUND);
    CHECK(!qr_script_seed(scripts_root));
    CHECK(data_catalog_read("scripts/wake_guard.lua", 0, NULL, 0, &before) == DATA_OK);
    CHECK(data_catalog_read("skills/wake_guard.json", 0, NULL, 0, &after) == DATA_OK);
    CHECK(data_catalog_read(WEATHER_FILE, 0, NULL, 0, &before) == DATA_OK);
    CHECK(!qr_script_seed(scripts_root));
    CHECK(data_catalog_read(WEATHER_FILE, 0, NULL, 0, &after) == DATA_OK && before.rev == after.rev);
    CHECK(data_catalog_read(WEATHER_META, 0, NULL, 0, &after) == DATA_OK);
}

static void weather_tombstone(void)
{
    skill_entry_t script, meta;
    CHECK(!skill_registry_read(SKILL_SCRIPT, "local_weather", 0, NULL, 0, &script));
    CHECK(!skill_registry_read(SKILL_MANIFEST, "local_weather", 0, NULL, 0, &meta));
    skill_edit_t pair[] = {
        {.kind = SKILL_SCRIPT, .name = "local_weather", .expected_rev = script.rev, .deleting = true},
        {.kind = SKILL_MANIFEST, .name = "local_weather", .expected_rev = meta.rev, .deleting = true}
    };
    uint64_t rev;
    CHECK(!skill_registry_apply(pair, 2, engine_epoch(), &rev));
    CHECK(!qr_script_seed(scripts_root));
    data_catalog_entry_t info;
    CHECK(data_catalog_read(WEATHER_FILE, 0, NULL, 0, &info) == DATA_NOT_FOUND);
    CHECK(data_catalog_read(WEATHER_META, 0, NULL, 0, &info) == DATA_NOT_FOUND);
}

static const char *weather_result(const char *args)
{
    begin();
    stage(turn, WEATHER, args);
    execute(1, true);
    CHECK(TEXT(results[0], "result"));
    return TEXT(results[0], "result");
}

static void weather_pending(void)
{
    begin();
    stage(turn, WEATHER, "{}");
    CHECK(done("completed", "") == QR_TOOLS);
    query_started = false;
    block_query = true;
    submit();
    for (unsigned i = 0; i < 2000 && !query_started; ++i) yield_cpu();
    CHECK(query_started);
}

static const char *create_user(unsigned index)
{
    char name[16], json[512];
    snprintf(name, sizeof(name), "user%u", index);
    snprintf(json, sizeof(json), "{\"name\":\"%s\",\"description\":\"天气权限边界测试\","
             "\"realtime\":{\"parameters\":{\"type\":\"object\",\"properties\":{},"
             "\"additionalProperties\":false,\"required\":[]}}}", name);
    const char *source = index == 3 ? GUARD_SCRIPT : "return device.weather('London')";
    skill_edit_t pair[] = {
        {.kind = SKILL_SCRIPT, .name = name, .data = source, .size = strlen(source)},
        {.kind = SKILL_MANIFEST, .name = name, .data = json, .size = strlen(json)}
    };
    uint64_t rev;
    return skill_registry_apply(pair, 2, engine_epoch(), &rev);
}

static void weather_budget(void)
{
    for (unsigned i = 0; i < 5; ++i) CHECK(!create_user(i));
    const char *error = create_user(5);
    CHECK(error && !strcmp(error, "skill_limit"));
    qr_skill_set_t original = skills;
    skills = (qr_skill_set_t){.snapshot = skill_registry_acquire()};
    CHECK(skill_snapshot_count(skills.snapshot) == 13);
    qr_persona_t full = persona;
    qr_config_t options = cfg;
    memset(options.custom_voice, 'A', sizeof(options.custom_voice) - 1);
    for (unsigned i = 0; i < QR_MEMORY_COUNT; ++i) {
        char *text = full.profile.people[0].memories[i];
        memset(text, 'a' + i, QR_MEMORY_BYTES);
        text[QR_MEMORY_BYTES] = 0;
    }
    for (unsigned i = 0; i < QR_HISTORY_TURNS; ++i) {
        memset(full.prior[i].user, 'X' + i, sizeof(full.prior[i].user) - 1);
        memset(full.prior[i].reply, 'U' + i, sizeof(full.prior[i].reply) - 1);
    }
    CHECK(qr_persona_prepare(&full, &skills, &options, update, sizeof(update), false));
    CHECK(strstr(update, "jjjjjjj") && strstr(update, "XXXXXXX") && strstr(update, "WWWWWWW") &&
          strstr(update, options.custom_voice) && strlen(update) < 24 * 1024);
    cJSON *root = cJSON_Parse(update);
    cJSON *tools = FIELD(FIELD(root, "session"), "tools");
    CHECK(cJSON_GetArraySize(tools) == 18 && skills.offered == 0x1fff);
    char *wire = cJSON_PrintUnformatted(tools);
    CHECK(wire && strlen(wire) <= QR_TOOLS_MAX_BYTES && strstr(wire, WEATHER) && strstr(wire, GUARD));
    printf("weather budget tools_bytes=%zu update_bytes=%zu\n", strlen(wire), strlen(update));
    cJSON_free(wire);
    cJSON *t;
    unsigned matches = 0, guards = 0;
    cJSON_ArrayForEach(t, tools) {
        cJSON *fn = FIELD(t, "function");
        CHECK(TEXT(fn, "name"));
        if (!strcmp(TEXT(fn, "name"), GUARD)) {
            ++guards;
            guard_schema(fn);
        }
        if (strcmp(TEXT(fn, "name"), WEATHER)) continue;
        ++matches;
        cJSON *p = FIELD(fn, "parameters"), *props = FIELD(p, "properties");
        CHECK(cJSON_IsFalse(FIELD(p, "additionalProperties")) &&
              cJSON_GetArraySize(FIELD(p, "required")) == 0 && cJSON_GetArraySize(props) == 2);
        CHECK(cJSON_GetNumberValue(FIELD(FIELD(props, "city"), "maxLength")) == 48);
        CHECK(cJSON_GetArraySize(FIELD(FIELD(props, "day"), "enum")) == 3);
    }
    CHECK(matches == 1 && guards == 1);
    cJSON_Delete(root);
    qr_skill_call_t list;
    char catalog[QR_SKILL_OUTPUT_CAP];
    CHECK(qr_skill_parse(&skills, "list_skills", "{}", &list));
    CHECK(qr_skill_invoke(&list, NULL, catalog, sizeof(catalog)) && strstr(catalog, WEATHER) && strstr(catalog, GUARD));
    root = cJSON_Parse(catalog);
    CHECK(cJSON_GetArraySize(FIELD(root, "skills")) == 13);
    cJSON_Delete(root);
    unsigned before = queries;
    unsigned writes = guard_writes;
    begin();
    stage(turn, "skill_user3", "{}");
    execute(1, false);
    CHECK(TEXT(results[0], "error") && !strcmp(TEXT(results[0], "error"), "wake_guard_denied"));
    CHECK(guard_writes == writes);
    begin();
    stage(turn, "skill_user4", "{}");
    execute(1, false);
    CHECK(TEXT(results[0], "error") && !strcmp(TEXT(results[0], "error"), "weather_denied"));
    const char *src = "return device.weather('London')";
    CHECK(!engine_fleet_start(0, 1, "weather_try", src, strlen(src)));
    engine_lane_status_t st = {0};
    for (unsigned i = 0; i < 2000; ++i) {
        if (!engine_fleet_status(0, &st) || st.state == ENGINE_FAILED) break;
        yield_cpu();
    }
    CHECK(st.state == ENGINE_FAILED && st.error && !strcmp(st.error, "weather_denied"));
    CHECK(queries == before);
    skill_entry_t script;
    uint64_t rev;
    CHECK(!skill_registry_read(SKILL_SCRIPT, "local_weather", 0, NULL, 0, &script));
    skill_edit_t swap = {.kind = SKILL_SCRIPT, .name = "local_weather", .data = src,
                         .size = strlen(src), .expected_rev = script.rev};
    error = skill_registry_apply(&swap, 1, engine_epoch(), &rev);
    CHECK(error && !strcmp(error, "invalid_manifest"));
    qr_voice_cancel(&lane);
    skill_registry_release(skills.snapshot);
    skills = original;
}

static void weather_cases(void)
{
    CHECK(skill_snapshot_count(skills.snapshot) == 8);
    const char *invalid[] = {
        "{\"url\":\"https://example.org\"}", "{\"city\":\"https://example.org\"}",
        "{\"city\":\"a\\nb\"}", "{\"city\":\"x\\u0000y\"}", "{\"city\":3}",
        "{\"city\":\"a\",\"city\":\"b\"}", "{\"day\":\"yesterday\"}", "{\"day\":1}",
        "{\"city\":\"1234567890123456789012345678901234567890123456789\"}"
    };
    qr_skill_call_t a, b;
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        CHECK(!qr_skill_parse(&skills, WEATHER, invalid[i], &a));
    CHECK(qr_skill_parse(&skills, WEATHER, "{\"city\":\" 重庆 \"}", &a));
    CHECK(qr_skill_parse(&skills, WEATHER, "{\"city\":\"重庆\"}", &b) && qr_skill_equal(&a, &b));
    CHECK(qr_skill_parse(&skills, WEATHER, "{\"city\":\"成都\"}", &b) && !qr_skill_equal(&a, &b));
    char denied[256];
    CHECK(!qr_skill_invoke(&a, NULL, denied, sizeof(denied)) && strstr(denied, "weather_denied"));
    CHECK(!queries);
    const char *text = weather_result("{}");
    CHECK(strstr(text, "按网络定位，重庆现在晴") && strstr(text, "气温-5度，体感-12度") &&
          strstr(text, "湿度66%") && strstr(text, "每小时20公里") && strstr(text, "今天中雪") &&
          !strstr(text, "明天"));
    lane.default_city = "上海";
    condition = 61;
    text = weather_result("{\"city\":\"\",\"day\":\"tomorrow\"}");
    CHECK(strstr(text, "上海现在小雨") && strstr(text, "明天雷雨伴强冰雹，-8到3度") &&
          !strstr(text, "今天") && !strstr(text, "网络定位"));
    condition = 100;
    text = weather_result("{\"city\":\"武汉\",\"day\":\"both\"}");
    CHECK(strstr(text, "武汉现在天气状况未知") && strstr(text, "今天") && strstr(text, "明天"));
    text = weather_result("{\"city\":\"一二三四五六七八九十一二三四五六\",\"day\":\"today\"}");
    CHECK(strstr(text, "一二三四五六七八九十一二三四五六"));
    char city[64];
    memset(city, 'Z', 63);
    city[63] = 0;
    lane.default_city = city;
    CHECK(strstr(weather_result("{\"day\":\"both\"}"), city));
    const char *errors[][2] = {{"location_failed", "告诉我城市名"}, {"city_not_found", "没找到"},
        {"timeout", "超时"}, {"busy", "稍后"}, {"invalid_response", "暂时没能获取"}};
    for (unsigned i = 0; i < sizeof(errors) / sizeof(*errors); ++i) {
        query_error = errors[i][0];
        text = weather_result("{}");
        CHECK(strstr(text, errors[i][1]) && !strstr(text, "度") && !strstr(text, query_error));
    }
    query_error = NULL;
    strcpy(city, "成都");
    weather_pending();
    strcpy(city, "广州");
    struct timespec wait = {.tv_nsec = 120000000};
    nanosleep(&wait, NULL);
    block_query = false;
    transmit(1, true);
    CHECK(strstr(TEXT(results[0], "result"), "成都"));
    weather_pending();
    qr_voice_cancel(&lane);
    idle();
    block_query = false;
    CHECK(query_stopped && !qr_voice_holds(&lane) && !atomic_load(&lane.tx));
    lane.default_city = NULL;
    weather_budget();
    reconnect();
}

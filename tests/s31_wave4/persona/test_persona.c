// SPDX-License-Identifier: Apache-2.0
#include "qr_persona.h"
#include "qr_update.h"
#include "qr_lua.h"
#include "qr_cache.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks, loads;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); exit(1); } ++checks; } while (0)
static qr_config_t cfg;
static qr_persona_t p;
static qr_profile_t disk;
static qr_skill_set_t skills;
static char wire[QR_UPDATE_CAP + 1];

// Only storage and snapshot ownership are simulated. Use production profile
// validation, IDs, session encoder, tool byte accounting and manifest writer.
qr_profile_result_t qr_profile_load(qr_profile_t *out)
{
    ++loads;
    *out = disk;
    return QR_PROFILE_OK;
}

struct skill_snapshot { size_t count; };
#if defined(S31_WAVE4) && S31_WAVE4 == 1
static struct skill_snapshot snapshot;
static skill_manifest_t manifest[SKILL_REGISTRY_MAX];
#endif
static skill_view_t views[SKILL_REGISTRY_MAX];
size_t skill_snapshot_count(const skill_snapshot_t *s) { return s->count; }
const skill_view_t *skill_snapshot_at(const skill_snapshot_t *s, size_t i)
{
    CHECK(i < s->count && i < SKILL_REGISTRY_MAX);
    return &views[i];
}
bool skill_view_live(const skill_view_t *v) { return v != NULL; }
const char *qr_lua_run_bundle(const skill_view_t *v, const qr_lua_arg_t *a, size_t n, qr_lua_result_t *r)
{
    (void)v; (void)a; (void)n; (void)r;
    abort();
}
#if defined(S31_WAVE4) && S31_WAVE4 == 1
int qr_wake_guard_set(bool strict, int minutes)
{
    (void)strict; (void)minutes;
    abort();
}
const char *qr_lua_run_weather(const skill_view_t *v, const qr_lua_arg_t *a, size_t n,
                               const qr_skill_access_t *access, qr_lua_result_t *r)
{
    (void)access;
    return qr_lua_run_bundle(v, a, n, r);
}
#endif

static size_t prepare(size_t cap, unsigned expected)
{
    CHECK(cap <= sizeof(wire));
    wire[cap - 1] = '!';
    CHECK(qr_persona_prepare(&p, &skills, &cfg, wire, cap, false));
    CHECK(strlen(wire) < cap && strlen(wire) < QR_UPDATE_CAP);
    cJSON *root = cJSON_ParseWithOpts(wire, NULL, true);
    cJSON *session = cJSON_GetObjectItemCaseSensitive(root, "session");
    cJSON *tools = cJSON_GetObjectItemCaseSensitive(session, "tools");
    CHECK(cJSON_IsArray(tools) && (unsigned)cJSON_GetArraySize(tools) == expected &&
          expected <= SKILL_REGISTRY_MAX + 5);
    char *serialized = cJSON_PrintUnformatted(tools);
    CHECK(serialized && strlen(serialized) <= QR_TOOLS_MAX_BYTES);
    size_t bytes = strlen(serialized);
    cJSON_free(serialized);
    cJSON_Delete(root);
    return bytes;
}

#if defined(S31_WAVE4) && S31_WAVE4 == 1
static void reconnect(void)
{
    qr_profile_defaults(&disk);
    disk.revision = 9;
    disk.active = 2;
    strcpy(disk.people[0].memories[0], "other-user");
    strcpy(disk.people[1].memories[1], "old-record");
    strcpy(disk.people[1].memories[9], "last-record");
    qr_persona_open(&p, &cfg);
    CHECK(p.loaded && loads == 1);
    qr_cache_bind(cfg.voice, qr_effective_voice(&cfg));
    int16_t pcm[1600];
    for (size_t i = 0; i < 1600; ++i) pcm[i] = 1400;
    CHECK(qr_cache_prepare(&p.profile) && qr_cache_put(pcm, 1600, 16000));
    qr_cache_clip_t clip;
    CHECK(qr_cache_pick(&clip) && clip.samples == 1600);
    prepare(QR_UPDATE_CAP, 5);
    CHECK(!strstr(wire, "other-user"));
    puts(wire);
    char old[QR_MEMORY_ID_CAP], next[QR_MEMORY_ID_CAP];
    CHECK(qr_memory_id(&disk, 9, old) && strstr(wire, old));
    qr_session_t s = {.asr = QR_ASR_ACCEPTED, .tools_allowed = true, .has_audio = true};
    qr_persona_begin(&p, &s);
    qr_persona_stage(&p, "请记住我喜欢看书");
    qr_persona_reply(&p, "unfinished");
    CHECK(!memcmp(&p.profile, &disk, sizeof(disk)));
    prepare(QR_UPDATE_CAP, 5);
    CHECK(!strstr(wire, "unfinished") && !p.collecting && !p.pending.user[0]);
    CHECK(strstr(wire, old) && !memcmp(&p.profile, &disk, sizeof(disk)));

    // Commit won a race with cancellation. RX supplied the verified revision;
    // retry must not reopen the original snapshot or replay the old request.
    qr_profile_t verified = disk;
    verified.revision++;
    strcpy(verified.people[1].memories[1], "new-record");
    strcpy(p.prior[2].user, "old-request");
    strcpy(p.prior[2].reply, "old-reply");
    qr_persona_begin(&p, &s);
    qr_persona_stage(&p, "pending");
    qr_persona_reply(&p, "cancelled");
    qr_persona_refresh(&p, &verified);
    CHECK(!p.prior[2].user[0] && !p.prior[2].reply[0] && !p.pending.user[0] && !p.pending.reply[0] && !p.collecting);
    CHECK(p.loaded && !memcmp(&p.profile, &verified, sizeof(verified)));
    CHECK(qr_memory_id(&verified, 9, next) && strcmp(next, old));
    prepare(QR_UPDATE_CAP, 5);
    CHECK(!strstr(wire, old) && strstr(wire, next) && strstr(wire, "new-record"));
    CHECK(!strstr(wire, "old-record") && !strstr(wire, "old-request") && !strstr(wire, "cancelled"));
    CHECK(loads == 1 && qr_persona_close(&p) == QR_PROFILE_OK && !p.loaded);
    CHECK(disk.revision == 9);
    // After a cancelled ACK the network owner reopens DATA before retrying.
    // A currently borrowed clip stays untouched until the next cache prepare.
    disk = verified;
    qr_persona_open(&p, &cfg);
    prepare(QR_UPDATE_CAP, 5);
    CHECK(loads == 2 && !strstr(wire, old) && strstr(wire, next));
    CHECK(qr_cache_pick(&clip) && clip.samples == 1600);
    CHECK(qr_cache_prepare(&p.profile) && !qr_cache_pick(&clip));
    verified.active = 1;
    qr_persona_refresh(&p, &verified);
    CHECK(!p.loaded && !p.profile.active && !p.endpoint[0]);

    disk.active = 0;
    qr_persona_open(&p, &cfg);
    prepare(QR_UPDATE_CAP, 4);
    CHECK(!strstr(wire, "other-user") && !strstr(wire, "new-record") && !strstr(wire, "last-record"));
    puts(wire);
    CHECK(qr_prefetch_update(wire, sizeof(wire), &cfg, &p.profile));
    CHECK(!strstr(wire, "tools") && !strstr(wire, "new-record") && !strstr(wire, "memory_manage"));
    CHECK(strstr(wire, "Sophia是你的唤醒词") && !strstr(wire, "大小姐") && strstr(wire, "自称"));
    qr_persona_close(&p);
}

static void deferred_tone(void)
{
    qr_profile_defaults(&disk);
    disk.revision = 20;
    unsigned voice = qr_voice_id(cfg.voice);
    CHECK(voice < QR_STYLE_COUNT);
    strcpy(disk.soul, "old-soul");
    strcpy(disk.styles[voice], "old-style");
    qr_persona_open(&p, &cfg);
    qr_cache_bind(cfg.voice, qr_effective_voice(&cfg));
    int16_t pcm[1600];
    for (size_t i = 0; i < 1600; ++i) pcm[i] = 1400;
    CHECK(qr_cache_prepare(&p.profile) && qr_cache_put(pcm, 1600, 16000));
    qr_cache_clip_t clip;
    CHECK(qr_cache_pick(&clip) && clip.data[0] == 1400);

    // Even a verified memory response can include a management save. Neither
    // it nor a retry may replace this wake's tone or the borrowed greeting.
    ++disk.revision;
    strcpy(disk.soul, "next-soul");
    strcpy(disk.styles[voice], "next-style");
    qr_persona_refresh(&p, &disk);
    prepare(QR_UPDATE_CAP, 5);
    CHECK(strstr(wire, "old-soul") && strstr(wire, "old-style"));
    CHECK(!strstr(wire, "next-soul") && !strstr(wire, "next-style"));
    CHECK(clip.data[0] == 1400 && clip.data[1599] == 1400);
    clip = (qr_cache_clip_t){0}; // audio returned the borrowed clip
    CHECK(qr_cache_prepare(&p.profile) && qr_cache_pick(&clip));
    clip = (qr_cache_clip_t){0};
    CHECK(qr_persona_close(&p) == QR_PROFILE_OK);
    qr_persona_open(&p, &cfg);
    prepare(QR_UPDATE_CAP, 5);
    CHECK(strstr(wire, "next-soul") && strstr(wire, "next-style"));
    CHECK(!strstr(wire, "old-soul") && !strstr(wire, "old-style"));
    CHECK(qr_cache_prepare(&p.profile) && !qr_cache_pick(&clip));
    CHECK(qr_persona_close(&p) == QR_PROFILE_OK);
}

static void history(void)
{
    disk.active = 1;
    qr_persona_open(&p, &cfg);
    qr_session_t s = {.asr = QR_ASR_ACCEPTED, .tools_allowed = true,
                      .turn_completed = true, .has_audio = true};
    char text[2048];
    for (unsigned i = 0; i < 4; ++i) {
        snprintf(text, sizeof(text), "%u:", i);
        for (unsigned j = 0; j < 400; ++j) strcat(text, "中");
        qr_persona_begin(&p, &s);
        qr_persona_stage(&p, text);
        qr_persona_reply(&p, text);
        qr_persona_settle(&p, &s, true);
        CHECK(strlen(p.prior[2].user) == 119 && strlen(p.prior[2].reply) == 191);
    }
    // An interrupted reply, a tool receipt and an unfinished response must
    // never evict a confirmed exchange, even on a reconnect.
    for (int i = 0; i < 3; ++i) {
        s.call_count = i == 1;
        s.turn_completed = i != 2;
        qr_persona_begin(&p, &s);
        qr_persona_stage(&p, "do-not-send");
        qr_persona_reply(&p, "do-not-send");
        qr_persona_settle(&p, &s, i != 0);
        prepare(QR_UPDATE_CAP, 5);
        CHECK(!strstr(wire, "do-not-send") && !p.collecting);
    }
    puts(wire);
    size_t all = strlen(wire);
    prepare(all, 5); // one byte short with the terminating NUL
    CHECK(!strstr(wire, "1:中") && strstr(wire, "2:中") && strstr(wire, "3:中"));
    prepare(strlen(wire), 5);
    CHECK(!strstr(wire, "2:中") && strstr(wire, "3:中"));
    prepare(QR_UPDATE_CAP, 5);
    CHECK(strlen(wire) == all); // budget fallback never mutates the retained turns
    strcpy(cfg.ws_url, "wss://other.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=" QR_DEFAULT_MODEL);
    prepare(QR_UPDATE_CAP, 4);
    CHECK(!p.loaded && !strstr(wire, "3:中") && !p.prior[2].reply[0]);
    qr_persona_open(&p, &cfg);
    s.turn_completed = true;
    qr_persona_begin(&p, &s);
    qr_persona_stage(&p, "new wake");
    qr_persona_reply(&p, "new answer");
    qr_persona_settle(&p, &s, true);
    CHECK(p.prior[2].user[0] && qr_persona_close(&p) == QR_PROFILE_OK);
    qr_persona_open(&p, &cfg);
    prepare(QR_UPDATE_CAP, 5);
    CHECK(!strstr(wire, "new answer") && !strstr(wire, "已结束的对话节选"));
    qr_persona_close(&p);
}

static const char *string_field(cJSON *object, const char *key)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    CHECK(cJSON_IsString(item));
    return item->valuestring;
}

static void check_route(const char *expected, bool prefetch, bool full)
{
    static const char *const tones[] = {"自然灵动", "温柔从容", "可爱活泼"};
    unsigned id = qr_voice_id(cfg.voice);
    cJSON *root = cJSON_ParseWithOpts(wire, NULL, true);
    cJSON *session = cJSON_GetObjectItemCaseSensitive(root, "session");
    cJSON *audio = cJSON_GetObjectItemCaseSensitive(session, "audio");
    cJSON *output = cJSON_GetObjectItemCaseSensitive(audio, "output");
    CHECK(!strcmp(string_field(session, "voice"), expected));
    CHECK(!strcmp(string_field(output, "voice"), expected));
    const char *prompt = string_field(session, "instructions");
    CHECK(id < QR_STYLE_COUNT && strstr(prompt, tones[id]));
    CHECK(strstr(prompt, "只喊Sophia") && !strstr(prompt, "大小姐"));
    if (prefetch) {
        CHECK(!cJSON_GetObjectItemCaseSensitive(session, "tools"));
        CHECK(!cJSON_GetObjectItemCaseSensitive(session, "input_audio_transcription"));
        CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(session, "turn_detection")));
        CHECK(!strstr(prompt, "private-") && !strstr(prompt, "当前对话背景"));
        CHECK(strstr(prompt, "只从以下短句") && strstr(prompt, disk.styles[id]));
        for (unsigned i = 0; i < QR_STYLE_COUNT; ++i)
            if (i != id && disk.styles[i][0]) CHECK(!strstr(prompt, disk.styles[i]));
    } else {
        static const char marker[] = "当前对话背景：";
        const char *start = strstr(prompt, marker);
        CHECK(start);
        cJSON *data = cJSON_ParseWithOpts(start + sizeof(marker) - 1, NULL, true);
        CHECK(!strcmp(string_field(data, "语气补充"), disk.styles[id]));
        if (full) {
            cJSON *memories = cJSON_GetObjectItemCaseSensitive(data, "记忆");
            CHECK(cJSON_GetArraySize(memories) == QR_MEMORY_COUNT);
            for (int i = 0; i < QR_MEMORY_COUNT; ++i)
                CHECK(strlen(string_field(cJSON_GetArrayItem(memories, i), "text")) == QR_MEMORY_BYTES);
            CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(data, "本次唤醒内已结束的对话节选")) == QR_HISTORY_TURNS);
        }
        cJSON_Delete(data);
    }
    cJSON_Delete(root);
}

static void custom_routes(void)
{
    qr_profile_defaults(&disk);
    disk.revision = 30;
    disk.active = 1;
    strcpy(disk.soul, "private-soul");
    strcpy(disk.people[0].relation, "private-relation");
    strcpy(disk.people[0].care, "private-care");
    strcpy(disk.people[0].memories[0], "private-memory");
    for (unsigned i = 0; i < QR_STYLE_COUNT; ++i)
        snprintf(disk.styles[i], sizeof(disk.styles[i]), "style-%u\"\\", i);
    for (unsigned i = 0; i < QR_STYLE_COUNT; ++i) {
        strcpy(cfg.voice, qr_style_voices[i]);
        for (unsigned custom = 0; custom < 2; ++custom) {
            const char *expected = custom ? "Cloned_1-A" : cfg.voice;
            strcpy(cfg.custom_voice, custom ? expected : "");
            qr_persona_open(&p, &cfg);
            prepare(sizeof(wire), 5);
            check_route(expected, false, false);
            CHECK(qr_prefetch_update(wire, sizeof(wire), &cfg, &p.profile));
            check_route(expected, true, false);
            size_t n = strlen(wire);
            CHECK(!qr_prefetch_update(wire, n, &cfg, &p.profile));
            CHECK(qr_prefetch_update(wire, n + 1, &cfg, &p.profile));
            qr_persona_close(&p);
        }
    }
    strcpy(cfg.custom_voice, "Invalid\",\"tools\":\"X");
    CHECK(!qr_prefetch_update(wire, sizeof(wire), &cfg, NULL));
    CHECK(!qr_session_update_context(&skills, wire, sizeof(wire), &cfg, NULL, (qr_history_t){0}, false));
    CHECK(!wire[0] && !skills.offered);
    strcpy(cfg.voice, QR_DEFAULT_VOICE);
    cfg.custom_voice[0] = 0;
    qr_profile_defaults(&disk);
    disk.revision = 31;
}

static void fill(char *s, size_t len)
{
    for (size_t i = 0; i < len; ++i) s[i] = i % 2 ? '"' : '\\';
    s[len] = 0;
}

// One compact manifest with exactly the requested serialized tool size.
static void sized(unsigned i, size_t bytes)
{
    skill_manifest_t *m = &manifest[i];
    snprintf(m->name, sizeof(m->name), "t%02u", i);
    m->description[0] = 0;
    size_t base = skill_manifest_tool_json(m, NULL, 0);
    CHECK(bytes > base && bytes - base <= 480);
    fill(m->description, (bytes - base) / 2);
    if ((bytes - base) % 2) strcat(m->description, "x");
    CHECK(skill_manifest_tool_json(m, NULL, 0) == bytes);
    views[i] = (skill_view_t){.manifest = m, .source = "x", .size = 1};
}

static void budget(void)
{
    disk.active = 1;
    fill(disk.soul, sizeof(disk.soul) - 1);
    fill(disk.styles[0], sizeof(disk.styles[0]) - 1);
    qr_person_t *a = &disk.people[0];
    fill(a->relation, sizeof(a->relation) - 1);
    fill(a->care, sizeof(a->care) - 1);
    for (unsigned i = 0; i < QR_MEMORY_COUNT; ++i) {
        fill(a->memories[i], QR_MEMORY_BYTES);
        a->memories[i][2 * i] = '"';
    }
    qr_persona_open(&p, &cfg);
    CHECK(p.loaded);
    size_t fixed = prepare(QR_UPDATE_CAP, 5);
    size_t minimum = strlen(wire) + 1;
    size_t room = QR_TOOLS_MAX_BYTES - fixed;
    size_t width = room / 13;
    for (unsigned i = 0; i < 12; ++i) sized(i, width - 1);
    size_t tail = room - 12 * width - 1;
    sized(12, tail);
    snapshot.count = 13;
    skills.snapshot = &snapshot;
    CHECK(prepare(QR_UPDATE_CAP, 18) == 8192 && skills.offered == 0x1fff);
    size_t no_history = strlen(wire) + 1;
    for (unsigned i = 0; i < QR_HISTORY_TURNS; ++i) {
        fill(p.prior[i].user, sizeof(p.prior[i].user) - 1);
        fill(p.prior[i].reply, sizeof(p.prior[i].reply) - 1);
    }
    CHECK(prepare(sizeof(wire), 18) == 8192 && skills.offered == 0x1fff);
    CHECK(strstr(wire, "已结束的对话节选"));
    puts(wire);
    memset(cfg.custom_voice, 'A', 256);
    cfg.custom_voice[256] = 0;
    CHECK(prepare(sizeof(wire), 18) == 8192 && wire[QR_UPDATE_CAP] == '!');
    check_route(cfg.custom_voice, false, false);
    CHECK(qr_prefetch_update(wire, sizeof(wire), &cfg, &p.profile));
    check_route(cfg.custom_voice, true, false);
    // Keep all three turns at their byte limits without double escaping.
    qr_exchange_t original[QR_HISTORY_TURNS];
    memcpy(original, p.prior, sizeof(original));
    for (unsigned i = 0; i < QR_HISTORY_TURNS; ++i) {
        memset(p.prior[i].user, 'u', sizeof(p.prior[i].user) - 1);
        memset(p.prior[i].reply, 'r', sizeof(p.prior[i].reply) - 1);
    }
    CHECK(prepare(sizeof(wire), 18) == 8192 && wire[QR_UPDATE_CAP] == '!');
    check_route(cfg.custom_voice, false, true);
    size_t custom_min = no_history + 2 * (strlen(cfg.custom_voice) - strlen(cfg.voice));
    CHECK(prepare(custom_min, 18) == 8192 && !strstr(wire, "已结束的对话节选"));
    CHECK(prepare(custom_min - 1, 17) == 8192 - tail - 1 && skills.offered == 0xfff);
    memcpy(p.prior, original, sizeof(original));
    cfg.custom_voice[0] = 0;
    CHECK(prepare(no_history, 18) == 8192 && !strstr(wire, "已结束的对话节选"));
    CHECK(p.loaded && strlen(wire) + 1 == no_history);
    CHECK(prepare(no_history - 1, 17) == 8192 - tail - 1 && skills.offered == 0xfff);
    sized(12, tail + 1);
    CHECK(prepare(QR_UPDATE_CAP, 17) == 8192 - tail - 1 && !strstr(wire, "skill_t12"));
    CHECK(prepare(minimum, 5) == fixed && !skills.offered && p.loaded);
    CHECK(strstr(wire, "replace_ids") && strstr(wire, "saved=false"));
    CHECK(!qr_persona_prepare(&p, &skills, &cfg, wire, minimum - 1, false));
    CHECK(!wire[0] && p.loaded && !skills.offered);
    skills.offered = 0x1fff;
    CHECK(!qr_persona_prepare(&p, &skills, &cfg, wire, 12, false));
    CHECK(!wire[0] && !skills.offered && p.loaded);
    qr_config_defaults(&cfg);
    prepare(QR_UPDATE_CAP, 17);
    CHECK(!p.loaded && !strstr(wire, "\"memory_manage\""));
    qr_persona_close(&p);
}

#else
qr_profile_result_t qr_profile_save(qr_profile_t *edited)
{
    disk = *edited;
    return QR_PROFILE_OK;
}

static void legacy(void)
{
    qr_profile_defaults(&disk);
    disk.revision = 1;
    qr_persona_open(&p, &cfg);
    prepare(QR_UPDATE_CAP, 3);
    CHECK(!strstr(wire, "memory_manage") && !strstr(wire, "set_volume"));
    qr_persona_stage(&p, "请记住我喜欢喝茶。");
    CHECK(p.staged);
    qr_session_t s = {.asr = QR_ASR_ACCEPTED, .turn_completed = true};
    qr_persona_settle(&p, &s, true);
    CHECK(p.dirty && qr_persona_close(&p) == QR_PROFILE_OK);
    CHECK(!strcmp(disk.people[0].memories[0], "我喜欢喝茶"));
}
#endif

int main(void)
{
    qr_config_defaults(&cfg);
    strcpy(cfg.ws_url, "wss://offline.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=" QR_DEFAULT_MODEL);
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    reconnect();
    deferred_tone();
    history();
    custom_routes();
    budget();
#else
    legacy();
#endif
    printf("%u\n", checks);
    return 0;
}

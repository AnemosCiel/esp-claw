// SPDX-License-Identifier: Apache-2.0
#include "qr_greeting.h"

#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "qr_cache.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"
#define report(reason) ESP_LOGI("qr_greeting", "result=%s", reason)
#else
#define report(reason) ((void)(reason))
#endif

typedef struct {
    char id[QR_ID_CAP];
    char transcript[128], text[128], normalized[52];
    unsigned hz;
    size_t count;
    bool started, pcm_pending, audio_done, verified, complete;
    int16_t pcm[72000];
} qr_greeting_capture_t;

static qr_greeting_capture_t *capture;

static void discard(const char *reason)
{
    report(reason);
    free(capture);
    capture = NULL;
}

void qr_greeting_abort(void)
{
    if (capture && !capture->complete) discard("aborted");
}

bool qr_greeting_publish(void)
{
    qr_greeting_abort();
    if (!capture) return false;
    bool ok = qr_cache_put(capture->pcm, capture->count, capture->hz);
    discard(ok ? "published" : "invalid_audio_or_profile");
    return ok;
}

void qr_greeting_begin(const qr_session_t *s)
{
    qr_greeting_abort();
    if (capture || !s || !s->active || s->tools_allowed || s->followup.tool_reply ||
        s->call_count || !s->response_id[0] || !memchr(s->response_id, 0, QR_ID_CAP) ||
        (s->output_hz != 16000 && s->output_hz != 24000)) return;
#ifndef ESP_PLATFORM
    capture = calloc(1, sizeof(*capture));
#elif defined(CONFIG_QWEN_REALTIME_ONLY)
    capture = heap_caps_calloc(1, sizeof(*capture), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (!capture) {
        report("unavailable");
        return;
    }
    strcpy(capture->id, s->response_id);
    capture->hz = s->output_hz;
}

void qr_greeting_pcm(const int16_t *pcm, size_t samples)
{
    qr_greeting_capture_t *r = capture;
    if (!r || r->complete) return;
    if (!r->started || r->audio_done || !pcm || !samples || samples > 3 * r->hz - r->count) {
        discard("pcm");
        return;
    }
    memcpy(r->pcm + r->count, pcm, samples * sizeof(*pcm));
    r->count += samples;
    r->pcm_pending = true;
}

static bool same(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}

static const cJSON *get(const cJSON *obj, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(obj, key);
}

static const char *field(const cJSON *obj, const char *key)
{
    return cJSON_GetStringValue(get(obj, key));
}

static bool optional(const cJSON *obj, const char *key, const char *value)
{
    return !get(obj, key) || same(field(obj, key), value);
}

// The session parser checks the envelope. Reject ambiguous nested fields too.
static bool unambiguous(const cJSON *obj)
{
    if (!cJSON_IsObject(obj) || cJSON_GetArraySize(obj) > 64) return false;
    const cJSON *v;
    cJSON_ArrayForEach(v, obj) {
        if (get(obj, v->string) != v) return false;
    }
    return !get(obj, "tool_calls") && !get(obj, "function_call") && !get(obj, "call_id");
}

static bool greeting_end(const char *s)
{
    return !*s || same(s, "喵") || same(s, "喵呜") || same(s, "喵呀") ||
           same(s, "喵呢") || same(s, "喵啊") || same(s, "喵啦") ||
           same(s, "喵哦") || same(s, "nya");
}

// A closed greeting vocabulary, with optional interjection and invitation.
// Never accept arbitrary suffixes (names, personal details or tool results).
static bool generic(const char *line)
{
    static const char *const openings[] = {
        "我在", "我在呢", "我在呀", "我在啊", "我在哦", "我在的", "在", "在呀", "在呢",
        "在啊", "在的", "在哦", "在哟", "在啦", "我在听", "我听着呢", "听着呢", "我在听呢",
    };
    static const char *const prompts[] = {
        "你说", "你说吧", "请说", "你讲", "说吧", "怎么啦", "怎么了", "怎么啦呀",
        "怎么了呀", "什么事", "什么事呀", "什么事啊", "有事吗", "有事呀", "有什么事",
        "有什么事呀", "有什么事吗", "有什么事啊", "找我吗", "找我呀", "找我什么事",
        "找我什么事呀", "找我有什么事呀", "找我有什么事吗", "找我有什么事",
    };
    if (!*line) return false;
    if (!strncmp(line, "嗯", 3) || !strncmp(line, "诶", 3) || !strncmp(line, "哎", 3)) line += 3;
    if (greeting_end(line) || same(line, "嗯")) return true;
    // Consume at most one prefix. It must introduce a complete greeting.
    if (!strncmp(line, "喵呜", 6) || !strncmp(line, "本喵", 6)) line += 6;
    else if (!strncmp(line, "喵", 3)) line += 3;
    // Try longer openings too when one is a prefix of another.
    for (size_t i = 0; i <= sizeof(openings) / sizeof(*openings); ++i) {
        size_t n = i ? strlen(openings[i - 1]) : 0;
        if (i && strncmp(line, openings[i - 1], n)) continue;
        if (i && greeting_end(line + n)) return true;
        for (size_t j = 0; j < sizeof(prompts) / sizeof(*prompts); ++j) {
            size_t m = strlen(prompts[j]);
            if (!strncmp(line + n, prompts[j], m) && greeting_end(line + n + m)) return true;
        }
    }
    return false;
}

static bool verify(qr_greeting_capture_t *r, const char *p, bool spoken)
{
    static const char *const punctuation[] = {"。", "，", "！", "？", "～", "…", "、", "　"};
    char line[sizeof(r->normalized)];
    if (!p || strlen(p) >= sizeof(r->transcript)) return false;
    size_t n = 0;
    while (*p) {
        if (strchr(" \r\n\t.,!?~", *p)) {
            ++p;
            continue;
        }
        size_t i = 0;
        while (i < sizeof(punctuation) / sizeof(*punctuation) && strncmp(p, punctuation[i], 3)) ++i;
        if (i < sizeof(punctuation) / sizeof(*punctuation)) {
            p += 3;
            continue;
        }
        if (n + 1 >= sizeof(line)) return false;
        line[n++] = *p++;
    }
    line[n] = 0;
    if (!generic(line) || (*r->normalized && !same(r->normalized, line))) return false;
    strcpy(r->normalized, line);
    r->verified |= spoken;
    return true;
}

static bool part_ok(qr_greeting_capture_t *r, const cJSON *part, bool added)
{
    if (!unambiguous(part) || (!optional(part, "type", "audio") && !optional(part, "type", "text"))) return false;
    const cJSON *v;
    cJSON_ArrayForEach(v, part) {
        bool spoken = same(v->string, "transcript");
        if (!spoken && !same(v->string, "text")) continue;
        const char *value = cJSON_GetStringValue(v);
        if (added && (cJSON_IsNull(v) || (value && !*value))) continue;
        if (!verify(r, value, spoken && !added)) return false;
    }
    return true;
}

static bool item_ok(qr_greeting_capture_t *r, const cJSON *item, bool added)
{
    if (!unambiguous(item) || !optional(item, "type", "message") ||
        !optional(item, "role", "assistant") || (!added && !optional(item, "status", "completed"))) return false;
    const cJSON *content = get(item, "content");
    if (added && !content) return true;
    if (!cJSON_IsArray(content) || cJSON_GetArraySize(content) > 1) return false;
    return !content->child || part_ok(r, content->child, added);
}

static bool output_ok(qr_greeting_capture_t *r, const cJSON *response)
{
    const cJSON *output = get(response, "output");
    if (output && (!cJSON_IsArray(output) || cJSON_GetArraySize(output) != 1 ||
                   !item_ok(r, output->child, false))) return false;
    if (*r->transcript && !verify(r, r->transcript, true)) return false;
    if (*r->text && !verify(r, r->text, false)) return false;
    return r->verified;
}

static bool accept(qr_greeting_capture_t *r, const qr_session_t *s, qr_action_t action, const cJSON *root)
{
    const char *type = field(root, "type");
    if (s && !type && action == QR_IGNORE && !get(root, "error") && !r->pcm_pending) return true;
    if (!s || !type || !optional(root, "response_id", r->id) ||
        !same(s->response_id, r->id) || s->tools_allowed || s->followup.tool_reply ||
        s->call_count || s->output_hz != r->hz || r->pcm_pending != (action == QR_AUDIO)) return false;
    const cJSON *response = get(root, "response");
    if (!r->started) {
        r->started = action == QR_BEGIN && s->active && same(type, "response.created") &&
                     same(field(response, "id"), r->id) && unambiguous(response);
        return r->started;
    }
    if (same(type, "response.done")) {
        if (action != QR_IGNORE || s->active || !s->has_audio || !s->audio_finished || !r->audio_done ||
            !unambiguous(response) || !same(field(response, "id"), r->id) ||
            !same(field(response, "status"), "completed") || !output_ok(r, response)) return false;
        r->complete = true;
        return true;
    }
    if (!s->active) return false;
    if (strncmp(type, "response.", 9)) {
        if (action != QR_IGNORE) return false;
        const cJSON *item = get(root, "item");
        return !item || optional(item, "type", "message");
    }
    if (!same(field(root, "response_id"), r->id)) return false;
    if (same(type, "response.audio.delta")) {
        r->pcm_pending = false;
        return action == QR_AUDIO && !r->audio_done;
    }
    if (same(type, "response.audio.done")) {
        if (action != QR_FINISH || !r->count || r->audio_done) return false;
        r->audio_done = true;
        return true;
    }
    if (same(type, "response.audio_transcript.done") || same(type, "response.text.done")) {
        bool spoken = same(type, "response.audio_transcript.done");
        return action == QR_ASSISTANT_TEXT && verify(r, field(root, spoken ? "transcript" : "text"), spoken);
    }
    if (action != QR_IGNORE) return false;
    if (same(type, "response.audio_transcript.delta") || same(type, "response.text.delta")) {
        char *pieces = same(type, "response.text.delta") ? r->text : r->transcript;
        const char *delta = field(root, "delta");
        size_t used = strlen(pieces);
        if (!delta || strlen(delta) >= sizeof(r->transcript) - used) return false;
        strcpy(pieces + used, delta);
        return true;
    }
    if (same(type, "response.output_item.done")) return item_ok(r, get(root, "item"), false);
    if (same(type, "response.output_item.added")) return item_ok(r, get(root, "item"), true);
    if (same(type, "response.content_part.done")) return part_ok(r, get(root, "part"), false);
    if (same(type, "response.content_part.added")) return part_ok(r, get(root, "part"), true);
    return false;
}

void qr_greeting_event(const qr_session_t *s, qr_action_t action, const qr_event_t *event)
{
    if (!capture || capture->complete) return;
    if (!event || event->server_stop != QR_STOP_NONE) {
        discard("stopped");
    } else if (action == QR_BEGIN && !event->greeting) {
        discard("not_wake");
    } else if (!accept(capture, s, action, event->root)) {
        const char *type = field(event->root, "type");
        if (same(type, "response.done")) discard("invalid_completion");
        else if (action == QR_ASSISTANT_TEXT) discard("transcript");
        else discard("unexpected_event");
    }
}

// SPDX-License-Identifier: Apache-2.0
#include "qr_synth_protocol.h"

#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "qr_cache.h"
#include "qr_config.h"

static const char *const lines[] = {
    "在呀", "我在呢", "嗯你说", "在呢", "我听着呢", "嗯在的", "我在呀", "怎么啦",
    "你说", "嗯你讲", "好你说",
};
_Static_assert(sizeof(lines) / sizeof(lines[0]) == QR_CACHE_SLOTS && QR_CACHE_WAKE_SLOTS == 8,
               "cache slot schema");

static bool same(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}

bool qr_synth_update(char *dst, size_t cap, unsigned slot, const char *voice)
{
    if (!dst || slot >= QR_CACHE_SLOTS ||
        !(same(voice, "Tina") || same(voice, "Momo") || same(voice, "Cici"))) return false;
    // Keep this payload independent of the live session, tools and profile.
    const char *style = same(voice, "Momo") ? "自然俏皮" : same(voice, "Cici") ? "温柔从容" : "轻快有元气";
    int n = snprintf(dst, cap,
        "{\"type\":\"session.update\",\"session\":{"
        "\"instructions\":\"请用%s的语气，用中文只说一次“%s”，不要加任何字词，也不要解释。\","
        "\"modalities\":[\"text\",\"audio\"],\"voice\":\"%s\",\"turn_detection\":null,"
        "\"audio\":{\"input\":{\"format\":{\"type\":\"pcm\",\"sample_rate\":16000,"
        "\"sample_format\":\"s16le\",\"channels\":1,\"packing\":\"interleaved\",\"channel_layout\":\"mono\"}},"
        "\"output\":{\"voice\":\"%s\",\"format\":{\"type\":\"pcm\",\"sample_rate\":24000}}}}}",
        style, lines[slot], voice, voice);
    return n > 0 && (size_t)n < cap;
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

static bool matches(const char *p, const char *line)
{
    if (!p) return false;
    static const char *const punctuation[] = {"。", "，", "！", "？", "～"};
    while (*p) {
        if (strchr(" \r\n\t.,!?~", *p)) {
            ++p;
        } else if (*line && *line == *p) {
            ++p;
            ++line;
        } else {
            unsigned i = 0;
            while (i < sizeof(punctuation) / sizeof(punctuation[0]) && strncmp(p, punctuation[i], 3)) ++i;
            if (i == sizeof(punctuation) / sizeof(punctuation[0])) return false;
            p += 3;
        }
    }
    return !*line;
}

static bool check_part(qr_synth_reply_t *r, const cJSON *part, const char *line)
{
    if (!cJSON_IsObject(part)) return false;
    const cJSON *value;
    cJSON_ArrayForEach(value, part) {
        if (same(value->string, "text") || same(value->string, "transcript")) {
            if (!matches(cJSON_GetStringValue(value), line)) return false;
            if (same(value->string, "transcript")) r->verified = true;
        }
    }
    return true;
}

static bool check_item(qr_synth_reply_t *r, const cJSON *item, const char *line)
{
    const cJSON *content = get(item, "content");
    if (!optional(item, "type", "message") || !optional(item, "role", "assistant") ||
        !optional(item, "status", "completed") || !cJSON_IsArray(content)) return false;
    const cJSON *part;
    cJSON_ArrayForEach(part, content) {
        if (!check_part(r, part, line)) return false;
    }
    return true;
}

static bool check_output(qr_synth_reply_t *r, const cJSON *response, const char *line)
{
    const cJSON *output = get(response, "output");
    if (output && !cJSON_IsArray(output)) return false;
    const cJSON *item;
    cJSON_ArrayForEach(item, output) {
        if (!check_item(r, item, line)) return false;
    }
    if (r->pieces[0] && !matches(r->pieces, line)) return false;
    return r->verified || r->pieces[0];
}

qr_synth_action_t qr_synth_accept(qr_synth_reply_t *r, unsigned slot, const char *voice,
                                  const char *json, size_t length, qr_event_t *event)
{
    *event = (qr_event_t){0};
    if (slot >= QR_CACHE_SLOTS || r->finished) return QR_SYNTH_ERROR;
    qr_session_t *s = &r->session;
    qr_action_t action = qr_session_receive(s, json, length, event);
    const cJSON *root = event->root;
    const char *type = field(root, "type");
    const char *line = lines[slot];
    if (action == QR_INVALID || !type || !optional(root, "model", QR_DEFAULT_MODEL)) return QR_SYNTH_ERROR;
    if (action == QR_UPDATE) {
        if (!optional(get(root, "session"), "model", QR_DEFAULT_MODEL)) return QR_SYNTH_ERROR;
        s->output_hz = 24000;
        qr_session_update_sent(s);
        return QR_SYNTH_UPDATE;
    }
    if (action == QR_ENABLE) {
        const cJSON *session = get(root, "session");
        const cJSON *output = get(get(session, "audio"), "output");
        const cJSON *vad = get(session, "turn_detection");
        if (!cJSON_IsObject(session) || s->output_hz != 24000 || (vad && !cJSON_IsNull(vad)) ||
            !optional(session, "model", QR_DEFAULT_MODEL) || !optional(session, "voice", voice) ||
            !optional(output, "voice", voice)) return QR_SYNTH_ERROR;
        s->phase = QR_WAIT_WAKE_COMMIT;
        return QR_SYNTH_INPUT;
    }
    if (action == QR_WAKE_COMMITTED) {
        r->requested = true;
        return QR_SYNTH_CREATE;
    }
    if (same(type, "conversation.item.created") || same(type, "rate_limits.updated")) return QR_SYNTH_MORE;
    if (!r->requested || strncmp(type, "response.", 9)) return QR_SYNTH_ERROR;
    const cJSON *response = get(root, "response");
    if (!optional(response, "model", QR_DEFAULT_MODEL)) return QR_SYNTH_ERROR;
    if (action == QR_BEGIN && !r->streaming) {
        r->streaming = true;
        return QR_SYNTH_MORE;
    }
    if (!r->streaming) return QR_SYNTH_ERROR;
    if (same(type, "response.done")) {
        r->finished = true;
        return !s->active && s->audio_finished && s->has_audio &&
               same(field(response, "id"), s->response_id) && same(field(response, "status"), "completed") &&
               check_output(r, response, line) ? QR_SYNTH_DONE : QR_SYNTH_ERROR;
    }
    if (!same(field(root, "response_id"), s->response_id)) return QR_SYNTH_ERROR;
    if (action == QR_AUDIO) return QR_SYNTH_AUDIO;
    if (action == QR_FINISH && s->has_audio) return QR_SYNTH_MORE;
    if (action == QR_ASSISTANT_TEXT) {
        if (!matches(event->value, line)) return QR_SYNTH_ERROR;
        if (same(type, "response.audio_transcript.done")) r->verified = true;
        return QR_SYNTH_MORE;
    }
    if (same(type, "response.audio_transcript.delta")) {
        const char *delta = field(root, "delta");
        size_t used = strlen(r->pieces);
        if (!delta || strlen(delta) >= sizeof(r->pieces) - used) return QR_SYNTH_ERROR;
        strcpy(r->pieces + used, delta);
        return QR_SYNTH_MORE;
    }
    if (same(type, "response.output_item.done")) {
        return check_item(r, get(root, "item"), line) ? QR_SYNTH_MORE : QR_SYNTH_ERROR;
    }
    if (same(type, "response.content_part.done")) {
        return check_part(r, get(root, "part"), line) ? QR_SYNTH_MORE : QR_SYNTH_ERROR;
    }
    if (same(type, "response.output_item.added")) {
        if (!optional(get(root, "item"), "type", "message")) return QR_SYNTH_ERROR;
        return QR_SYNTH_MORE;
    }
    return same(type, "response.content_part.added") ||
           same(type, "response.text.delta") ? QR_SYNTH_MORE : QR_SYNTH_ERROR;
}

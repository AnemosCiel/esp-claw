// SPDX-License-Identifier: Apache-2.0
#include "qr_protocol.h"

#include <stdio.h>
#include <string.h>
#include "cJSON.h"

enum { WS_CONT = 0, WS_TEXT = 1, WS_CONTROL = 8, JSON_DEPTH_LIMIT = 16 };

static qr_piece_result_t discard(qr_fragment_t *s)
{
    *s = (qr_fragment_t){0};
    return QR_DROP;
}

qr_piece_result_t qr_fragment_push(qr_fragment_t *s, char *dst, int opcode, bool fin,
                                   int offset, int total, const char *data, int count)
{
    if (opcode & WS_CONTROL) {
        return QR_MORE; // Ping, pong and close never consume part of a text message.
    }
    if (offset < 0 || total < 0 || count < 0 || offset > total || count > total - offset ||
        (count && !data) || (!count && total)) {
        return discard(s);
    }
    if (!offset) {
        if (opcode == WS_TEXT) {
            *s = (qr_fragment_t){0};
        } else if (opcode != WS_CONT || !s->continuation) {
            return discard(s);
        }
        if ((size_t)total > QR_MESSAGE_MAX - s->used) {
            return discard(s);
        }
        s->continuation = false;
        s->opcode = opcode;
        s->fin = fin;
        s->frame_received = 0;
        s->frame_length = total;
    } else if (s->frame_received != offset || s->frame_length != total ||
               s->opcode != opcode || s->fin != fin || s->continuation) {
        return discard(s);
    }
    if (count) {
        memcpy(dst + s->used, data, (size_t)count);
    }
    s->used += (size_t)count;
    s->frame_received += count;
    if (s->frame_received < total) {
        return QR_MORE;
    }
    if (!fin) {
        s->continuation = true;
        return QR_MORE;
    }
    dst[s->used] = '\0';
    return QR_COMPLETE;
}

bool qr_session_update(char *dst, size_t cap, const char *model, const char *voice, const char *vad)
{
    if (!dst || !cap || !model || !*model || !voice || !*voice || !vad ||
        (strcmp(vad, "server_vad") && strcmp(vad, "semantic_vad"))) {
        return false;
    }
    // The web schema restricts voice IDs to these JSON-safe characters.
    for (const char *p = voice; *p; ++p) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
              (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.')) {
            return false;
        }
    }
    // 3.5 uses session.voice and mono PCM by default. Only 3.8 documents
    // the channel layout fields and the nested output voice.
    const bool omni38 = !strncmp(model, "qwen3.8-", sizeof("qwen3.8-") - 1);
    const char *layout = omni38 ? ",\"sample_format\":\"s16le\",\"channels\":1,"
                                  "\"packing\":\"interleaved\",\"channel_layout\":\"mono\"" : "";
    int n = snprintf(dst, cap,
                     "{\"type\":\"session.update\",\"session\":{"
                     "\"modalities\":[\"text\",\"audio\"],\"voice\":\"%s\","
                     "\"audio\":{\"input\":{\"format\":{\"type\":\"pcm\",\"sample_rate\":16000%s}},"
                     "\"output\":{%s%s%s\"format\":{\"type\":\"pcm\",\"sample_rate\":24000}}},"
                     "\"input_audio_transcription\":{\"model\":\"qwen3-asr-flash-realtime\"},"
                     "\"turn_detection\":{\"type\":\"%s\"}}}", voice, layout,
                     omni38 ? "\"voice\":\"" : "", omni38 ? voice : "", omni38 ? "\"," : "", vad);
    return n > 0 && (size_t)n < cap;
}

void qr_session_update_sent(qr_session_t *s)
{
    if (s->phase == QR_SEND_UPDATE) {
        s->phase = QR_WAIT_UPDATED;
    }
}

// Limit recursive cJSON parsing/deletion on a FreeRTOS stack. Never accept a
// truncated JSON or a NUL escape that would shorten a type, ID or Base64 value.
static bool bounded_json(const char *data, size_t len)
{
    if (!data || !len || len > QR_MESSAGE_MAX) {
        return false;
    }
    int depth = 0;
    bool quoted = false;
    for (size_t i = 0; i < len; ++i) {
        char c = data[i];
        if (c == '\0') {
            return false;
        }
        if (quoted && c == '\\') {
            if (++i == len || !data[i] || (len - i >= 5 && !memcmp(data + i, "u0000", 5))) {
                return false;
            }
        } else if (c == '"') {
            quoted = !quoted;
        } else if (!quoted && (c == '{' || c == '[')) {
            if (++depth > JSON_DEPTH_LIMIT) {
                return false;
            }
        } else if (!quoted && (c == '}' || c == ']')) {
            if (--depth < 0) {
                return false;
            }
        }
    }
    return !quoted && !depth;
}

static const char *field(const cJSON *parent, const char *name)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(parent, name));
}

static bool equals(const char *a, const char *b)
{
    return a && !strcmp(a, b);
}

static qr_action_t server_error(const cJSON *root)
{
    const cJSON *err = cJSON_GetObjectItemCaseSensitive(root, "error");
    const char *code = field(err, "code");
    const char *id = field(err, "event_id");
    // VAD may have already canceled the response before the request arrived.
    if ((id && !strncmp(id, "qr_cancel_", 10)) || equals(code, "response_cancel_not_active")) {
        return QR_IGNORE;
    }
    if (equals(code, "InvalidApiKey") || equals(code, "InvalidApiKeyError") ||
        equals(code, "invalid_api_key") || equals(code, "AccessDenied")) {
        return QR_AUTH_ERROR;
    }
    if (equals(code, "Throttling") || equals(code, "RateLimitExceeded") ||
        equals(code, "QuotaExceeded") || equals(code, "insufficient_quota")) {
        return QR_LIMIT_ERROR;
    }
    return QR_SERVER_ERROR; // Do not log arbitrary error strings or reflected headers.
}

static qr_action_t response_event(qr_session_t *s, const cJSON *root, const char *type, qr_event_t *event)
{
    const cJSON *response = cJSON_GetObjectItemCaseSensitive(root, "response");
    const char *id = response ? field(response, "id") : field(root, "response_id");
    if (equals(type, "response.created")) {
        if (!id || !*id || strlen(id) >= sizeof(s->response_id)) {
            return QR_INVALID;
        }
        if (equals(id, s->response_id)) {
            return QR_IGNORE;
        }
        strcpy(s->response_id, id);
        s->active = true;
        s->audio_finished = false;
        return QR_BEGIN;
    }
    // Require the active response's ID. A canceled response can still produce
    // already-buffered delta/done events after another turn has started.
    if (!s->active || !equals(id, s->response_id)) {
        return QR_IGNORE;
    }
    if (equals(type, "response.done")) {
        s->active = false;
        const char *status = field(response, "status");
        if (equals(status, "failed")) {
            return QR_SERVER_ERROR;
        }
        if (equals(status, "canceled") || equals(status, "cancelled") || equals(status, "incomplete")) {
            return QR_MUTE;
        }
        return s->audio_finished ? QR_IGNORE : QR_FINISH;
    }
    if (equals(type, "response.audio_transcript.done") || equals(type, "response.text.done")) {
        event->value = field(root, equals(type, "response.text.done") ? "text" : "transcript");
        return event->value ? QR_ASSISTANT_TEXT : QR_IGNORE;
    }
    if (s->audio_finished) {
        return QR_IGNORE;
    }
    if (equals(type, "response.audio.done")) {
        s->audio_finished = true;
        return QR_FINISH;
    }
    if (equals(type, "response.audio.delta")) {
        event->value = field(root, "delta");
        if (!event->value || !*event->value || strlen(event->value) % 4) {
            return QR_INVALID;
        }
        return QR_AUDIO;
    }
    return QR_IGNORE;
}

qr_action_t qr_session_receive(qr_session_t *s, const char *json, size_t length, qr_event_t *event)
{
    *event = (qr_event_t){0};
    if (!bounded_json(json, length)) {
        return QR_INVALID;
    }
    const char *end = NULL;
    const cJSON *root = event->root = cJSON_ParseWithLengthOpts(json, length, &end, false);
    if (!root || !cJSON_IsObject(root)) {
        return QR_INVALID;
    }
    while (end < json + length && strchr(" \r\n\t", *end)) {
        ++end;
    }
    const char *type = field(root, "type");
    if (end != json + length || !type) {
        return QR_INVALID;
    }
    if (equals(type, "error")) {
        return server_error(root);
    }
    if (s->phase == QR_WAIT_CREATED && equals(type, "session.created")) {
        s->phase = QR_SEND_UPDATE;
        return QR_UPDATE;
    }
    if (s->phase == QR_WAIT_UPDATED && equals(type, "session.updated")) {
        s->phase = QR_READY;
        return QR_ENABLE;
    }
    if (s->phase != QR_READY) {
        return QR_IGNORE;
    }
    if (equals(type, "input_audio_buffer.speech_started")) {
        bool cancel = s->active;
        s->active = false;
        return cancel ? QR_CANCEL : QR_MUTE;
    }
    if (equals(type, "conversation.item.input_audio_transcription.completed")) {
        event->value = field(root, "transcript");
        return event->value ? QR_USER_TEXT : QR_IGNORE;
    }
    if (equals(type, "conversation.item.input_audio_transcription.failed")) {
        return QR_TRANSCRIPTION_ERROR;
    }
    return response_event(s, root, type, event);
}

void qr_event_free(qr_event_t *event)
{
    cJSON_Delete(event->root);
    *event = (qr_event_t){0};
}

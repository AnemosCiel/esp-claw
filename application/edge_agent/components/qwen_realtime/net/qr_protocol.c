// SPDX-License-Identifier: Apache-2.0
#include "qr_protocol.h"
#include "qr_config.h"
#include "qr_persona.h"

#include <stdio.h>
#include <string.h>
#include "cJSON.h"

enum { WS_CONT = 0, WS_TEXT = 1, WS_CONTROL = 8, JSON_DEPTH_LIMIT = 16 };

void qr_dialog_wake(qr_dialog_t *d, int64_t now_us)
{
    *d = (qr_dialog_t){.awake = true, .initial_window = true, .last_activity_us = now_us};
}

void qr_dialog_speech_end(qr_dialog_t *d, int64_t now_us)
{
    d->initial_window = false;
    d->followup_deadline_us = 0;
    d->last_activity_us = now_us;
}

bool qr_dialog_poll(qr_dialog_t *d, int64_t now_us, bool speaking, bool playing)
{
    if (d->awake && playing) {
        d->last_activity_us = now_us;
    }
    // A VAD onset is tentative. Pause expiry during a long utterance,
    // but only QR_SPEECH_END (a valid turn) commits its activity timestamp.
    // A missing speech_stopped must not leave a live microphone indefinitely.
    // Repeated onset events cannot extend this single-utterance watchdog.
    if (!speaking) {
        d->speech_deadline_us = 0;
    } else if (!d->speech_deadline_us) {
        d->speech_deadline_us = now_us + 120000000LL;
    }
    if (now_us >= d->speech_deadline_us &&
        (now_us - d->last_activity_us >= 30000000LL ||
         (d->followup_deadline_us && now_us >= d->followup_deadline_us))) {
        d->awake = false;
    }
    return d->awake;
}

void qr_dialog_settle(qr_dialog_t *d, qr_session_t *s, bool listening, int64_t now_us)
{
    qr_followup_t *f = &s->followup;
    // Tool output must be acknowledged before the microphone can resume.
    f->hold_uplink = !d->awake || s->awaiting_reply;
    if (!d->awake || !listening) {
        return;
    }
    bool answering = s->user_turn || (s->active && !s->silent_wake) || s->tools_allowed ||
                     s->awaiting_reply || f->terminal;
    if (d->initial_window && !answering) {
        d->initial_window = false;
        d->last_activity_us = now_us;
    }
    if (!f->terminal) {
        return;
    }
    f->terminal = false;
    if (!s->has_audio || (!s->turn_completed && !f->tool_reply)) {
        return; // No completed audible reply. Keep the original inactivity guard.
    }
    d->last_activity_us = now_us;
    d->followup_deadline_us = now_us + (f->question ? 30000000LL :
                                       f->light_ok ? 3000000LL : 8000000LL);
}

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

#define QR_OUTPUT_HZ 24000u

void qr_session_reset(qr_session_t *s)
{
    memset(s, 0, sizeof(*s));
    s->output_hz = QR_OUTPUT_HZ;
}

bool qr_session_update(char *dst, size_t cap, const char *model, const char *voice, const char *vad,
                       const qr_profile_t *profile)
{
    return qr_session_update_context(dst, cap, model, voice, vad, profile, NULL, NULL, false);
}

static const char *turn_detection(const char *vad)
{
    if (vad && !strcmp(vad, "semantic_vad")) {
        return "{\"type\":\"semantic_vad\",\"silence_duration_ms\":800}";
    }
    if (vad && !strcmp(vad, "server_vad")) {
        return "{\"type\":\"server_vad\",\"silence_duration_ms\":650}";
    }
    return NULL;
}

bool qr_restore_vad(char *dst, size_t cap, const char *vad)
{
    const char *detection = turn_detection(vad);
    if (!dst || !cap || !detection) {
        return false;
    }
    int n = snprintf(dst, cap, "{\"type\":\"session.update\",\"session\":{\"turn_detection\":%s}}", detection);
    return n > 0 && (size_t)n < cap;
}

static const char update_prefix[] = "{\"type\":\"session.update\",\"session\":{\"instructions\":";

static bool begin_update(char *dst, size_t cap, const char *model, const char *voice)
{
    if (!dst || cap <= sizeof(update_prefix) || !model || strcmp(model, QR_DEFAULT_MODEL) || !voice ||
        (strcmp(voice, "Momo") && strcmp(voice, "Tina") && strcmp(voice, "Cici"))) {
        return false;
    }
    memcpy(dst, update_prefix, sizeof(update_prefix) - 1);
    return true;
}

static bool finish_update(char *dst, size_t cap, const char *voice, const char *detection, bool transcribe)
{
    static const char asr[] = "\"input_audio_transcription\":{\"model\":\"qwen3-asr-flash-realtime\"},";
    int n = snprintf(dst, cap,
                     ",\"modalities\":[\"text\",\"audio\"],\"voice\":\"%s\","
                     "\"audio\":{\"input\":{\"format\":{\"type\":\"pcm\",\"sample_rate\":16000,"
                     "\"sample_format\":\"s16le\",\"channels\":1,\"packing\":\"interleaved\",\"channel_layout\":\"mono\"}},"
                     "\"output\":{\"voice\":\"%s\",\"format\":{\"type\":\"pcm\",\"sample_rate\":%u}}},"
                     "%s\"turn_detection\":%s}}",
                     voice, voice, QR_OUTPUT_HZ, transcribe ? asr : "", detection);
    return n > 0 && (size_t)n < cap;
}

bool qr_prefetch_update(char *dst, size_t cap, const char *model, const char *voice)
{
    if (!begin_update(dst, cap, model, voice)) return false;
    size_t prefix = sizeof(update_prefix) - 1;
    size_t used = qr_prefetch_instructions(dst + prefix, cap - prefix, voice);
    return used && finish_update(dst + prefix + used, cap - prefix - used, voice, "null", false);
}

bool qr_session_update_context(char *dst, size_t cap, const char *model, const char *voice, const char *vad,
                               const qr_profile_t *profile,
                               const char *prior_user, const char *prior_reply, bool manual)
{
    const char *detection = turn_detection(vad);
    if (!detection || !begin_update(dst, cap, model, voice)) return false;
    dst += sizeof(update_prefix) - 1;
    cap -= sizeof(update_prefix) - 1;
    size_t used = qr_persona_instructions_context(dst, cap, voice, profile, prior_user, prior_reply);
    if (!used) {
        return false;
    }
    dst += used;
    cap -= used;
    static const char tools[] =
        "[{\"type\":\"function\",\"function\":{\"name\":\"end_conversation\","
        "\"description\":\"当你判断用户正向你道别或想结束聊天时，可在自然回应后调用。回到待机，不关灯。\","
        "\"parameters\":{\"type\":\"object\",\"properties\":{}}}},"
        "{\"type\":\"function\",\"function\":{\"name\":\"set_light\","
        "\"description\":\"设置板载彩灯颜色，红绿蓝分量均为0至255的整数，全零关灯。\","
        "\"parameters\":{\"type\":\"object\",\"properties\":{"
        "\"red\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255},"
        "\"green\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255},"
        "\"blue\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255}},"
        "\"required\":[\"red\",\"green\",\"blue\"]}}}";
    const char *extra = "";
#ifdef QR_SCRIPT_SKILLS
    extra = qr_skills_tools();
    if (!extra || extra[0] != ',' || strlen(extra) > 4096) {
        return false;
    }
#endif
    int n = snprintf(dst, cap, ",\"tools\":%s%s]", tools, extra);
    return n > 0 && (size_t)n < cap && finish_update(dst + n, cap - (size_t)n, voice, manual ? "null" : detection, true);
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

static const char *skip_space(const char *p)
{
    return p + strspn(p, " \t\r\n");
}

static bool ends_in_question(const char *text)
{
    size_t n = strlen(text);
    while (n) {
        if (strchr(" \t\r\n\"')]", text[n - 1])) {
            --n;
        } else if (n >= 3 && (!memcmp(text + n - 3, "”", 3) || !memcmp(text + n - 3, "’", 3) ||
                              !memcmp(text + n - 3, "）", 3) || !memcmp(text + n - 3, "」", 3))) {
            n -= 3;
        } else {
            return text[n - 1] == '?' || (n >= 3 && !memcmp(text + n - 3, "？", 3));
        }
    }
    return false;
}

// Parse decimal octets for the built-in light tool
// directly so rounding (including underflow to zero) cannot turn invalid JSON
// numbers into valid colors. Unknown, duplicate and trailing fields all fail.
static void parse_arguments(qr_call_t *call, const char *name, const char *args)
{
    if (!args || strlen(args) > 256) {
        return;
    }
    const char *p = skip_space(args);
    if (*p != '{') {
        return;
    }
    p = skip_space(p + 1);
    if (equals(name, "end_conversation")) {
        if (*p == '}' && !*skip_space(p + 1)) {
            call->kind = QR_END;
        }
        return;
    }
    if (!equals(name, "set_light")) {
#ifdef QR_SCRIPT_SKILLS
        if (name && qr_skill_parse(name, args, &call->skill)) {
            call->kind = QR_SKILL;
        }
#endif
        return;
    }
    uint8_t *channels[] = {&call->red, &call->green, &call->blue};
    static const char *const keys[] = {"\"red\"", "\"green\"", "\"blue\""};
    unsigned mask = 0;
    for (unsigned i = 0; i < 3; ++i) {
        unsigned ch = 0;
        while (ch < 3 && strncmp(p, keys[ch], strlen(keys[ch]))) {
            ++ch;
        }
        if (ch == 3 || (mask & (1u << ch))) {
            return;
        }
        mask |= 1u << ch;
        p = skip_space(p + strlen(keys[ch]));
        if (*p != ':') {
            return;
        }
        p = skip_space(p + 1);
        size_t digits = strspn(p, "0123456789");
        if (!digits || digits > 3 || (digits > 1 && *p == '0')) {
            return;
        }
        unsigned value = 0;
        while (digits--) {
            value = value * 10 + (unsigned)(*p++ - '0');
        }
        if (value > 255) {
            return;
        }
        *channels[ch] = (uint8_t)value;
        p = skip_space(p);
        if (*p != (i == 2 ? '}' : ',')) {
            return;
        }
        p = skip_space(p + 1);
    }
    if (!*p) {
        call->kind = QR_LIGHT;
    }
}

static bool unique_fields(const cJSON *obj)
{
    if (!cJSON_IsObject(obj) || cJSON_GetArraySize(obj) > 64) {
        return false;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, obj) {
        if (cJSON_GetObjectItemCaseSensitive(obj, item->string) != item) {
            return false;
        }
    }
    return true;
}

static bool optional_string(const cJSON *obj, const char *key, const char *expected)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return !item || equals(cJSON_GetStringValue(item), expected);
}

// Legacy acknowledgements omit part or all of the format. Only an explicit,
// valid PCM echo can override our request, and never after playback starts.
static bool accept_output(qr_session_t *s, const cJSON *root)
{
    const cJSON *obj = root;
    const char *path[] = {"session", "audio", "output", "format"};
    for (size_t i = 0; i < sizeof(path) / sizeof(path[0]); ++i) {
        obj = cJSON_GetObjectItemCaseSensitive(obj, path[i]);
        if (!obj) {
            return true;
        }
        if (!unique_fields(obj)) {
            return false;
        }
        if (i == 0 && !optional_string(obj, "output_audio_format", "pcm")) {
            return false;
        }
    }
    const cJSON *channels = cJSON_GetObjectItemCaseSensitive(obj, "channels");
    if (!optional_string(obj, "type", "pcm") || !optional_string(obj, "sample_format", "s16le") ||
        !optional_string(obj, "channel_layout", "mono") ||
        (channels && (!cJSON_IsNumber(channels) || channels->valuedouble != 1))) {
        return false;
    }
    const cJSON *rate = cJSON_GetObjectItemCaseSensitive(obj, "sample_rate");
    if (rate) {
        double hz = rate->valuedouble;
        if (!cJSON_IsNumber(rate) || (hz != 16000 && hz != 24000) || (s->updated && hz != s->output_hz)) {
            return false;
        }
        s->output_hz = (unsigned)hz;
    }
    return true;
}

static bool stage_call(qr_session_t *s, const cJSON *item)
{
    const char *id = field(item, "call_id");
    if (!unique_fields(item) || !id || !*id || strlen(id) >= QR_ID_CAP ||
        id[strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")]) {
        return false;
    }
    qr_call_t call = {0};
    strcpy(call.id, id);
    if (!cJSON_GetObjectItemCaseSensitive(item, "status") || equals(field(item, "status"), "completed")) {
        parse_arguments(&call, field(item, "name"), field(item, "arguments"));
    }
    for (unsigned i = 0; i < s->call_count; ++i) {
        qr_call_t *old = &s->calls[i];
        if (equals(id, old->id)) {
            // The streamed event and final output may contain the same call.
            bool same = old->kind == call.kind && old->red == call.red &&
                        old->green == call.green && old->blue == call.blue;
#ifdef QR_SCRIPT_SKILLS
            if (same && call.kind == QR_SKILL) {
                same = qr_skill_equal(&old->skill, &call.skill);
            }
#endif
            if (!same) {
                old->kind = QR_REJECT;
            }
            return true;
        }
    }
    if (s->call_count == QR_CALL_LIMIT) {
        return false;
    }
    for (unsigned i = 0; i < sizeof(s->seen) / sizeof(s->seen[0]); ++i) {
        if (equals(id, s->seen[i])) {
            call.kind = QR_REJECT;
            s->calls[s->call_count++] = call;
            return true;
        }
    }
    // Reserve even a cancelled or invalid call so a later response cannot
    // reuse the ID with a different payload.
    strcpy(s->seen[s->next_id], id);
    s->next_id = (s->next_id + 1) % (sizeof(s->seen) / sizeof(s->seen[0]));
    s->calls[s->call_count++] = call;
    return true;
}

static qr_action_t completed_tools(qr_session_t *s, const cJSON *response)
{
    const cJSON *output = cJSON_GetObjectItemCaseSensitive(response, "output");
    if (output && !cJSON_IsArray(output)) {
        return QR_INVALID;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, output) {
        if (equals(field(item, "type"), "function_call") && !stage_call(s, item)) {
            return QR_INVALID;
        }
    }
    for (unsigned i = 0; i < s->call_count; ++i) {
        if (s->calls[i].kind == QR_END) {
            s->call_count = 0;
            return QR_SLEEP; // stop takes precedence over other commands
        }
    }
    return s->call_count ? QR_TOOLS : QR_IGNORE;
}

#ifdef QR_SCRIPT_SKILLS
static bool dispatch_skill(char *scratch, const qr_call_t *call, bool (*light)(uint8_t, uint8_t, uint8_t),
                           bool (*send)(void *, const char *, size_t), void *ctx)
{
    // RX no longer needs session.update. Keep both JSON layers off the RX stack.
    enum { REPLY_CAP = QR_UPDATE_CAP - QR_SKILL_OUTPUT_CAP };
    _Static_assert(REPLY_CAP >= 6 * QR_SKILL_OUTPUT_CAP + QR_ID_CAP + 128, "skill output escaping");
    if (!scratch) {
        return false;
    }
    char *reply = scratch + QR_SKILL_OUTPUT_CAP;
    int n = snprintf(reply, REPLY_CAP, "{\"type\":\"conversation.item.create\",\"item\":{"
                     "\"type\":\"function_call_output\",\"call_id\":\"%s\",\"output\":", call->id);
    if (n <= 0 || n >= REPLY_CAP - 2) {
        return false;
    }
    // The bridge supplies JSON for both success and execution errors.
    scratch[0] = '\0';
    cJSON *output = cJSON_CreateStringReference(scratch);
    if (!output) {
        return false;
    }
    qr_skill_invoke(&call->skill, light, scratch, QR_SKILL_OUTPUT_CAP);
    bool encoded = scratch[0] && cJSON_PrintPreallocated(output, reply + n, REPLY_CAP - n - 2, false);
    cJSON_Delete(output);
    if (!encoded) {
        return false;
    }
    size_t used = strlen(reply);
    memcpy(reply + used, "}}", 3);
    return send(ctx, reply, used + 2);
}
#endif

bool qr_dispatch_tools(qr_session_t *s, bool (*light)(uint8_t, uint8_t, uint8_t),
                       bool (*send)(void *, const char *, size_t), void *ctx)
{
    if (!s->call_count || s->active || !s->tools_allowed || !s->turn_completed) {
        return false;
    }
    s->tools_allowed = false;
    unsigned count = s->call_count;
    s->call_count = 0;
    bool all_ok = true;
#ifdef QR_SCRIPT_SKILLS
    bool authorized = s->skill_authorized;
    s->skill_authorized = false;
#endif
    for (unsigned i = 0; i < count; ++i) {
        const qr_call_t *call = &s->calls[i];
        const char *result = "{\\\"ok\\\":false,\\\"error\\\":\\\"invalid or repeated request\\\"}";
#ifdef QR_SCRIPT_SKILLS
        if (call->kind == QR_SKILL) {
            all_ok = false; // Only successful built-in lights shorten the listening window.
            if (authorized) {
                if (!dispatch_skill(s->tool_scratch, call, light, send, ctx)) {
                    return false;
                }
                continue;
            }
            result = "{\\\"ok\\\":false,\\\"error\\\":\\\"fresh voice input required\\\"}";
        }
#endif
        if (call->kind == QR_LIGHT) {
            bool ok = light(call->red, call->green, call->blue);
            all_ok &= ok;
            result = ok ? "{\\\"ok\\\":true}" :
                     "{\\\"ok\\\":false,\\\"error\\\":\\\"light unavailable\\\"}";
        } else {
            all_ok = false;
        }
        char reply[320];
        int n = snprintf(reply, sizeof(reply),
                         "{\"type\":\"conversation.item.create\",\"item\":{"
                         "\"type\":\"function_call_output\",\"call_id\":\"%s\",\"output\":\"%s\"}}",
                         call->id, result);
        if (n <= 0 || (size_t)n >= sizeof(reply) || !send(ctx, reply, (size_t)n)) {
            return false;
        }
    }
    static const char resume[] = "{\"type\":\"response.create\"}";
    s->awaiting_reply = send(ctx, resume, sizeof(resume) - 1);
    s->followup.light_ok = all_ok && s->awaiting_reply;
    return s->awaiting_reply;
}

static qr_action_t server_error(const cJSON *root)
{
    const cJSON *err = cJSON_GetObjectItemCaseSensitive(root, "error");
    const char *code = field(err, "code");
    const char *id = field(err, "event_id");
    if (equals(code, "InvalidApiKey") || equals(code, "InvalidApiKeyError") ||
        equals(code, "invalid_api_key") || equals(code, "AccessDenied")) {
        return QR_AUTH_ERROR;
    }
    if (equals(code, "Throttling") || equals(code, "RateLimitExceeded") ||
        equals(code, "QuotaExceeded") || equals(code, "insufficient_quota")) {
        return QR_LIMIT_ERROR;
    }
    // An overflow cancellation can cross the end of the same response.
    if ((id && !strncmp(id, "qr_cancel_", 10)) || equals(code, "response_cancel_not_active")) {
        return QR_IGNORE;
    }
    return QR_SERVER_ERROR; // Do not log arbitrary error strings or reflected headers.
}

bool qr_session_interrupt(qr_session_t *s)
{
    bool cancel = s->active;
    if (s->silent_wake && s->wake_response) s->retired_create = true;
#ifdef QR_SCRIPT_SKILLS
    s->skill_authorized = false;
#endif
    s->wake_response = false;
    s->silent_wake = false;
    s->followup = (qr_followup_t){0};
    s->has_audio = false;
    s->active = false;
    s->speaking = false;
    s->speech_only = false;
    s->awaiting_reply = false;
    s->tools_allowed = false;
    s->user_turn = false;
    s->asr = QR_ASR_NONE;
    s->turn_completed = false;
    s->call_count = 0;
    s->wait_for_speech = true;
    // Keep recent response and call IDs so a replay cannot reclaim this turn.
    return cancel;
}

static const char *stop_label(const char *reason)
{
    if (equals(reason, "max_output_tokens")) return "limit";
    if (equals(reason, "content_filter")) return "filter";
    if (equals(reason, "turn_detected")) return "turn";
    if (equals(reason, "client_cancelled") || equals(reason, "client_canceled")) return "client";
    return "unknown";
}

static qr_action_t response_event(qr_session_t *s, const cJSON *root, const char *type, qr_event_t *event)
{
    const cJSON *response = cJSON_GetObjectItemCaseSensitive(root, "response");
    const char *id = response ? field(response, "id") : field(root, "response_id");
    if (equals(type, "response.created")) {
        if (!unique_fields(response) || !id || !*id || strlen(id) >= sizeof(s->response_id)) {
            return QR_INVALID;
        }
        if (s->retired_create && !s->user_turn) {
            strcpy(s->silent_id, id);
            s->retired_create = false;
            return QR_IGNORE;
        }
        if (equals(id, s->silent_id)) return QR_IGNORE;
        // An identified input is still open until its own VAD stop arrives.
        // A stale response must not consume the new speaker's turn.
        if ((s->speaking && s->speech_id[0]) || s->wait_for_speech ||
            ((s->input_blocked || s->followup.hold_uplink) &&
             !s->user_turn && !s->awaiting_reply && !s->wake_response)) {
            return QR_IGNORE;
        }
        const unsigned history = sizeof(s->recent_responses) / sizeof(s->recent_responses[0]);
        for (unsigned i = 0; i < history; ++i) {
            if (equals(id, s->recent_responses[i])) {
                return QR_IGNORE;
            }
        }
        strcpy(s->recent_responses[s->next_response], id);
        s->next_response = (s->next_response + 1) % history;
        strcpy(s->response_id, id);
        event->greeting = s->wake_response;
        if (s->silent_wake) {
            strcpy(s->silent_id, id);
            // Only a fresh VAD pair can replace a hidden response. A stray
            // second create must not become an audible unsolicited reply.
            s->wait_for_speech = true;
        }
#ifdef QR_SCRIPT_SKILLS
        s->skill_authorized &= s->user_turn && !s->wake_response && !s->awaiting_reply;
#endif
        s->wake_response = false;
        s->active = true;
        s->speaking = false;
        s->audio_finished = false;
        s->has_audio = false;
        s->followup = (qr_followup_t){
            .tool_reply = s->awaiting_reply,
            .light_ok = s->awaiting_reply && s->followup.light_ok,
        };
        s->call_count = 0;
        s->speech_only &= s->user_turn;
        s->tools_allowed = s->user_turn && !s->speech_only;
        if (!s->user_turn) {
            s->asr = QR_ASR_NONE; // An unsolicited reply cannot adopt a previous user's ASR.
        }
        s->turn_completed = false;
        s->awaiting_reply = false;
        s->user_turn = false;
        return QR_BEGIN;
    }
    // Require the active response's ID. A canceled response can still produce
    // already-buffered delta/done events after another turn has started.
    if (!s->active || !equals(id, s->response_id)) {
        return QR_IGNORE;
    }
    if (equals(type, "response.function_call_arguments.done")) {
        return !s->tools_allowed || stage_call(s, root) ? QR_IGNORE : QR_INVALID;
    }
    if (equals(type, "response.done")) {
        s->active = false;
        bool allowed = s->tools_allowed;
        s->tools_allowed = false;
        if (!unique_fields(response)) {
            return QR_INVALID;
        }
        const char *status = field(response, "status");
        s->turn_completed = (allowed || s->speech_only) && equals(status, "completed");
        if (!s->turn_completed) {
            s->asr = QR_ASR_NONE;
        }
        if (equals(status, "failed")) {
            return QR_SERVER_ERROR;
        }
        bool incomplete = equals(status, "incomplete");
        if (equals(status, "canceled") || equals(status, "cancelled") || incomplete) {
            event->server_stop = incomplete ? QR_STOP_INCOMPLETE : QR_STOP_CANCELLED;
            s->followup = (qr_followup_t){.terminal = true};
            s->call_count = 0;
            // Drain only a known length limit. Ambiguous, filtered and
            // cancelled responses must stop immediately, even after audio.done.
            const cJSON *details = cJSON_GetObjectItemCaseSensitive(response, "status_details");
            const char *reason = unique_fields(details) ? field(details, "reason") : NULL;
            event->stop_reason = stop_label(reason);
            if (incomplete && s->has_audio && equals(reason, "max_output_tokens")) {
                return s->audio_finished ? QR_IGNORE : QR_FINISH;
            }
            s->has_audio = false;
            return QR_MUTE;
        }
        if (allowed && equals(status, "completed")) {
            qr_action_t action = completed_tools(s, response);
            if (action != QR_IGNORE) {
                s->tools_allowed = action == QR_TOOLS;
                return action;
            }
        }
        // A tool continuation is sourced but has no permission to call tools
        // or modify a profile. Its acknowledgement ends the listening turn.
        s->followup.tool_reply &= equals(status, "completed");
        s->followup.terminal = true;
        return s->audio_finished ? QR_IGNORE : QR_FINISH;
    }
    if (equals(type, "response.audio_transcript.done") || equals(type, "response.text.done")) {
        event->value = field(root, equals(type, "response.text.done") ? "text" : "transcript");
        if (event->value) {
            s->followup.question = ends_in_question(event->value);
        }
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
        s->has_audio = true;
        return QR_AUDIO;
    }
    return QR_IGNORE;
}

// Reserve even blocked IDs. Keep the current ID protected independently
// of the ring so a burst of blocked starts cannot evict an open turn.
static bool reserve_speech(qr_session_t *s, const char *id, bool *speech_only)
{
    if (!id || !*id || strlen(id) >= sizeof(s->speech_id) || equals(id, s->speech_id)) {
        return false;
    }
    const unsigned count = sizeof(s->recent_speech) / sizeof(s->recent_speech[0]);
    for (unsigned i = 0; i < count; ++i) {
        if (equals(id, s->recent_speech[i])) {
            return false;
        }
    }
    strcpy(s->recent_speech[s->next_speech], id);
    s->next_speech = (s->next_speech + 1) % count;

    // A Bloom hit is ambiguous after eviction. Retain the non-evicting
    // authorization guard without dropping an otherwise valid conversation.
    uint64_t hash = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)id; *p; ++p) {
        hash = (hash ^ *p) * UINT64_C(1099511628211);
    }
    bool fresh = false;
    for (unsigned i = 0; i < 4; ++i, hash >>= 13) {
        uint32_t *word = &s->speech_history[(hash >> 5) & 255];
        uint32_t bit = UINT32_C(1) << (hash & 31);
        fresh |= !(*word & bit);
        *word |= bit;
    }
    *speech_only = !fresh;
    return true;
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
    if (end != json + length || !type || !unique_fields(root)) {
        return QR_INVALID;
    }
    if (equals(type, "error")) {
        return server_error(root);
    }
    if (s->phase == QR_WAIT_CREATED && equals(type, "session.created")) {
        s->phase = QR_SEND_UPDATE;
        return QR_UPDATE;
    }
    if ((s->phase == QR_WAIT_UPDATED || s->phase == QR_READY) && equals(type, "session.updated")) {
        if (!accept_output(s, root)) {
            return QR_INVALID;
        }
        if (s->updated) {
            return QR_IGNORE;
        }
        s->updated = true;
        s->phase = QR_READY;
        return QR_ENABLE;
    }
    if (s->phase == QR_WAIT_WAKE_COMMIT && equals(type, "input_audio_buffer.committed")) {
        // Manual input has no trusted VAD edges. Do not grant a user turn,
        // accept its transcript, or shorten the original listening window.
        s->phase = QR_READY;
        return QR_WAKE_COMMITTED;
    }
    if (s->phase != QR_READY) {
        return QR_IGNORE;
    }
    // Delayed server VAD events must not kill buffered local playback or
    // authorize tool calls. Both edges belong to the protected interval.
    if (equals(type, "input_audio_buffer.speech_started")) {
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "item_id");
        const char *id = item ? cJSON_GetStringValue(item) : ""; // Absent ID is legacy.
        bool speech_only = false;
        if (item && !reserve_speech(s, id, &speech_only)) {
            return QR_IGNORE;
        }
        if (s->input_blocked || s->followup.hold_uplink || s->wake_response) {
            return QR_IGNORE;
        }
        if (speech_only && (s->speaking || s->user_turn || s->active || s->tools_allowed ||
                            s->awaiting_reply || s->wake_response)) {
            return QR_IGNORE; // An ambiguous start cannot displace an existing turn.
        }
        strcpy(s->speech_id, id);
        s->speech_only = speech_only;
        s->followup = (qr_followup_t){0};
        s->has_audio = false;
        s->asr = item ? QR_ASR_STARTED : QR_ASR_NONE;
#ifdef QR_SCRIPT_SKILLS
        s->skill_authorized = false;
#endif
        s->turn_completed = false;
        // VAD owns turn transitions. A late response.cancel has no target
        // response ID and could cancel the next turn or raise a server error.
        bool interrupted = s->active && !s->silent_wake;
        s->silent_wake = false;
        s->active = false;
        s->speaking = true;
        s->user_turn = false;
        s->awaiting_reply = false;
        s->tools_allowed = false;
        s->call_count = 0;
        return interrupted ? QR_BARGE : QR_MUTE;
    }
    if (equals(type, "input_audio_buffer.speech_stopped") && s->speaking) {
        bool same = s->speech_id[0] ? equals(field(root, "item_id"), s->speech_id)
                                    : !cJSON_GetObjectItemCaseSensitive(root, "item_id");
        if (!same) {
            return QR_IGNORE; // Preserve the open input, including its ASR gate.
        }
        if (s->input_blocked) {
            s->asr = QR_ASR_NONE;
            return QR_IGNORE;
        }
        s->speaking = false;
        bool retracted = cJSON_GetObjectItemCaseSensitive(root, "reason") != NULL;
        bool paired = !retracted && s->asr == QR_ASR_STARTED;
        s->asr = paired && !s->speech_only ? QR_ASR_STOPPED : QR_ASR_NONE;
#ifdef QR_SCRIPT_SKILLS
        s->skill_authorized = s->asr == QR_ASR_STOPPED;
#endif
        // Legacy events lack an ID, but an explicit retraction still applies.
        s->user_turn = paired || (!retracted && !s->speech_id[0]);
        if (s->user_turn) {
            s->retired_create = false;
            s->wait_for_speech = false;
        }
        return QR_SPEECH_END;
    }
    if (equals(type, "input_audio_buffer.committed")) {
        if (s->asr == QR_ASR_STOPPED && equals(field(root, "item_id"), s->speech_id)) {
            s->asr = s->input_blocked ? QR_ASR_NONE : QR_ASR_COMMITTED;
        }
        return QR_IGNORE;
    }
    if (equals(type, "input_audio_buffer.cleared") ||
        (equals(type, "conversation.item.deleted") && equals(field(root, "item_id"), s->speech_id))) {
#ifdef QR_SCRIPT_SKILLS
        s->skill_authorized = false;
#endif
        s->asr = QR_ASR_NONE;
        return QR_IGNORE;
    }
    if (equals(type, "conversation.item.input_audio_transcription.completed")) {
        // ASR can finish after response.created has muted the microphone.
        // Its own accepted, unblocked input item is the authorization.
        if (s->asr != QR_ASR_COMMITTED || !equals(field(root, "item_id"), s->speech_id)) {
            return QR_IGNORE;
        }
        s->asr = QR_ASR_NONE;
        if (!optional_string(root, "role", "user") || !optional_string(root, "status", "completed") ||
            cJSON_GetObjectItemCaseSensitive(root, "error")) {
            return QR_IGNORE;
        }
        event->value = field(root, "transcript");
        if (!event->value || !*event->value) {
            return QR_IGNORE;
        }
        s->asr = QR_ASR_ACCEPTED;
        return QR_USER_TEXT;
    }
    if (equals(type, "conversation.item.input_audio_transcription.failed")) {
        if (equals(field(root, "item_id"), s->speech_id)) {
            s->asr = QR_ASR_NONE;
        }
        return QR_TRANSCRIPTION_ERROR;
    }
    bool silent = s->silent_wake;
    qr_action_t action = response_event(s, root, type, event);
    if (silent) {
        event->silent = true;
        // Preserve ordinary response validation for the cache collector,
        // without arming a follow-up window or publishing playback state.
        s->followup = (qr_followup_t){0};
        if (!s->active && !s->wake_response) {
            s->silent_wake = false;
        }
    }
    return action;
}

void qr_event_free(qr_event_t *event)
{
    cJSON_Delete(event->root);
    *event = (qr_event_t){0};
}

// SPDX-License-Identifier: Apache-2.0
#include "qr_protocol.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "s31_json.h"

enum { WS_CONT = 0, WS_TEXT = 1, WS_CONTROL = 8, JSON_DEPTH_LIMIT = 16, JSON_NODE_LIMIT = 1024 };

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
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    if (s->farewell_deadline_us) {
        f->hold_uplink = true;
        return;
    }
#endif
    // Tool output must be acknowledged before the microphone can resume.
    f->hold_uplink = !d->awake || s->awaiting_reply;
    if (!d->awake || !listening) {
        return;
    }
    bool answering = s->user_turn || (s->active && !s->silent_wake) || s->tools_allowed ||
                     s->awaiting_reply || s->voice_pending || f->terminal;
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
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    unsigned ordinary = d->idle_seconds ? d->idle_seconds : 15;
    d->followup_deadline_us = now_us + (f->question ? 30 : f->light_ok ? 8 : ordinary) * 1000000LL;
#else
    d->followup_deadline_us = now_us + (f->question ? 30000000LL :
                                       f->light_ok ? 3000000LL : 8000000LL);
#endif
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

void qr_session_reset(qr_session_t *s)
{
    memset(s, 0, sizeof(*s));
    s->output_hz = QR_OUTPUT_HZ;
}

void qr_session_update_sent(qr_session_t *s)
{
    if (s->phase == QR_SEND_UPDATE) {
        s->phase = QR_WAIT_UPDATED;
    }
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
static void parse_arguments(const qr_session_t *s, qr_call_t *call, const char *name, const char *args)
{
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    if (equals(name, "memory_manage") || equals(name, "set_volume")) {
        if (qr_action_parse(&call->action, name, args)) call->kind = QR_ACTION;
        return;
    }
#endif
#if defined(S31_WAVE3) && S31_WAVE3 == 1
    // Dynamic manifests validate the original tokens with the same strict
    // JSON parser and tighter depth/node limits. Parse each payload once.
    if (!equals(name, "end_conversation") && !equals(name, "set_light")) {
        if (qr_skill_parse(&s->skills, name, args, &call->skill)) call->kind = QR_SKILL;
        return;
    }
#else
    (void)s;
#endif
    if (!args || strlen(args) > 256) {
        return;
    }
    cJSON *object = s31_json_parse(args, strlen(args), 256, JSON_DEPTH_LIMIT, 64);
    bool valid = cJSON_IsObject(object);
    cJSON_Delete(object);
    if (!valid) return;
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
#if defined(QR_SCRIPT_SKILLS) && (!defined(S31_WAVE3) || S31_WAVE3 != 1)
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

// A ring eviction may never restore permission to execute a call.
static bool reserve_id(uint32_t history[256], const char *id)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)id; *p; ++p) {
        hash = (hash ^ *p) * UINT64_C(1099511628211);
    }
    bool fresh = false;
    for (unsigned i = 0; i < 4; ++i, hash >>= 13) {
        uint32_t *word = &history[(hash >> 5) & 255];
        uint32_t bit = UINT32_C(1) << (hash & 31);
        fresh |= !(*word & bit);
        *word |= bit;
    }
    return fresh;
}

static bool stage_call(qr_session_t *s, const cJSON *item, bool final)
{
    const char *id = field(item, "call_id");
    if (!unique_fields(item) || !id || !*id || strlen(id) >= QR_ID_CAP ||
        id[strspn(id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")]) {
        return false;
    }
    qr_call_t call = {0};
    strcpy(call.id, id);
    if (!cJSON_GetObjectItemCaseSensitive(item, "status") || equals(field(item, "status"), "completed")) {
        parse_arguments(s, &call, field(item, "name"), field(item, "arguments"));
    }
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    else {
        qr_action_parse(&call.action, field(item, "name"), NULL);
    }
    call.in_output = final;
#else
    (void)final;
#endif
    for (unsigned i = 0; i < s->call_count; ++i) {
        qr_call_t *old = &s->calls[i];
        if (equals(id, old->id)) {
            // The streamed event and final output may contain the same call.
            bool same = old->kind == call.kind && old->red == call.red &&
                        old->green == call.green && old->blue == call.blue;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
            if (old->action.type || call.action.type) {
                same &= qr_action_equal(&old->action, &call.action) && !(final && old->in_output);
                if (!same) s->ambiguous_batch = true;
                old->in_output |= final;
            }
#endif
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
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    if (s->history && !reserve_id(s->history->calls, id) && call.kind == QR_ACTION) {
        call.kind = QR_REJECT;
    }
#endif
    for (unsigned i = 0; i < sizeof(s->seen) / sizeof(s->seen[0]); ++i) {
        if (equals(id, s->seen[i])) {
            call.kind = QR_REJECT;
            s->calls[s->call_count++] = call;
            return true;
        }
    }
    // Reserve even a cancelled or invalid call so a later response cannot
    // reuse the ID with a different payload.
    if (!reserve_id(s->call_history, id)) call.kind = QR_REJECT;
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
        if (equals(field(item, "type"), "function_call") && !stage_call(s, item, true)) {
            return QR_INVALID;
        }
    }
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    unsigned memories = 0, volumes = 0;
    for (unsigned i = 0; i < s->call_count; ++i) {
        const qr_call_t *call = &s->calls[i];
        memories += call->action.type == QR_ACTION_MEMORY;
        volumes += call->action.type == QR_ACTION_VOLUME;
        // Some servers omit output altogether. An explicit final list,
        // however, must corroborate every streamed mutation.
        if (output && call->action.type && !call->in_output) s->grant.authorized = false;
    }
    if (memories > 1 || volumes > 1 || s->ambiguous_batch) {
        s->grant.authorized = false;
        // Reject the whole ambiguous batch, retaining stop precedence.
        for (unsigned i = 0; i < s->call_count; ++i) {
            if (s->calls[i].kind != QR_END) s->calls[i].kind = QR_REJECT;
        }
    }
    s->sealed_count = memories || volumes ? s->call_count : 0;
#endif
    for (unsigned i = 0; i < s->call_count; ++i) {
        if (s->calls[i].kind == QR_END) {
#if defined(S31_WAVE4) && S31_WAVE4 == 1
            s->grant.authorized = false;
            s->sealed_count = 0;
            if (i) s->calls[0] = s->calls[i];
#endif
            s->call_count = 0;
            return QR_SLEEP; // stop takes precedence over other commands
        }
    }
    return s->call_count ? QR_TOOLS : QR_IGNORE;
}

bool qr_tools_take(qr_session_t *s, qr_tool_batch_t *batch)
{
    if (!s->call_count || s->call_count > QR_CALL_LIMIT || s->active || s->voice_pending ||
        !s->tools_allowed || !s->turn_completed) return false;
    batch->count = s->call_count;
    memcpy(batch->calls, s->calls, batch->count * sizeof(*batch->calls));
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    batch->grant = s->grant;
    batch->grant.authorized &= s->history && (s->asr == QR_ASR_COMMITTED || s->asr == QR_ASR_ACCEPTED);
#endif
#if defined(S31_WAVE3) && S31_WAVE3 == 1
    for (unsigned i = 0; i < batch->count; ++i) {
        qr_call_t *call = &batch->calls[i];
        if (call->kind == QR_SKILL && (call->skill.set.snapshot != s->skills.snapshot ||
                                      call->skill.set.offered != s->skills.offered)) {
            call->kind = QR_REJECT;
        }
    }
#endif
    batch->authorized = false;
#ifdef QR_SCRIPT_SKILLS
    batch->authorized = s->skill_authorized;
    s->skill_authorized = false;
#endif
    s->tools_allowed = false;
    s->call_count = 0;
    return true;
}

bool qr_tool_run(const qr_call_t *call, bool authorized, bool (*light)(uint8_t, uint8_t, uint8_t),
                 char result[QR_RESULT_CAP])
{
    if (call->kind == QR_LIGHT) {
        bool ok = light && light(call->red, call->green, call->blue);
        strcpy(result, ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"light unavailable\"}");
        return ok;
    }
#ifdef QR_SCRIPT_SKILLS
    if (call->kind == QR_SKILL) {
        if (!authorized) {
            strcpy(result, "{\"ok\":false,\"error\":\"fresh voice input required\"}");
        } else {
            result[0] = 0;
            qr_skill_invoke(&call->skill, light, result, QR_RESULT_CAP);
            if (!result[0] || !memchr(result, 0, QR_RESULT_CAP)) {
                strcpy(result, "{\"ok\":false,\"error\":\"skill_failed\"}");
            }
        }
        return false;
    }
#else
    (void)authorized;
#endif
    strcpy(result, "{\"ok\":false,\"error\":\"invalid or repeated request\"}");
    return false;
}

size_t qr_tool_encode(const qr_call_t *call, const char *result, char *reply, size_t cap)
{
    if (cap < QR_REPLY_CAP) return 0;
    int n = snprintf(reply, cap, "{\"type\":\"conversation.item.create\",\"item\":{"
                     "\"type\":\"function_call_output\",\"call_id\":\"%s\",\"output\":", call->id);
    if (n <= 0 || n >= QR_REPLY_CAP - 2) return 0;
    // Stack reference only. The bounded result belongs to the job until TX retires.
    cJSON output = {.type = cJSON_String | cJSON_IsReference, .valuestring = (char *)result};
    if (!cJSON_PrintPreallocated(&output, reply + n, QR_REPLY_CAP - n - 2, false)) return 0;
    size_t used = strlen(reply);
    memcpy(reply + used, "}}", 3);
    return used + 2;
}

#if defined(S31_WAVE4) && S31_WAVE4 == 1
bool qr_farewell_start(qr_session_t *s, int64_t now_us)
{
    if (s->has_audio || s->farewell_deadline_us || !s->turn_completed || s->calls[0].kind != QR_END) {
        return false;
    }
    s->farewell_deadline_us = now_us + 8000000LL;
    s->awaiting_reply = true;
    s->wait_for_speech = true; // Only a packet captured after TX's create can clear this.
    s->followup = (qr_followup_t){.hold_uplink = true};
    s->turn_completed = false;
    s->asr = QR_ASR_NONE;
    return true;
}

bool qr_farewell_finished(const qr_session_t *s, int64_t now_us, bool drained)
{
    return s->farewell_deadline_us && (now_us >= s->farewell_deadline_us ||
           (!s->awaiting_reply && (!s->active || s->audio_finished) && (!s->has_audio || drained)));
}

bool qr_farewell_transmit(const qr_call_t *end, char *scratch, size_t cap,
                          bool (*send)(void *, const char *, size_t, bool), void *ctx)
{
    static const char lock[] = "{\"type\":\"session.update\",\"session\":{\"turn_detection\":null,\"tools\":[]}}";
    static const char output[] = "已准备待机。请结合当前人设和刚才的语境，用一句简短自然的话向用户道别，"
                                 "不套固定模板、不追问、不声称断电、不再调用工具。";
    static const char create[] = "{\"type\":\"response.create\"}";
    size_t n = qr_tool_encode(end, output, scratch, cap);
    return n && send(ctx, lock, sizeof(lock) - 1, false) && send(ctx, scratch, n, false) &&
           send(ctx, create, sizeof(create) - 1, true);
}
#endif

#ifndef ESP_PLATFORM
bool qr_dispatch_tools(qr_session_t *s, bool (*light)(uint8_t, uint8_t, uint8_t),
                       bool (*send)(void *, const char *, size_t), void *ctx)
{
    qr_tool_batch_t batch;
    if (!qr_tools_take(s, &batch)) return false;
    bool all_ok = true;
    for (unsigned i = 0; i < batch.count; ++i) {
        char result[QR_RESULT_CAP], reply[QR_REPLY_CAP];
        all_ok &= qr_tool_run(&batch.calls[i], batch.authorized, light, result);
        size_t n = qr_tool_encode(&batch.calls[i], result, reply, sizeof(reply));
        if (!n || !send(ctx, reply, n)) return false;
    }
    static const char resume[] = "{\"type\":\"response.create\"}";
    s->awaiting_reply = send(ctx, resume, sizeof(resume) - 1);
    s->followup.light_ok = all_ok && s->awaiting_reply;
    return s->awaiting_reply;
}
#endif

// Only log identifiers and a short, single-line diagnostic. Never echo
// reflected credentials, header values or an entire error object.
static const char *error_text(const char *s, bool message, char out[65])
{
    if (!s || !*s) return "-";
    size_t n = 0;
    for (; *s && n < 64; ++s) {
        unsigned char c = *s;
        if (message && (c == '\r' || c == '\n' || c == ':' || c == '=')) break;
        if (message && (c < ' ' || c > '~')) continue;
        if (!strncasecmp(s, "sk-", 3) || !strncasecmp(s, "sk_", 3) ||
            !strncasecmp(s, "eyJ", 3)) return "[redacted]";
        if (!message) {
            if (!isalnum(c) && c != '_' && c != '-' && c != '.') return "[redacted]";
        } else {
            static const char *const sensitive[] = {
                "authorization", "bearer", "basic ", "cookie", "password", "secret",
                "token", "api_key", "api-key", "api key", "apikey", "header",
            };
            for (size_t i = 0; i < sizeof(sensitive) / sizeof(sensitive[0]); ++i) {
                if (!strncasecmp(s, sensitive[i], strlen(sensitive[i]))) return "[redacted]";
            }
        }
        out[n++] = c;
    }
    out[n] = 0;
    return n ? out : "-";
}

static void log_server_error(const cJSON *err, const char *source)
{
    char code[65], type[65], message[65];
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(err, "code");
    const char *label = error_text(cJSON_GetStringValue(id), false, code);
    if (cJSON_IsNumber(id)) {
        snprintf(code, sizeof(code), "%d", id->valueint);
        label = code;
    }
    ESP_LOGW("qwen_ws", "DashScope %s code=%s type=%s message=%s", source,
             label,
             error_text(field(err, "type"), false, type),
             error_text(field(err, "message"), true, message));
}

static qr_action_t server_error(const cJSON *root)
{
    const cJSON *err = cJSON_GetObjectItemCaseSensitive(root, "error");
    log_server_error(err, "error");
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
    // DashScope can omit both identifiers when cancellation races response creation or completion.
    const char *message = field(err, "message");
    static const char prefix[] = "Cannot cancel response";
    if ((id && !strncmp(id, "qr_cancel_", 10)) || equals(code, "response_cancel_not_active") ||
        (message && (!strncmp(message, prefix, sizeof(prefix) - 1) || strstr(message, "no active response")))) {
        return QR_IGNORE;
    }
    return QR_SERVER_ERROR;
}

bool qr_session_interrupt(qr_session_t *s)
{
    bool cancel = s->active;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    s->grant.authorized = false;
    s->sealed_count = 0;
#endif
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
    s->voice_pending = false;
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
        if (s->voice_pending || (s->speaking && s->speech_id[0]) || s->wait_for_speech ||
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
#if defined(S31_WAVE4) && S31_WAVE4 == 1
            .guard_end = s->awaiting_reply && s->followup.guard_end,
#endif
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
        if (!s->active && equals(id, s->response_id) && equals(type, "response.done") &&
            (s->voice_pending || s->turn_completed)) {
            const char *status = field(response, "status");
            event->revoke_tools = equals(status, "cancelled") || equals(status, "canceled") ||
                                  equals(status, "incomplete") || equals(status, "failed");
        }
        return QR_IGNORE;
    }
    bool accept_calls = s->tools_allowed;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    accept_calls |= s->followup.guard_end;
#endif
    if (equals(type, "response.function_call_arguments.done")) {
        return !accept_calls || stage_call(s, root, false) ? QR_IGNORE : QR_INVALID;
    }
    if (equals(type, "response.done")) {
        s->active = false;
        bool allowed = s->tools_allowed;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        s->followup.guard_end = false;
#endif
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
            const cJSON *details = cJSON_GetObjectItemCaseSensitive(response, "status_details");
            log_server_error(cJSON_GetObjectItemCaseSensitive(details, "error"), "response.done/failed");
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
        if (accept_calls && equals(status, "completed")) {
            qr_action_t action = completed_tools(s, response);
#if defined(S31_WAVE4) && S31_WAVE4 == 1
            if (!allowed) {
                // A strict acknowledgement may request A2's natural farewell.
                // Never dispatch the remaining commands or start a second tool job.
                if (action == QR_SLEEP) s->turn_completed = true;
                if (action == QR_TOOLS) {
                    s->call_count = s->sealed_count = 0;
                    action = QR_IGNORE;
                }
            }
#endif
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
    *speech_only = !reserve_id(s->speech_history, id);
    return true;
}

static qr_action_t session_event(qr_session_t *s, const cJSON *root, const char *type, qr_event_t *event)
{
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
                            s->awaiting_reply || s->voice_pending || s->wake_response)) {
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
        s->voice_pending = false;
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
        event->revoke_tools = true;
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

#if defined(S31_WAVE4) && S31_WAVE4 == 1
// Once sealed, a retry may corroborate the same commands but cannot
// introduce, replace or retract a mutation while the worker is pending.
static bool same_retry(const qr_session_t *s, const cJSON *root, const cJSON *response, bool final)
{
    const cJSON *output = cJSON_GetObjectItemCaseSensitive(response, "output");
    if (final) {
        if (!equals(field(response, "status"), "completed")) return false;
        if (!output) return true;
        if (!cJSON_IsArray(output)) return false;
    }
    bool found[QR_CALL_LIMIT] = {0};
    for (const cJSON *entry = final ? output->child : root; entry; entry = entry->next) {
        if (final && !equals(field(entry, "type"), "function_call")) continue;
        const char *id = field(entry, "call_id");
        unsigned i = 0;
        while (i < s->sealed_count && !equals(id, s->calls[i].id)) ++i;
        if (i == s->sealed_count || found[i]) return false;
        found[i] = true;
        qr_tool_action_t retry;
        bool valid = qr_action_parse(&retry, field(entry, "name"), field(entry, "arguments"));
        if (retry.type || s->calls[i].action.type) {
            if (!valid || !optional_string(entry, "status", "completed") ||
                !qr_action_equal(&retry, &s->calls[i].action)) return false;
        }
    }
    for (unsigned i = 0; final && i < s->sealed_count; ++i) {
        if (s->calls[i].action.type && !found[i]) return false;
    }
    return true;
}

// The base parser also supports unidentified legacy speech, greetings and
// continuations. A mutation gets a narrower, one-way grant. Reserve IDs
// even on ignored and out-of-order packets, across reconnects of this wake.
static qr_action_t guarded_event(qr_session_t *s, const cJSON *root, const char *type, qr_event_t *event)
{
    if (s->farewell_deadline_us) {
        // No late input, ASR, session updates, additional creates or new grants.
        if (equals(type, "error")) return server_error(root);
        if (strncmp(type, "response.", sizeof("response.") - 1) ||
            (equals(type, "response.created") && !s->awaiting_reply)) return QR_IGNORE;
        qr_action_t action = response_event(s, root, type, event);
        s->followup.hold_uplink = true;
        return action;
    }
    qr_action_history_t *history = s->history;
    const cJSON *response = cJSON_GetObjectItemCaseSensitive(root, "response");
    const char *rid = response ? field(response, "id") : field(root, "response_id");
    const char *item = field(root, "item_id");
    bool input = !strncmp(type, "input_audio_buffer.", sizeof("input_audio_buffer.") - 1) ||
                 !strncmp(type, "conversation.item.input_audio_transcription.",
                          sizeof("conversation.item.input_audio_transcription.") - 1) ||
                 equals(type, "conversation.item.deleted");
    bool fresh_input = history && input && item && *item && reserve_id(history->inputs, item);
    bool fresh_response = history && rid && *rid && reserve_id(history->responses, rid);
    bool matched = item && *item && equals(item, s->speech_id);
    bool stopped = s->asr == QR_ASR_STOPPED;
    bool committed = s->asr == QR_ASR_COMMITTED || s->asr == QR_ASR_ACCEPTED;
    bool user = s->user_turn && !s->awaiting_reply && !s->wake_response && !s->silent_wake;
    bool same = equals(rid, s->response_id) || equals(field(root, "response_id"), s->response_id);
    bool final = equals(type, "response.done");
    bool streamed = equals(type, "response.function_call_arguments.done");
    bool conflict = same && s->grant.authorized && s->sealed_count && !s->active &&
                    (final || streamed) && !same_retry(s, root, response, final);
    qr_action_t action = session_event(s, root, type, event);
    event->revoke_tools |= conflict;
    if (s->speaking && (action == QR_MUTE || action == QR_BARGE)) {
        s->sealed_count = 0;
        s->action_deadline_us = 0;
        s->grant.authorized = fresh_input && !s->speech_only && s->asr == QR_ASR_STARTED &&
                              !cJSON_GetObjectItemCaseSensitive(root, "error") &&
                              !cJSON_GetObjectItemCaseSensitive(root, "reason");
    } else if (action == QR_SPEECH_END) {
        s->grant.authorized &= s->asr == QR_ASR_STOPPED;
    } else if (action == QR_BEGIN) {
        s->sealed_count = 0;
        s->ambiguous_batch = false;
        s->grant.authorized &= fresh_response && committed && user && s->tools_allowed;
    }
    if ((action == QR_BEGIN || (same && (final || streamed || equals(type, "response.created")))) &&
        (!rid || !optional_string(root, "response_id", rid) ||
         !optional_string(root, "input_item_id", s->speech_id) ||
         !optional_string(response, "input_item_id", s->speech_id))) {
        s->grant.authorized = false;
    }
    if (event->revoke_tools || action == QR_INVALID ||
        (action == QR_TRANSCRIPTION_ERROR && (matched || !item || !*item)) ||
        (matched && equals(type, "input_audio_buffer.committed") &&
         ((!stopped && !committed) || cJSON_GetObjectItemCaseSensitive(root, "error") ||
          cJSON_GetObjectItemCaseSensitive(root, "reason") || !optional_string(root, "status", "completed"))) ||
        (matched && equals(type, "input_audio_buffer.speech_stopped") &&
         (cJSON_GetObjectItemCaseSensitive(root, "reason") || cJSON_GetObjectItemCaseSensitive(root, "error"))) ||
        (matched && equals(type, "conversation.item.input_audio_transcription.completed") &&
         (s->asr != QR_ASR_ACCEPTED || !optional_string(root, "role", "user") ||
          !optional_string(root, "status", "completed") || cJSON_GetObjectItemCaseSensitive(root, "error") ||
          !field(root, "transcript") || !*field(root, "transcript")))) {
        s->grant.authorized = false;
    }
    if (history) {
        // stage_call already reserved accepted IDs. Also burn those from
        // hidden, cancelled, early and stale responses that it did not see.
        const char *id = field(root, "call_id");
        if (id && streamed) reserve_id(history->calls, id);
        if (final) {
            const cJSON *entry;
            cJSON_ArrayForEach(entry, cJSON_GetObjectItemCaseSensitive(response, "output")) {
                id = field(entry, "call_id");
                if (id) reserve_id(history->calls, id);
            }
        }
    }
    return action;
}
#endif

qr_action_t qr_session_receive(qr_session_t *s, const char *json, size_t length, qr_event_t *event)
{
    *event = (qr_event_t){0};
    const cJSON *root = event->root = s31_json_parse(json, length, QR_MESSAGE_MAX,
                                                      JSON_DEPTH_LIMIT, JSON_NODE_LIMIT);
    if (!unique_fields(root)) return QR_INVALID;
    const char *type = field(root, "type");
    if (!type) return QR_INVALID;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    return guarded_event(s, root, type, event);
#else
    return session_event(s, root, type, event);
#endif
}

void qr_event_free(qr_event_t *event)
{
    cJSON_Delete(event->root);
    *event = (qr_event_t){0};
}

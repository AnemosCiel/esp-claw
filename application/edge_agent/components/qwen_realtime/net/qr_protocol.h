// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include "qr_tool_action.h"
#endif
#ifdef QR_SCRIPT_SKILLS
#include "qr_skills.h"
#endif

// Session reset and the outbound format must agree on the default sample rate.
#define QR_OUTPUT_HZ 24000u
enum { QR_MESSAGE_MAX = 64 * 1024, QR_CALL_LIMIT = 4, QR_ID_CAP = 96 };

// PSRAM scratch for the double-encoded profile, guidance and tool schemas.
enum { QR_UPDATE_CAP = 24 * 1024 };

// Owned by RX across WSS reconnects. Nothing except a local wake can reopen it.
typedef struct {
    int64_t last_activity_us;
    int64_t speech_deadline_us;
    int64_t followup_deadline_us; // Absolute across WSS retries. Zero uses the normal 30 s guard.
    bool awake;
    bool initial_window;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    uint8_t idle_seconds; // Ordinary answers only. Set from the per-wake snapshot.
#endif
} qr_dialog_t;

void qr_dialog_wake(qr_dialog_t *dialog, int64_t now_us);
void qr_dialog_speech_end(qr_dialog_t *dialog, int64_t now_us);
bool qr_dialog_poll(qr_dialog_t *dialog, int64_t now_us, bool speaking, bool playing);

typedef struct {
    size_t used;
    int frame_length;
    int frame_received;
    int opcode;
    bool fin;
    bool continuation;
} qr_fragment_t;

typedef enum { QR_MORE, QR_COMPLETE, QR_DROP } qr_piece_result_t;

/* One logical text message may span both RFC 6455 frames and client I/O chunks.
 * dst holds QR_MESSAGE_MAX+1 bytes. Only QR_COMPLETE exposes a C string. */
qr_piece_result_t qr_fragment_push(qr_fragment_t *s, char *dst, int opcode, bool fin,
                                   int offset, int total, const char *data, int count);

typedef struct {
    char id[QR_ID_CAP];
    enum { QR_REJECT, QR_LIGHT, QR_END, QR_SKILL,
#if defined(S31_WAVE4) && S31_WAVE4 == 1
           QR_ACTION,
#endif
    } kind;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    qr_tool_action_t action;
    bool in_output;
#endif
    uint8_t red, green, blue;
#ifdef QR_SCRIPT_SKILLS
    qr_skill_call_t skill;
#endif
} qr_call_t;

// RX-only. The listening policy never retains transcript text.
typedef struct {
    bool question;
    bool light_ok;
    bool tool_reply;
    bool terminal;
    bool hold_uplink;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    bool guard_end; // Only the next strict acknowledgement can end the conversation.
#endif
} qr_followup_t;

typedef struct {
    enum { QR_WAIT_CREATED, QR_SEND_UPDATE, QR_WAIT_UPDATED, QR_WAIT_WAKE_COMMIT, QR_READY } phase;
    unsigned output_hz;
    bool updated;
    bool awaiting_reply;
    bool voice_pending; // A consumed tool batch has not requested its continuation yet.
    bool wake_response; // Manual response.create while the real mic is still gated.
    bool silent_wake; // Pending or active cache refresh, never a foreground reply.
    bool retired_create; // Cancel crossed an unacknowledged manual request.
    char silent_id[QR_ID_CAP]; // Keep retired refresh IDs out of all subsequent turns.
    bool input_blocked; // RX snapshot for this packet, including its arrival time.
    bool wait_for_speech; // Reject unsourced continuations after a local stop.
    char speech_id[QR_ID_CAP];
    enum { QR_ASR_NONE, QR_ASR_STARTED, QR_ASR_STOPPED, QR_ASR_COMMITTED, QR_ASR_ACCEPTED } asr;
    bool turn_completed;
    // Exact matches suppress recent replays. Bloom-only matches can still
    // converse when idle but may never authorize tools or profile writes.
    char recent_speech[16][QR_ID_CAP];
    unsigned next_speech;
    uint32_t speech_history[256];
    bool speech_only;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    qr_action_history_t *history; // Borrowed from the wake. NULL for prefetch.
    qr_action_grant_t grant;
    unsigned sealed_count; // RX retains calls[] to check retries after response.done.
    bool ambiguous_batch;
    int64_t action_deadline_us;
    int64_t farewell_deadline_us; // Nonzero until teardown, never extended by packets.
#endif
    bool active;
    bool audio_finished;
    bool has_audio;
    qr_followup_t followup;
    bool speaking;
    bool user_turn;
    bool tools_allowed;
#ifdef QR_SCRIPT_SKILLS
    bool skill_authorized; // Fresh, identified VAD pair, independent of ASR timing.
#if defined(S31_WAVE3) && S31_WAVE3 == 1
    qr_skill_set_t skills; // Borrows the real wake's immutable snapshot.
#endif
#ifndef ESP_PLATFORM
    char *tool_scratch; // Legacy source compatibility for the synchronous harness.
#endif
#endif
    char response_id[QR_ID_CAP];
    char recent_responses[8][QR_ID_CAP];
    unsigned next_response;
    qr_call_t calls[QR_CALL_LIMIT];
    unsigned call_count;
    // Preserve IDs across turns but never across a new authenticated session.
    char seen[16][QR_ID_CAP];
    uint32_t call_history[256];
    unsigned next_id;
} qr_session_t;

typedef enum {
    QR_IGNORE, QR_INVALID, QR_UPDATE, QR_ENABLE, QR_WAKE_COMMITTED, QR_BEGIN, QR_AUDIO, QR_FINISH,
    QR_MUTE, QR_BARGE, QR_USER_TEXT, QR_ASSISTANT_TEXT, QR_SERVER_ERROR,
    QR_AUTH_ERROR, QR_LIMIT_ERROR, QR_TRANSCRIPTION_ERROR, QR_SPEECH_END, QR_TOOLS, QR_SLEEP,
} qr_action_t;

typedef struct {
    enum { QR_STOP_NONE, QR_STOP_CANCELLED, QR_STOP_INCOMPLETE } server_stop;
    const char *stop_reason; // Fixed local label, never a server string.
    bool revoke_tools; // The server withdrew this input or completed response.
    bool greeting; // QR_BEGIN sourced by the one manual wake request.
    bool silent; // This response event belongs to the refresh, including its terminal event.
    void *root;
    const char *value;
} qr_event_t;

/* All non-NULL values in the event are borrowed until qr_event_free(). */
qr_action_t qr_session_receive(qr_session_t *s, const char *json, size_t length, qr_event_t *event);
void qr_event_free(qr_event_t *event);
void qr_session_update_sent(qr_session_t *s);
void qr_session_reset(qr_session_t *s);

/* Call after each packet (listening=false) and during physical drain checks.
 * Only a completed reply AND an open mic gate can start the next window.
 * Publish followup.hold_uplink to TX before releasing the pending packet. */
void qr_dialog_settle(qr_dialog_t *d, qr_session_t *s, bool listening, int64_t now_us);

/* Invalidate a reply and its staged commands. True authorizes one cancel request. */
bool qr_session_interrupt(qr_session_t *s);

// The voice job retains the immutable registry snapshot borrowed by calls.
typedef struct {
    qr_call_t calls[QR_CALL_LIMIT];
    unsigned count;
    bool authorized;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    qr_action_grant_t grant;
#endif
} qr_tool_batch_t;

#ifdef QR_SCRIPT_SKILLS
enum { QR_RESULT_CAP = QR_SKILL_OUTPUT_CAP };
#else
enum { QR_RESULT_CAP = 96 };
#endif
#if defined(S31_WAVE3) && S31_WAVE3 == 1
// Inner results are compact JSON with no raw control bytes. Outer encoding
// can at most double their length by escaping quotes and backslashes.
enum { QR_REPLY_CAP = 2 * QR_RESULT_CAP + QR_ID_CAP + 128 };
#else
enum { QR_REPLY_CAP = 6 * QR_RESULT_CAP + QR_ID_CAP + 128 };
#endif
bool qr_tools_take(qr_session_t *s, qr_tool_batch_t *batch);
// The return value means a successful built-in light, for follow-up timing only.
bool qr_tool_run(const qr_call_t *call, bool authorized, bool (*light)(uint8_t, uint8_t, uint8_t),
                 char result[QR_RESULT_CAP]);
size_t qr_tool_encode(const qr_call_t *call, const char *result, char *reply, size_t cap);

#if defined(S31_WAVE4) && S31_WAVE4 == 1
// RX arms once on QR_SLEEP without audio. calls[0] stays frozen until TX joins.
bool qr_farewell_start(qr_session_t *s, int64_t now_us);
bool qr_farewell_finished(const qr_session_t *s, int64_t now_us, bool drained);
bool qr_farewell_transmit(const qr_call_t *end, char *scratch, size_t cap,
                          bool (*send)(void *, const char *, size_t, bool), void *ctx);
#endif

#ifndef ESP_PLATFORM
// Synchronous regression harness. Production uses the voice and TX workers.
bool qr_dispatch_tools(qr_session_t *s, bool (*light)(uint8_t, uint8_t, uint8_t),
                       bool (*send)(void *, const char *, size_t), void *ctx);
#endif

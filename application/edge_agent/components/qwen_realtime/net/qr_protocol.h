// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "qr_profile.h"
#ifdef QR_SCRIPT_SKILLS
#include "qr_skills.h"
#endif

// Includes a JSON-encoded profile inside the instructions string (up to 4x
// expansion for quotes/backslashes) and tools.
enum { QR_MESSAGE_MAX = 64 * 1024, QR_CALL_LIMIT = 4, QR_ID_CAP = 96 };
#ifdef QR_SCRIPT_SKILLS
enum { QR_UPDATE_CAP = 8192 + 4096 + 512 }; // Tool schemas and persona guidance.
#else
enum { QR_UPDATE_CAP = 8192 };
#endif

// Owned by RX across WSS reconnects. Nothing except a local wake can reopen it.
typedef struct {
    int64_t last_activity_us;
    int64_t speech_deadline_us;
    int64_t followup_deadline_us; // Absolute across WSS retries. Zero uses the normal 30 s guard.
    bool awake;
    bool initial_window;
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
    enum { QR_REJECT, QR_LIGHT, QR_END, QR_SKILL } kind;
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
} qr_followup_t;

typedef struct {
    enum { QR_WAIT_CREATED, QR_SEND_UPDATE, QR_WAIT_UPDATED, QR_WAIT_WAKE_COMMIT, QR_READY } phase;
    unsigned output_hz;
    bool updated;
    bool awaiting_reply;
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
    bool active;
    bool audio_finished;
    bool has_audio;
    qr_followup_t followup;
    bool speaking;
    bool user_turn;
    bool tools_allowed;
#ifdef QR_SCRIPT_SKILLS
    bool skill_authorized; // Fresh, identified VAD pair, independent of ASR timing.
    char *tool_scratch; // RX-owned QR_UPDATE_CAP bytes, reused after session setup.
#endif
    char response_id[QR_ID_CAP];
    char recent_responses[8][QR_ID_CAP];
    unsigned next_response;
    qr_call_t calls[QR_CALL_LIMIT];
    unsigned call_count;
    // Preserve IDs across turns but never across a new authenticated session.
    char seen[32][QR_ID_CAP];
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
    bool greeting; // QR_BEGIN sourced by the one manual wake request.
    bool silent; // This response event belongs to the refresh, including its terminal event.
    void *root;
    const char *value;
} qr_event_t;

/* All non-NULL values in the event are borrowed until qr_event_free(). */
qr_action_t qr_session_receive(qr_session_t *s, const char *json, size_t length, qr_event_t *event);
void qr_event_free(qr_event_t *event);
// Manual synthetic wake only. No user context, tools or input transcription.
bool qr_prefetch_update(char *dst, size_t cap, const char *model, const char *voice);
bool qr_session_update(char *dst, size_t cap, const char *model, const char *voice, const char *vad,
                       const qr_profile_t *profile);
bool qr_session_update_context(char *dst, size_t cap, const char *model, const char *voice, const char *vad,
                               const qr_profile_t *profile,
                               const char *prior_user, const char *prior_reply, bool manual);
bool qr_restore_vad(char *dst, size_t cap, const char *vad);
void qr_session_update_sent(qr_session_t *s);
void qr_session_reset(qr_session_t *s);

/* Call after each packet (listening=false) and during physical drain checks.
 * Only a completed reply AND an open mic gate can start the next window.
 * Publish followup.hold_uplink to TX before releasing the pending packet. */
void qr_dialog_settle(qr_dialog_t *d, qr_session_t *s, bool listening, int64_t now_us);

/* Invalidate a reply and its staged commands. True authorizes one cancel request. */
bool qr_session_interrupt(qr_session_t *s);

/* Consume a QR_TOOLS batch exactly once. A QR_SLEEP never waits for a network reply. */
bool qr_dispatch_tools(qr_session_t *s, bool (*light)(uint8_t, uint8_t, uint8_t),
                       bool (*send)(void *, const char *, size_t), void *ctx);

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "qr_profile.h"

// Includes a JSON-encoded profile inside the instructions string (up to 4x
// expansion for quotes/backslashes), the signed enrollment URL and tools.
enum { QR_MESSAGE_MAX = 64 * 1024, QR_UPDATE_CAP = 8192, QR_CALL_LIMIT = 4, QR_ID_CAP = 96 };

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
    enum { QR_REJECT, QR_LIGHT, QR_END } kind;
    uint8_t red, green, blue;
} qr_call_t;

// RX-only. No transcript is retained by the listening policy. A provisional
// command is bound to this WSS turn, unlike the boot-local video preference.
typedef struct {
    enum { QR_KEEP_MODE, QR_VIDEO_MODE, QR_CONTINUOUS_MODE } request;
    bool question;
    bool light_ok;
    bool tool_reply;
    bool terminal;
    bool hold_uplink;
    int64_t asr_until_us;
} qr_followup_t;

typedef struct {
    enum { QR_WAIT_CREATED, QR_SEND_UPDATE, QR_WAIT_UPDATED, QR_READY, QR_BLOCKED } phase;
    bool voiceprint;
    unsigned output_hz;
    bool updated;
    bool registered;
    bool awaiting_reply;
    bool input_blocked; // RX snapshot for this packet, including its arrival time.
    bool wait_for_speech; // Reject unsourced continuations after a local stop.
    char registration_id[QR_ID_CAP];
    char speech_id[QR_ID_CAP];
    enum { QR_ASR_NONE, QR_ASR_STARTED, QR_ASR_STOPPED, QR_ASR_COMMITTED, QR_ASR_ACCEPTED } asr;
    bool turn_completed;
    // Per-WSS replay filter. A collision can only suppress a proposed edit.
    uint32_t speech_history[256];
    bool active;
    bool audio_finished;
    bool has_audio;
    qr_followup_t followup;
    bool speaking;
    bool user_turn;
    bool tools_allowed;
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
    QR_IGNORE, QR_INVALID, QR_UPDATE, QR_ENABLE, QR_BEGIN, QR_AUDIO, QR_FINISH,
    QR_MUTE, QR_BARGE, QR_USER_TEXT, QR_ASSISTANT_TEXT, QR_SERVER_ERROR,
    QR_AUTH_ERROR, QR_LIMIT_ERROR, QR_TRANSCRIPTION_ERROR, QR_SPEECH_END, QR_TOOLS, QR_SLEEP,
    QR_VOICE_ERROR,
} qr_action_t;

typedef struct {
    void *root;
    const char *value;
} qr_event_t;

/* All non-NULL values in the event are borrowed until qr_event_free(). */
qr_action_t qr_session_receive(qr_session_t *s, const char *json, size_t length, qr_event_t *event);
void qr_event_free(qr_event_t *event);
bool qr_session_update(char *dst, size_t cap, const char *model, const char *voice, const char *vad,
                       const char *voiceprint_url, const qr_profile_t *profile);
bool qr_session_update_context(char *dst, size_t cap, const char *model, const char *voice, const char *vad,
                               const char *voiceprint_url, const qr_profile_t *profile,
                               const char *prior_user, const char *prior_reply);
void qr_session_update_sent(qr_session_t *s);
void qr_session_reset(qr_session_t *s, const char *model, bool voiceprint);

/* Call after each packet (listening=false) and during physical drain checks.
 * Only a completed reply AND an open mic gate can start the next window.
 * Publish followup.hold_uplink to TX before releasing the pending packet. */
void qr_dialog_settle(qr_dialog_t *d, qr_session_t *s, bool *video, bool listening, int64_t now_us);

/* Invalidate a reply and its staged commands. True authorizes one cancel request. */
bool qr_session_interrupt(qr_session_t *s);

/* Consume a QR_TOOLS batch exactly once. A QR_SLEEP never waits for a network reply. */
bool qr_dispatch_tools(qr_session_t *s, bool (*light)(uint8_t, uint8_t, uint8_t),
                       bool (*send)(void *, const char *, size_t), void *ctx);

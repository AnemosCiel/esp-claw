// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { QR_MESSAGE_MAX = 64 * 1024 };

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
    enum { QR_WAIT_CREATED, QR_SEND_UPDATE, QR_WAIT_UPDATED, QR_READY } phase;
    bool active;
    bool audio_finished;
    char response_id[96];
} qr_session_t;

typedef enum {
    QR_IGNORE, QR_INVALID, QR_UPDATE, QR_ENABLE, QR_BEGIN, QR_AUDIO, QR_FINISH,
    QR_MUTE, QR_CANCEL, QR_USER_TEXT, QR_ASSISTANT_TEXT, QR_SERVER_ERROR,
    QR_AUTH_ERROR, QR_LIMIT_ERROR, QR_TRANSCRIPTION_ERROR,
} qr_action_t;

typedef struct {
    void *root;
    const char *value;
} qr_event_t;

/* All non-NULL values in the event are borrowed until qr_event_free(). */
qr_action_t qr_session_receive(qr_session_t *s, const char *json, size_t length, qr_event_t *event);
void qr_event_free(qr_event_t *event);
bool qr_session_update(char *dst, size_t cap, const char *model, const char *voice, const char *vad);
void qr_session_update_sent(qr_session_t *s);

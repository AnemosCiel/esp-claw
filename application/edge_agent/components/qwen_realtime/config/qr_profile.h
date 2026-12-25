/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "qr_voice.h"

#define QR_PROFILE_DATA 1
#define QR_PROFILE_COUNT 3
#define QR_MEMORY_COUNT 10
#define QR_MEMORY_BYTES 128
typedef uint64_t qr_profile_revision_t;
#define QR_STYLE_COUNT QR_VOICE_COUNT

/* Stable style order. Match the configured voice exactly. */
extern const char *const qr_style_voices[QR_STYLE_COUNT];

/* Array sizes include the terminator. QR_MEMORY_BYTES counts UTF-8 payload bytes. */
typedef struct {
    char relation[121];
    char care[97]; /* Explicit emotional context, separate from interaction style. */
    char memories[QR_MEMORY_COUNT][QR_MEMORY_BYTES + 1];
} qr_person_t;

typedef struct {
    qr_profile_revision_t revision;
    uint8_t active; /* 0 = guest, 1..QR_PROFILE_COUNT = manually selected person */
    char soul[241]; /* One shared supplement, independent of the selected voice. */
    qr_person_t people[QR_PROFILE_COUNT];
    char styles[QR_STYLE_COUNT][97]; /* Optional tone only, shared by all people. */
} qr_profile_t;

typedef enum {
    QR_PROFILE_OK, QR_PROFILE_BUSY, QR_PROFILE_CONFLICT, QR_PROFILE_INVALID, QR_PROFILE_ERROR
} qr_profile_result_t;

bool qr_profile_valid(const qr_profile_t *p);

/* Copy a single-line UTF-8 excerpt into separate transient storage. Validate
 * the entire source even when the destination fits only a prefix. */
void qr_profile_excerpt(char *dst, size_t cap, const char *text);

const char *qr_profile_diag(void);

/* Control tasks only. A load error clears the output and must not be treated
 * as an empty record. Reload after a revision conflict. The dedicated build
 * owns profile/people.json, loads a blank guest if missing and confirms writes
 * by readback. */
qr_profile_result_t qr_profile_load(qr_profile_t *p);

/* The single session owner sets this before loading, and clears it only
 * after the last voice save. Full management edits require idle. */
void qr_profile_session_active(bool active);
/* HTTPS supplies its own service status. Under the reservation compare
 * against DATA and also enforce the independent RX session flag. */
qr_profile_result_t qr_profile_save_web(qr_profile_t *p, bool service_idle);

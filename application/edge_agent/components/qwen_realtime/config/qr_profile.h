/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "qr_voice.h"

#define QR_PROFILE_COUNT 3
#define QR_MEMORY_COUNT 4
#define QR_STYLE_COUNT QR_VOICE_COUNT

/* Stable order in the QRP1 record. Match the configured voice exactly. */
extern const char *const qr_style_voices[QR_STYLE_COUNT];

/* All limits include the terminator and count UTF-8 bytes, not glyphs. */
typedef struct {
    char relation[121];
    char care[97]; /* Explicit emotional context, separate from interaction style. */
    char memories[QR_MEMORY_COUNT][97];
} qr_person_t;

typedef struct {
    uint32_t revision;
    uint8_t active; /* 0 = guest, 1..QR_PROFILE_COUNT = manually selected person */
    char soul[241]; /* One shared supplement, independent of the selected voice. */
    qr_person_t people[QR_PROFILE_COUNT];
    char styles[QR_STYLE_COUNT][97]; /* Optional tone only, shared by all people. */
} qr_profile_t;

typedef enum {
    QR_PROFILE_OK, QR_PROFILE_BUSY, QR_PROFILE_CONFLICT, QR_PROFILE_INVALID, QR_PROFILE_ERROR
} qr_profile_result_t;

void qr_profile_defaults(qr_profile_t *p);
bool qr_profile_valid(const qr_profile_t *p);

/* Copy a single-line UTF-8 excerpt into separate transient storage. Validate
 * the entire source even when the destination fits only a prefix. */
void qr_profile_excerpt(char *dst, size_t cap, const char *text);

/* Use only a final, attributed user transcript. Edits the active person in
 * memory, never the global soul or revision. True means a field changed. */
bool qr_profile_apply(qr_profile_t *p, const char *transcript);

/* Call from a control task, outside audio processing. A failed load must not
 * be treated as a missing record. Save compares revision under the same lock
 * and updates it only after commit. Reload after a conflict, never blind retry. */
qr_profile_result_t qr_profile_load(qr_profile_t *p);
qr_profile_result_t qr_profile_save(qr_profile_t *p);

/* The single session owner sets this before loading, and clears it only
 * after the last voice save. Management writes must use save_when_idle. */
void qr_profile_session_active(bool active);
qr_profile_result_t qr_profile_save_when_idle(qr_profile_t *p);

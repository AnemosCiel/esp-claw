/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "qr_voice.h"
#include "qr_config.h"

#define QR_PROFILE_COUNT 3
#define QR_MEMORY_COUNT 24
#define QR_MEMORY_BYTES 128
typedef uint64_t qr_profile_revision_t;
#define QR_STYLE_COUNT 4
#define QR_STYLE_CUSTOM 3

static inline unsigned qr_profile_style(const qr_config_t *cfg)
{
    return cfg->custom_voice[0] ? QR_STYLE_CUSTOM : qr_voice_id(cfg->voice);
}

/* Stable style order. Match the configured voice exactly. */
extern const char *const qr_style_voices[QR_STYLE_COUNT];

/* Array sizes include the terminator. QR_MEMORY_BYTES counts UTF-8 payload bytes. */
typedef struct {
    char text[QR_MEMORY_BYTES + 1];
    int64_t created_at, last_seen_at;
    uint32_t stability_h;
    uint16_t recall_count;
    bool permanent;
} qr_memory_t;

typedef struct {
    char relation[121];
    char care[97]; /* Explicit emotional context, separate from interaction style. */
    qr_memory_t memories[QR_MEMORY_COUNT];
} qr_person_t;

typedef struct {
    qr_profile_revision_t revision;
    uint8_t active; /* 0 = guest, 1..QR_PROFILE_COUNT = manually selected person */
    char character[241];
    char growth[193];
    char personas[QR_STYLE_COUNT][385];
    qr_person_t people[QR_PROFILE_COUNT];
} qr_profile_t;

typedef enum {
    QR_PROFILE_OK, QR_PROFILE_BUSY, QR_PROFILE_CONFLICT, QR_PROFILE_INVALID, QR_PROFILE_ERROR
} qr_profile_result_t;

void qr_profile_defaults(qr_profile_t *p);
const char *qr_profile_persona(const qr_profile_t *p, unsigned style);
bool qr_profile_valid(const qr_profile_t *p);

/* Copy a single-line UTF-8 excerpt into separate transient storage. Validate
 * the entire source even when the destination fits only a prefix. */
void qr_profile_excerpt(char *dst, size_t cap, const char *text);

const char *qr_profile_diag(void);

/* Control tasks only. A load error clears the output and must not be treated
 * as an empty record. Reload after a revision conflict. The dedicated build
 * owns profile/people.json, initializes a guest if missing and confirms writes
 * by readback. */
qr_profile_result_t qr_profile_load(qr_profile_t *p);

/* The single session owner sets this before loading, and clears it only
 * after the last voice save. Full management edits require idle. */
void qr_profile_session_active(bool active);
/* HTTPS supplies its own service status. Under the reservation compare
 * against DATA and also enforce the independent RX session flag. */
qr_profile_result_t qr_profile_save_web(qr_profile_t *p, bool service_idle);
qr_profile_result_t qr_profile_clear_memories(qr_profile_t *p, const char *scope,
                                              unsigned slot, bool service_idle);
// The RX owner consumes this notification before reusing any saved history.
bool qr_profile_take_history_reset(void);

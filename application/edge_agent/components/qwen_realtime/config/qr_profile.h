/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "qr_voice.h"

/* IDF leaves disabled Kconfig booleans undefined. Host suites default to
 * the dedicated build and can explicitly select the generic ABI with 0. */
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if defined(CONFIG_QWEN_REALTIME_ONLY)
#define QR_PROFILE_DATA CONFIG_QWEN_REALTIME_ONLY
#elif defined(ESP_PLATFORM)
#define QR_PROFILE_DATA 0
#else
#define QR_PROFILE_DATA 1
#endif

#define QR_PROFILE_COUNT 3
#if QR_PROFILE_DATA
#define QR_MEMORY_COUNT 10
#define QR_MEMORY_BYTES 128
typedef uint64_t qr_profile_revision_t;
#else
#define QR_MEMORY_COUNT 4
#define QR_MEMORY_BYTES 96
typedef uint32_t qr_profile_revision_t;
#endif
#define QR_STYLE_COUNT QR_VOICE_COUNT

/* Stable order in the QRP1 record. Match the configured voice exactly. */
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

void qr_profile_defaults(qr_profile_t *p);
bool qr_profile_valid(const qr_profile_t *p);

/* Copy a single-line UTF-8 excerpt into separate transient storage. Validate
 * the entire source even when the destination fits only a prefix. */
void qr_profile_excerpt(char *dst, size_t cap, const char *text);

#if !QR_PROFILE_DATA || !defined(S31_WAVE4) || S31_WAVE4 != 1
/* Use only a final, attributed user transcript. Edits the active person in
 * memory, never the global soul or revision. True means a field changed. */
bool qr_profile_apply(qr_profile_t *p, const char *transcript);
#endif

#if QR_PROFILE_DATA
/* Call once after DATA recovery, before HTTP and voice start. Idempotent.
 * Diagnostics are static codes only. Read immediately after startup migration. */
qr_profile_result_t qr_profile_migrate(void);
const char *qr_profile_diag(void);
#endif

/* Control tasks only. A load error clears the output and must not be treated
 * as an empty record. Reload after a revision conflict. The dedicated build
 * owns profile/people.json, loads a blank guest if missing and confirms writes
 * by readback. The generic firmware retains the original QRP1 NVS contract. */
qr_profile_result_t qr_profile_load(qr_profile_t *p);
qr_profile_result_t qr_profile_save(qr_profile_t *p);

/* The single session owner sets this before loading, and clears it only
 * after the last voice save. Full management edits require idle. */
void qr_profile_session_active(bool active);
qr_profile_result_t qr_profile_save_when_idle(qr_profile_t *p);
#if QR_PROFILE_DATA && defined(S31_WAVE4) && S31_WAVE4 == 1
/* HTTPS supplies its own service status. Under the reservation compare
 * against DATA and also enforce the independent RX session flag. */
qr_profile_result_t qr_profile_save_web(qr_profile_t *p, bool service_idle);
#endif

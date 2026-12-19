/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

/* Private implementation included solely by qr_profile_nvs.c in the full
 * firmware. Keep the original QRP1 wire layout and NVS write safeguards. */
#if QR_PROFILE_DATA
#error "NVS writes must never be built into the dedicated profile backend"
#endif

#include <stdatomic.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "nvs.h"

/* One atomic NVS value. Keep the key stable across schema changes so old
 * firmware cannot silently create a fresh profile over a newer format. */
#define PROFILE_NS "qwen_profile"
#define PROFILE_KEY "profiles"

typedef struct {
    char magic[4];
    qr_profile_t profile;
    uint32_t crc;
} record_t;

_Static_assert(sizeof(qr_person_t) == 606 && offsetof(qr_profile_t, people) == 246 &&
               offsetof(qr_profile_t, styles) == 2064 && sizeof(record_t) == 2364,
               "Version the S31 profile wire format before changing its layout");

static atomic_flag busy = ATOMIC_FLAG_INIT;
static atomic_bool session_active;

void qr_profile_session_active(bool active)
{
    atomic_store(&session_active, active);
}

static uint32_t checksum(const record_t *record)
{
    uint32_t crc = UINT32_MAX;
    const unsigned char *bytes = (const unsigned char *)record;
    for (size_t i = 0; i < offsetof(record_t, crc); i++) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
        }
    }
    return ~crc;
}

static qr_profile_result_t read_record(record_t *record)
{
    qr_profile_defaults(&record->profile);
    nvs_handle_t handle;
    esp_err_t err = nvs_open(PROFILE_NS, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return QR_PROFILE_OK;
    if (err != ESP_OK) return QR_PROFILE_ERROR;

    size_t length = sizeof(*record);
    err = nvs_get_blob(handle, PROFILE_KEY, record, &length);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* An empty namespace can survive a failed first write. Do not mistake
         * an unknown key or format in this dedicated namespace for that case. */
        size_t used = 0;
        err = nvs_get_used_entry_count(handle, &used);
        nvs_close(handle);
        if (err != ESP_OK) return QR_PROFILE_ERROR;
        return used ? QR_PROFILE_INVALID : QR_PROFILE_OK;
    }
    nvs_close(handle);
    if (err == ESP_ERR_NVS_INVALID_LENGTH || err == ESP_ERR_NVS_TYPE_MISMATCH) return QR_PROFILE_INVALID;
    if (err != ESP_OK) return QR_PROFILE_ERROR;
    if (length != sizeof(*record) || memcmp(record->magic, "QRP1", 4) ||
        !record->profile.revision || record->crc != checksum(record) ||
        !qr_profile_valid(&record->profile)) {
        return QR_PROFILE_INVALID;
    }
    return QR_PROFILE_OK;
}

static bool same_values(const qr_profile_t *a, const qr_profile_t *b)
{
    if (a->active != b->active || strcmp(a->soul, b->soul)) return false;
    for (int i = 0; i < QR_STYLE_COUNT; ++i) {
        if (strcmp(a->styles[i], b->styles[i])) return false;
    }
    for (int i = 0; i < QR_PROFILE_COUNT; i++) {
        const qr_person_t *x = &a->people[i], *y = &b->people[i];
        if (strcmp(x->relation, y->relation) || strcmp(x->care, y->care)) return false;
        for (int j = 0; j < QR_MEMORY_COUNT; j++) {
            if (strcmp(x->memories[j], y->memories[j])) return false;
        }
    }
    return true;
}

static qr_profile_result_t write_record(record_t *record, qr_profile_t *p)
{
    if (record->profile.revision != p->revision) return QR_PROFILE_CONFLICT;
    if (same_values(&record->profile, p)) return QR_PROFILE_OK;
    if (p->revision == UINT32_MAX) return QR_PROFILE_ERROR; /* Never reuse revision zero. */

    /* IDF available_entries already excludes its garbage collection page.
     * Allow for a namespace, two chunks and an index, and leave an additional
     * 128 entries for Qwen settings, TLS identity and Wi-Fi updates. NVS can
     * still reject a write if another component allocates space meanwhile. */
    nvs_stats_t stats;
    const size_t required = (sizeof(*record) + 31) / 32 + 4 + 128;
    if (nvs_get_stats(NULL, &stats) != ESP_OK || stats.available_entries < required) return QR_PROFILE_ERROR;

    /* Only persist bytes through the validated terminators. Cleared fields,
     * padding and unused tails must not retain previous profile contents. */
    memset(record, 0, sizeof(*record));
    memcpy(record->magic, "QRP1", 4);
    record->profile.revision = p->revision + 1;
    record->profile.active = p->active;
    strcpy(record->profile.soul, p->soul);
    for (int i = 0; i < QR_STYLE_COUNT; ++i) {
        strcpy(record->profile.styles[i], p->styles[i]);
    }
    for (int i = 0; i < QR_PROFILE_COUNT; i++) {
        const qr_person_t *src = &p->people[i];
        qr_person_t *dst = &record->profile.people[i];
        strcpy(dst->relation, src->relation);
        strcpy(dst->care, src->care);
        for (int j = 0; j < QR_MEMORY_COUNT; j++) {
            strcpy(dst->memories[j], src->memories[j]);
        }
    }
    record->crc = checksum(record);
    nvs_handle_t handle;
    esp_err_t err = nvs_open(PROFILE_NS, NVS_READWRITE, &handle);
    if (err != ESP_OK) return QR_PROFILE_ERROR;
    err = nvs_set_blob(handle, PROFILE_KEY, record, sizeof(*record));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) return QR_PROFILE_ERROR;
    p->revision = record->profile.revision;
    return QR_PROFILE_OK;
}

typedef enum { LOAD, VOICE_SAVE, IDLE_SAVE } operation_t;

static qr_profile_result_t access_record(qr_profile_t *p, operation_t op)
{
    bool writing = op != LOAD;
    if (!p || (writing && !qr_profile_valid(p))) return QR_PROFILE_INVALID;
    if (!writing) memset(p, 0, sizeof(*p)); /* Errors fail closed to a blank guest. */
    if (atomic_flag_test_and_set(&busy)) return QR_PROFILE_BUSY;
    /* If a session begins after this check, its load sees BUSY (blank
     * guest) or the committed state, never a stale snapshot. */
    if (op == IDLE_SAVE && atomic_load(&session_active)) {
        atomic_flag_clear(&busy);
        return QR_PROFILE_BUSY;
    }
    /* This path runs on the RX or HTTPS control task, never the audio task.
     * Avoid a second full-size profile on either stack. */
    record_t *record = calloc(1, sizeof(*record));
    qr_profile_result_t result = QR_PROFILE_ERROR;
    if (record) {
        result = read_record(record);
        if (result == QR_PROFILE_OK) {
            if (writing) result = write_record(record, p);
            else *p = record->profile;
        }
        volatile unsigned char *bytes = (volatile unsigned char *)record;
        for (size_t i = 0; i < sizeof(*record); i++) bytes[i] = 0;
        free(record);
    }
    atomic_flag_clear(&busy);
    return result;
}

qr_profile_result_t qr_profile_load(qr_profile_t *p)
{
    return access_record(p, LOAD);
}

qr_profile_result_t qr_profile_save(qr_profile_t *p)
{
    return access_record(p, VOICE_SAVE);
}

qr_profile_result_t qr_profile_save_when_idle(qr_profile_t *p)
{
    return access_record(p, IDLE_SAVE);
}

/* SPDX-License-Identifier: Apache-2.0 */
#include "qr_profile.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "data_store.h"
#include "qr_profile_memory.h"
#include "s31_json.h"
#include "esp_heap_caps.h"
#define scratch(n) heap_caps_calloc(1, (n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

#define PROFILE_PATH "profile/people.json"
#define PROFILE_VERSION "QRP2"

/* This module is the only writer of PROFILE_PATH. Reserve one operation
 * without waiting or taking a second lock across calls to the store owner. */
static atomic_flag busy = ATOMIC_FLAG_INIT;
static atomic_bool session_active;
static _Atomic(const char *) diagnostic = "not_started";

void qr_profile_session_active(bool active)
{
    atomic_store(&session_active, active);
}

const char *qr_profile_diag(void)
{
    return atomic_load(&diagnostic);
}

static qr_profile_result_t fail(qr_profile_result_t result, const char *reason)
{
    atomic_store(&diagnostic, reason);
    return result;
}

static qr_profile_result_t store_failure(data_status_t status)
{
    switch (status) {
    case DATA_BUSY:      return fail(QR_PROFILE_BUSY, "data_busy");
    case DATA_RATE:      return fail(QR_PROFILE_BUSY, "data_rate");
    case DATA_EXISTS:    return fail(QR_PROFILE_CONFLICT, "data_exists");
    case DATA_INVALID:
    case DATA_LIMIT:     return fail(QR_PROFILE_INVALID, "data_invalid");
    case DATA_FULL:      return fail(QR_PROFILE_ERROR, "data_full");
    case DATA_READ_ONLY: return fail(QR_PROFILE_ERROR, "data_read_only");
    case DATA_CANCELLED: return fail(QR_PROFILE_ERROR, "data_cancelled");
    default:             return fail(QR_PROFILE_ERROR, "data_io");
    }
}

static void wipe(void *ptr, size_t size)
{
    volatile unsigned char *bytes = ptr;
    while (size--) *bytes++ = 0;
}

static bool copy_field(char *dst, size_t cap, const char *src, size_t limit)
{
    if (!src) return false;
    size_t len = 0;
    while (len < limit && src[len]) ++len;
    if (len == limit || len >= cap) return false;
    memcpy(dst, src, len + 1);
    return true;
}

static bool revision_value(const char *text, uint64_t *out)
{
    if (!text || *text < '1' || *text > '9') return false;
    uint64_t value = 0;
    for (; *text; ++text) {
        unsigned digit = (unsigned)(*text - '0');
        if (digit > 9 || value > (UINT64_MAX - digit) / 10) return false;
        value = value * 10 + digit;
    }
    *out = value;
    return true;
}

static const cJSON *field(const cJSON *obj, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(obj, key);
}

static bool string_field(const cJSON *item, char *dst, size_t cap)
{
    return copy_field(dst, cap, cJSON_GetStringValue(item), cap);
}

static bool array_size(const cJSON *array, int size)
{
    return cJSON_IsArray(array) && cJSON_GetArraySize(array) == size;
}

static bool decode_json(qr_profile_t *p, const cJSON *root)
{
    if (!cJSON_IsObject(root) || cJSON_GetArraySize(root) != 6) return false;
    const char *version = cJSON_GetStringValue(field(root, "version"));
    const cJSON *active = field(root, "active");
    const cJSON *people = field(root, "people"), *styles = field(root, "styles");
    if (!version || strcmp(version, PROFILE_VERSION) ||
        !revision_value(cJSON_GetStringValue(field(root, "revision")), &p->revision) ||
        !cJSON_IsNumber(active) || active->valuedouble != active->valueint ||
        active->valueint < 0 || active->valueint > QR_PROFILE_COUNT ||
        !string_field(field(root, "soul"), p->soul, sizeof(p->soul)) ||
        !array_size(people, QR_PROFILE_COUNT) || !array_size(styles, QR_STYLE_COUNT)) return false;
    p->active = (uint8_t)active->valueint;
    for (int i = 0; i < QR_STYLE_COUNT; ++i) {
        if (!string_field(cJSON_GetArrayItem(styles, i), p->styles[i], sizeof(p->styles[i]))) return false;
    }
    for (int i = 0; i < QR_PROFILE_COUNT; ++i) {
        qr_person_t *dst = &p->people[i];
        const cJSON *obj = cJSON_GetArrayItem(people, i);
        const cJSON *facts = field(obj, "memories");
        if (!cJSON_IsObject(obj) || cJSON_GetArraySize(obj) != 3 ||
            !string_field(field(obj, "relation"), dst->relation, sizeof(dst->relation)) ||
            !string_field(field(obj, "care"), dst->care, sizeof(dst->care)) ||
            !array_size(facts, QR_MEMORY_COUNT)) return false;
        for (int j = 0; j < QR_MEMORY_COUNT; ++j) {
            if (!string_field(cJSON_GetArrayItem(facts, j), dst->memories[j], sizeof(dst->memories[j]))) return false;
        }
    }
    return qr_profile_valid(p);
}

static bool append_string(cJSON *array, const char *value)
{
    cJSON *item = cJSON_CreateStringReference(value);
    if (item && cJSON_AddItemToArray(array, item)) return true;
    cJSON_Delete(item);
    return false;
}

static char *encode_json(const qr_profile_t *p, uint64_t revision)
{
    char rev[21];
    snprintf(rev, sizeof(rev), "%" PRIu64, revision);
    cJSON *root = cJSON_CreateObject();
    char *text = NULL;
    if (!root || !cJSON_AddStringToObject(root, "version", PROFILE_VERSION) ||
        !cJSON_AddStringToObject(root, "revision", rev) ||
        !cJSON_AddNumberToObject(root, "active", p->active) ||
        !cJSON_AddStringToObject(root, "soul", p->soul)) goto done;
    cJSON *styles = cJSON_AddArrayToObject(root, "styles");
    cJSON *people = cJSON_AddArrayToObject(root, "people");
    if (!styles || !people) goto done;
    for (int i = 0; i < QR_STYLE_COUNT; ++i) {
        if (!append_string(styles, p->styles[i])) goto done;
    }
    for (int i = 0; i < QR_PROFILE_COUNT; ++i) {
        const qr_person_t *person = &p->people[i];
        cJSON *obj = cJSON_CreateObject();
        if (!obj || !cJSON_AddItemToArray(people, obj)) {
            cJSON_Delete(obj);
            goto done;
        }
        if (!cJSON_AddStringToObject(obj, "relation", person->relation) ||
            !cJSON_AddStringToObject(obj, "care", person->care)) goto done;
        cJSON *facts = cJSON_AddArrayToObject(obj, "memories");
        if (!facts) goto done;
        for (int j = 0; j < QR_MEMORY_COUNT; ++j) {
            if (!append_string(facts, person->memories[j])) goto done;
        }
    }
    text = cJSON_PrintUnformatted(root);
done:
    cJSON_Delete(root);
    return text;
}

typedef struct mutation mutation_t;
struct mutation {
    uint8_t slot;
    qr_profile_revision_t revision;
    const qr_memory_request_t *req;
    bool (*current)(void *);
    void *ctx;
};

static qr_profile_result_t persist(const qr_profile_t *p, uint64_t revision,
                                   char *buf, const mutation_t *mutation)
{
    char *text = encode_json(p, revision);
    if (!text) return fail(QR_PROFILE_ERROR, "no_memory");
    size_t len = strlen(text);
    data_status_t status = DATA_LIMIT;
    if (mutation) {
        status = data_write_guarded(PROFILE_PATH, text, len, revision, false,
                                    mutation->current, mutation->ctx);
    }
    if (!mutation && len <= DATA_FILE_MAX) {
        status = data_write(PROFILE_PATH, text, len, revision, false);
    }
    qr_profile_result_t result = QR_PROFILE_OK;
    if (status != DATA_OK) {
        result = store_failure(status);
    } else {
        size_t actual = 0;
        status = data_read(PROFILE_PATH, buf, DATA_FILE_MAX, &actual);
        if (status != DATA_OK || actual != len || memcmp(buf, text, len)) {
            result = fail(QR_PROFILE_ERROR, "readback_failed");
        }
    }
    wipe(text, len);
    cJSON_free(text);
    return result;
}

static qr_profile_result_t current(qr_profile_t *p, char *buf)
{
    size_t len = 0;
    data_status_t status = data_read(PROFILE_PATH, buf, DATA_FILE_MAX, &len);
    if (status == DATA_OK) {
        cJSON *root = s31_json_parse_uint(buf, len, DATA_FILE_MAX, 6, 64, NULL);
        bool valid = decode_json(p, root);
        cJSON_Delete(root);
        if (!valid) return fail(QR_PROFILE_INVALID, "profile_invalid");
    } else if (status != DATA_NOT_FOUND) {
        return store_failure(status);
    }
    return QR_PROFILE_OK;
}

static bool same_people(const qr_profile_t *a, const qr_profile_t *b)
{
    if (a->active != b->active) return false;
    for (int i = 0; i < QR_PROFILE_COUNT; i++) {
        const qr_person_t *x = &a->people[i], *y = &b->people[i];
        if (strcmp(x->relation, y->relation) || strcmp(x->care, y->care)) return false;
        for (int j = 0; j < QR_MEMORY_COUNT; j++) {
            if (strcmp(x->memories[j], y->memories[j])) return false;
        }
    }
    return true;
}

static bool same_values(const qr_profile_t *a, const qr_profile_t *b)
{
    if (strcmp(a->soul, b->soul)) return false;
    for (int i = 0; i < QR_STYLE_COUNT; ++i) {
        if (strcmp(a->styles[i], b->styles[i])) return false;
    }
    return same_people(a, b);
}

typedef enum {
    LOAD, MEMORY_EDIT,
    WEB_SAVE, PERSONA_SAVE,
} operation_t;

// Legacy records remain readable and deletable. Editing another field must
// neither rewrite nor revalidate unchanged text under the new input policy.
static bool memory_changes_allowed(const qr_profile_t *stored, const qr_profile_t *edited)
{
    for (unsigned i = 0; i < QR_PROFILE_COUNT; ++i) {
        for (unsigned j = 0; j < QR_MEMORY_COUNT; ++j) {
            const char *text = edited->people[i].memories[j];
            if (*text && strcmp(text, stored->people[i].memories[j]) &&
                !qr_profile_memory_text(text, NULL)) return false;
        }
    }
    return true;
}

static qr_profile_result_t mutate_record(qr_profile_t *stored, char *buf, const mutation_t *m,
                                         qr_profile_t *verified)
{
    // The profile reservation excludes all management changes between this
    // DATA read and PREPARE. Never persist fields supplied by the model.
    if (stored->active != m->slot || stored->revision != m->revision) {
        return fail(QR_PROFILE_CONFLICT, "revision_conflict");
    }
    if (stored->revision == UINT64_MAX) return fail(QR_PROFILE_ERROR, "revision_limit");
    if (!qr_memory_edit(stored, m->req)) return fail(QR_PROFILE_INVALID, "memory_invalid");
    ++stored->revision;
    qr_profile_result_t result = persist(stored, stored->revision, buf, m);
    // After PREPARE only persistence and exact readback decide the outcome.
    // A stale session must suppress its ACK separately.
    if (result == QR_PROFILE_OK) *verified = *stored;
    return result;
}

static qr_profile_result_t access_record(qr_profile_t *p, operation_t op, const mutation_t *mutation)
{
    bool writing = op == WEB_SAVE || op == PERSONA_SAVE;
    if (!p || (writing && !qr_profile_valid(p))) return QR_PROFILE_INVALID;
    if (op == LOAD) memset(p, 0, sizeof(*p));
    if (atomic_flag_test_and_set(&busy)) return QR_PROFILE_BUSY;
    qr_profile_result_t result;
    // Capture both boundaries. An RX transition during the DATA read
    // cannot turn an already restricted save into a full profile edit.
    if (op == WEB_SAVE && atomic_load(&session_active)) op = PERSONA_SAVE;
    if (!data_store_ready()) {
        result = fail(QR_PROFILE_ERROR, "data_unavailable");
    } else {
        qr_profile_t *stored = scratch(sizeof(*stored));
        char *buf = scratch(DATA_FILE_MAX + 1);
        if (!stored || !buf) {
            result = fail(QR_PROFILE_ERROR, "no_memory");
        } else {
            result = current(stored, buf);
            if (result == QR_PROFILE_OK && op == LOAD) *p = *stored;
            if (result == QR_PROFILE_OK && op == MEMORY_EDIT) {
                result = mutate_record(stored, buf, mutation, p);
            }
            if (result == QR_PROFILE_OK && writing) {
                if (p->revision != stored->revision) {
                    result = fail(QR_PROFILE_CONFLICT, "revision_conflict");
                } else if ((op == PERSONA_SAVE || (op == WEB_SAVE && atomic_load(&session_active))) &&
                           !same_people(stored, p)) {
                    result = QR_PROFILE_BUSY;
                } else if (!memory_changes_allowed(stored, p)) {
                    result = fail(QR_PROFILE_INVALID, "memory_invalid");
                } else if (!same_values(stored, p)) {
                    if (p->revision == UINT64_MAX) {
                        result = fail(QR_PROFILE_ERROR, "revision_limit");
                    } else {
                        uint64_t next = p->revision + 1;
                        result = persist(p, next, buf, NULL);
                        if (result == QR_PROFILE_OK) p->revision = next;
                    }
                }
            }
        }
        if (stored) wipe(stored, sizeof(*stored));
        if (buf) wipe(buf, DATA_FILE_MAX + 1);
        free(stored);
        free(buf);
    }
    if (result == QR_PROFILE_OK) atomic_store(&diagnostic, "ok");
    atomic_flag_clear(&busy);
    return result;
}

qr_profile_result_t qr_profile_load(qr_profile_t *p)
{
    return access_record(p, LOAD, NULL);
}

qr_profile_result_t qr_profile_save_web(qr_profile_t *p, bool service_idle)
{
    return access_record(p, service_idle ? WEB_SAVE : PERSONA_SAVE, NULL);
}

qr_profile_result_t qr_memory_mutate(uint8_t slot, qr_profile_revision_t revision,
                                     const qr_memory_request_t *req,
                                     bool (*current)(void *), void *ctx,
                                     qr_profile_t *verified)
{
    if (!slot || slot > QR_PROFILE_COUNT || !revision || !req || !current || !verified) {
        return QR_PROFILE_INVALID;
    }
    const mutation_t mutation = {slot, revision, req, current, ctx};
    return access_record(verified, MEMORY_EDIT, &mutation);
}

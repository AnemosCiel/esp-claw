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
#define PROFILE_VERSION "QRP3"

/* This module is the only writer of PROFILE_PATH. Reserve one operation
 * without waiting or taking a second lock across calls to the store owner. */
static atomic_flag busy = ATOMIC_FLAG_INIT;
static atomic_bool session_active, reset_history;

bool qr_profile_take_history_reset(void)
{
    return atomic_exchange(&reset_history, false);
}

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

static bool number(const cJSON *item, double max)
{
    return cJSON_IsNumber(item) && item->valuedouble >= 0 && item->valuedouble <= max &&
           item->valuedouble == (uint64_t)item->valuedouble;
}

static bool decode_memory(qr_memory_t *m, const cJSON *item)
{
    if (cJSON_IsNull(item)) return true;
    const cJSON *created = field(item, "created_at"), *seen = field(item, "last_seen_at");
    const cJSON *stability = field(item, "stability_h"), *count = field(item, "recall_count");
    const cJSON *permanent = field(item, "permanent");
    if (!cJSON_IsObject(item) || cJSON_GetArraySize(item) != 6 ||
        !string_field(field(item, "text"), m->text, sizeof(m->text)) || !m->text[0] ||
        !number(created, 253402300799LL) || !number(seen, 253402300799LL) ||
        !number(stability, UINT32_MAX) || !number(count, UINT16_MAX) || !cJSON_IsBool(permanent)) return false;
    m->created_at = (int64_t)created->valuedouble;
    m->last_seen_at = (int64_t)seen->valuedouble;
    m->stability_h = (uint32_t)stability->valuedouble;
    m->recall_count = (uint16_t)count->valuedouble;
    m->permanent = cJSON_IsTrue(permanent);
    return true;
}

static bool decode_json(qr_profile_t *p, const cJSON *root)
{
    if (!cJSON_IsObject(root) || cJSON_GetArraySize(root) != 7) return false;
    const char *version = cJSON_GetStringValue(field(root, "version"));
    const cJSON *active = field(root, "active");
    const cJSON *people = field(root, "people"), *personas = field(root, "personas");
    if (!version || strcmp(version, PROFILE_VERSION) ||
        !revision_value(cJSON_GetStringValue(field(root, "revision")), &p->revision) ||
        !number(active, QR_PROFILE_COUNT) ||
        !string_field(field(root, "character"), p->character, sizeof(p->character)) ||
        !string_field(field(root, "growth"), p->growth, sizeof(p->growth)) ||
        !array_size(people, QR_PROFILE_COUNT) || !array_size(personas, QR_STYLE_COUNT)) return false;
    p->active = (uint8_t)active->valueint;
    for (int i = 0; i < QR_STYLE_COUNT; ++i) {
        if (!string_field(cJSON_GetArrayItem(personas, i), p->personas[i], sizeof(p->personas[i]))) return false;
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
            if (!decode_memory(&dst->memories[j], cJSON_GetArrayItem(facts, j))) return false;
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

cJSON *qr_memory_json(const qr_memory_t *m)
{
    cJSON *item = cJSON_CreateObject();
    if (item && cJSON_AddStringToObject(item, "text", m->text) &&
        cJSON_AddNumberToObject(item, "created_at", m->created_at) &&
        cJSON_AddNumberToObject(item, "last_seen_at", m->last_seen_at) &&
        cJSON_AddNumberToObject(item, "stability_h", m->stability_h) &&
        cJSON_AddNumberToObject(item, "recall_count", m->recall_count) &&
        cJSON_AddBoolToObject(item, "permanent", m->permanent)) return item;
    cJSON_Delete(item);
    return NULL;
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
        !cJSON_AddStringToObject(root, "character", p->character) ||
        !cJSON_AddStringToObject(root, "growth", p->growth)) goto done;
    cJSON *personas = cJSON_AddArrayToObject(root, "personas");
    cJSON *people = cJSON_AddArrayToObject(root, "people");
    if (!personas || !people) goto done;
    for (int i = 0; i < QR_STYLE_COUNT; ++i) {
        if (!append_string(personas, p->personas[i])) goto done;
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
            const qr_memory_t *m = &person->memories[j];
            cJSON *item = m->text[0] ? qr_memory_json(m) : cJSON_CreateNull();
            if (!item || !cJSON_AddItemToArray(facts, item)) {
                cJSON_Delete(item);
                goto done;
            }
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
    unsigned *changed;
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
        cJSON *root = s31_json_parse(buf, len, DATA_FILE_MAX, 6, 544);
        const char *version = cJSON_GetStringValue(field(root, "version"));
        bool reset = version && !strcmp(version, "QRP2");
        bool valid = !reset && decode_json(p, root);
        if (reset) revision_value(cJSON_GetStringValue(field(root, "revision")), &p->revision);
        cJSON_Delete(root);
        if (!valid && !reset) return fail(QR_PROFILE_INVALID, "profile_invalid");
        if (valid && !qr_memory_prune(p)) return QR_PROFILE_OK;
        if (p->revision == UINT64_MAX) return fail(QR_PROFILE_ERROR, "revision_limit");
        if (reset) {
            uint64_t revision = p->revision;
            qr_profile_defaults(p);
            p->revision = revision;
        }
    } else if (status == DATA_NOT_FOUND) {
        qr_profile_defaults(p);
    } else {
        return store_failure(status);
    }
    ++p->revision;
    return persist(p, p->revision, buf, NULL);
}

static bool same_people(const qr_profile_t *a, const qr_profile_t *b)
{
    return a->active == b->active && !memcmp(a->people, b->people, sizeof(a->people));
}

typedef enum { LOAD, MEMORY_EDIT, WEB_SAVE, PERSONA_SAVE, WEB_CLEAR } operation_t;

static qr_profile_result_t mutate_record(qr_profile_t *stored, char *buf, const mutation_t *m,
                                         qr_profile_t *verified)
{
    // The profile reservation excludes all management changes between this
    // DATA read and PREPARE. Never persist fields supplied by the model.
    if (stored->active != m->slot || stored->revision != m->revision) {
        return fail(QR_PROFILE_CONFLICT, "revision_conflict");
    }
    if (stored->revision == UINT64_MAX) return fail(QR_PROFILE_ERROR, "revision_limit");
    if (!qr_memory_edit(stored, m->slot, m->req, m->changed)) return fail(QR_PROFILE_INVALID, "memory_invalid");
    ++stored->revision;
    qr_profile_result_t result = persist(stored, stored->revision, buf, m);
    // After PREPARE only persistence and exact readback decide the outcome.
    // A stale session must suppress its ACK separately.
    if (result == QR_PROFILE_OK) {
        if (verified) *verified = *stored;
        if (m->req->op == QR_MEMORY_CLEAR_ALL) atomic_store(&reset_history, true);
    }
    return result;
}

static qr_profile_result_t access_record(qr_profile_t *p, operation_t op, const mutation_t *mutation)
{
    bool writing = op == WEB_SAVE || op == PERSONA_SAVE || op == WEB_CLEAR;
    if ((!p && op != MEMORY_EDIT) || (writing && !qr_profile_valid(p))) return QR_PROFILE_INVALID;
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
                } else if ((op == PERSONA_SAVE || atomic_load(&session_active)) &&
                           (op == WEB_CLEAR || !same_people(stored, p))) {
                    result = QR_PROFILE_BUSY;
                } else if (op == WEB_CLEAR || memcmp(stored, p, sizeof(*p))) {
                    if (p->revision == UINT64_MAX) {
                        result = fail(QR_PROFILE_ERROR, "revision_limit");
                    } else {
                        uint64_t next = p->revision + 1;
                        result = persist(p, next, buf, NULL);
                        if (result == QR_PROFILE_OK) {
                            p->revision = next;
                            if (op == WEB_CLEAR) atomic_store(&reset_history, true);
                        }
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
                                     qr_profile_t *verified, unsigned *changed)
{
    if (!slot || slot > QR_PROFILE_COUNT || !revision || !req || !current ||
        (!verified && req->op != QR_MEMORY_AUTO)) {
        return QR_PROFILE_INVALID;
    }
    const mutation_t mutation = {slot, revision, req, changed, current, ctx};
    return access_record(verified, MEMORY_EDIT, &mutation);
}

qr_profile_result_t qr_profile_clear_memories(qr_profile_t *p, const char *scope,
                                              unsigned slot, bool service_idle)
{
    if (!p || !scope || slot > QR_PROFILE_COUNT) return QR_PROFILE_INVALID;
    bool all = !strcmp(scope, "all");
    if (!all && (!slot || strcmp(scope, "slot"))) return QR_PROFILE_INVALID;
    if (!service_idle) return QR_PROFILE_BUSY;
    for (unsigned i = 0; i < QR_PROFILE_COUNT; ++i) {
        if (all || slot == i + 1) memset(p->people[i].memories, 0, sizeof(p->people[i].memories));
    }
    // Advance the revision even for an empty slot to invalidate pending auto saves.
    return access_record(p, WEB_CLEAR, NULL);
}

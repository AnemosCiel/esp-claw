/* SPDX-License-Identifier: Apache-2.0 */
#include "qr_profile.h"

#if !QR_PROFILE_DATA
#include "compat/qr_profile_nvs.h"
#else

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "data_store.h"
#include "nvs.h"
#include "qr_profile_memory.h"
#include "s31_json.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#define scratch(n) heap_caps_calloc(1, (n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#else
#define scratch(n) calloc(1, (n))
#endif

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

/* QRP1 was a little-endian ESP struct, including one padding byte before
 * the CRC. Wire offsets below are independent of the new in-memory ABI. */
enum { LEGACY_SIZE = 2364, LEGACY_CRC = 2360 };
_Static_assert(QR_PROFILE_COUNT == 3 && QR_STYLE_COUNT == 3 && QR_MEMORY_COUNT >= 4,
               "Review QRP1 field mapping");

static uint32_t le32(const unsigned char *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool decode_legacy(qr_profile_t *p, const char *record)
{
    const unsigned char *bytes = (const unsigned char *)record;
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < LEGACY_CRC; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
        }
    }
    if (memcmp(record, "QRP1", 4) || le32(bytes + LEGACY_CRC) != ~crc) return false;
    p->revision = le32(bytes + 4);
    p->active = bytes[8];
    if (!p->revision || !copy_field(p->soul, sizeof(p->soul), record + 9, 241)) return false;
    for (unsigned i = 0; i < 3; ++i) {
        const char *src = record + 250 + i * 606;
        qr_person_t *dst = &p->people[i];
        if (!copy_field(dst->relation, sizeof(dst->relation), src, 121) ||
            !copy_field(dst->care, sizeof(dst->care), src + 121, 97) ||
            !copy_field(p->styles[i], sizeof(p->styles[i]), record + 2068 + i * 97, 97)) return false;
        for (unsigned j = 0; j < 4; ++j) {
            if (!copy_field(dst->memories[j], sizeof(dst->memories[j]), src + 218 + j * 97, 97)) return false;
        }
    }
    return qr_profile_valid(p);
}

/* Zero revision on success means the namespace or key was verifiably empty. */
static qr_profile_result_t legacy(qr_profile_t *p, char *buf)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("qwen_profile", NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return QR_PROFILE_OK;
    if (err != ESP_OK) return fail(QR_PROFILE_ERROR, "qrp1_io");
    size_t len = LEGACY_SIZE;
    err = nvs_get_blob(handle, "profiles", buf, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        size_t used = 0;
        err = nvs_get_used_entry_count(handle, &used);
        nvs_close(handle);
        if (err != ESP_OK) return fail(QR_PROFILE_ERROR, "qrp1_io");
        return used ? fail(QR_PROFILE_INVALID, "qrp1_unknown") : QR_PROFILE_OK;
    }
    nvs_close(handle);
    if (err == ESP_ERR_NVS_INVALID_LENGTH || err == ESP_ERR_NVS_TYPE_MISMATCH) {
        return fail(QR_PROFILE_INVALID, "qrp1_invalid");
    }
    if (err != ESP_OK) return fail(QR_PROFILE_ERROR, "qrp1_io");
    if (len != LEGACY_SIZE || !decode_legacy(p, buf)) return fail(QR_PROFILE_INVALID, "qrp1_invalid");
    return QR_PROFILE_OK;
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
#if defined(S31_WAVE4) && S31_WAVE4 == 1
struct mutation {
    uint8_t slot;
    qr_profile_revision_t revision;
    const qr_memory_request_t *req;
    bool (*current)(void *);
    void *ctx;
};
#endif

static qr_profile_result_t persist(const qr_profile_t *p, uint64_t revision, bool create_only,
                                   char *buf, const mutation_t *mutation)
{
    char *text = encode_json(p, revision);
    if (!text) return fail(QR_PROFILE_ERROR, "no_memory");
    size_t len = strlen(text);
    data_status_t status = DATA_LIMIT;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    if (mutation) {
        status = data_write_guarded(PROFILE_PATH, text, len, revision, false,
                                    mutation->current, mutation->ctx);
    }
#endif
    if (!mutation && len <= DATA_FILE_MAX) {
        status = data_write(PROFILE_PATH, text, len, revision, create_only);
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

/* The durable marker is independent of the file's lifetime. A committed
 * file without a marker means power may have failed before data_mark().
 * In that case validate DATA and finish marking without ever opening NVS. */
static qr_profile_result_t current(qr_profile_t *p, char *buf, bool allow_migration)
{
    bool marked = false;
    data_status_t status = data_marked(DATA_QRP1_DONE, &marked);
    if (status != DATA_OK) return store_failure(status);
    // A voice edit may only operate on a previously loaded DATA snapshot.
    // Never let a rejected or cancelled tool bootstrap an import or marker.
    if (!marked && !allow_migration) return fail(QR_PROFILE_ERROR, "migration_incomplete");
    size_t len = 0;
    status = data_read(PROFILE_PATH, buf, DATA_FILE_MAX, &len);
    if (status == DATA_OK) {
        cJSON *root = s31_json_parse_uint(buf, len, DATA_FILE_MAX, 6, 64, NULL);
        bool valid = decode_json(p, root);
        cJSON_Delete(root);
        if (!valid) return fail(QR_PROFILE_INVALID, "profile_invalid");
    } else if (status == DATA_NOT_FOUND) {
        if (marked) return QR_PROFILE_OK; /* Deleted: blank guest, never re-import. */
        qr_profile_result_t result = legacy(p, buf);
        if (result != QR_PROFILE_OK) return result;
        if (p->revision) {
            result = persist(p, p->revision, true, buf, NULL);
            if (result != QR_PROFILE_OK) return result;
        }
    } else {
        return store_failure(status);
    }
    if (!marked && data_mark(DATA_QRP1_DONE) != DATA_OK) return fail(QR_PROFILE_ERROR, "marker_failed");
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
    MIGRATE, LOAD, VOICE_SAVE, IDLE_SAVE, MEMORY_EDIT,
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    WEB_SAVE, PERSONA_SAVE,
#endif
} operation_t;

#if defined(S31_WAVE4) && S31_WAVE4 == 1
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
    qr_profile_result_t result = persist(stored, stored->revision, false, buf, m);
    // After PREPARE only persistence and exact readback decide the outcome.
    // A stale session must suppress its ACK separately.
    if (result == QR_PROFILE_OK) *verified = *stored;
    return result;
}
#endif

static qr_profile_result_t access_record(qr_profile_t *p, operation_t op, const mutation_t *mutation)
{
    bool writing = op == VOICE_SAVE || op == IDLE_SAVE;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    writing = writing || op == WEB_SAVE || op == PERSONA_SAVE;
#endif
    if (op != MIGRATE && (!p || (writing && !qr_profile_valid(p)))) return QR_PROFILE_INVALID;
    if (op == LOAD) memset(p, 0, sizeof(*p));
    if (atomic_flag_test_and_set(&busy)) return QR_PROFILE_BUSY;
    qr_profile_result_t result;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    // Capture both boundaries. An RX transition during the DATA read
    // cannot turn an already restricted save into a full profile edit.
    if (op == WEB_SAVE && atomic_load(&session_active)) op = PERSONA_SAVE;
#endif
    /* If a wake starts after this check, its load sees BUSY (blank guest)
     * or the committed snapshot. No second profile is put on the RX stack. */
    if (op == IDLE_SAVE && atomic_load(&session_active)) {
        result = QR_PROFILE_BUSY;
    } else if (!data_store_ready()) {
        result = fail(QR_PROFILE_ERROR, "data_unavailable");
    } else {
        qr_profile_t *stored = scratch(sizeof(*stored));
        char *buf = scratch(DATA_FILE_MAX + 1);
        if (!stored || !buf) {
            result = fail(QR_PROFILE_ERROR, "no_memory");
        } else {
            result = current(stored, buf, op != MEMORY_EDIT);
            if (result == QR_PROFILE_OK && op == LOAD) *p = *stored;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
            if (result == QR_PROFILE_OK && op == MEMORY_EDIT) {
                result = mutate_record(stored, buf, mutation, p);
            }
#else
            (void)mutation;
#endif
            if (result == QR_PROFILE_OK && writing) {
                if (p->revision != stored->revision) {
                    result = fail(QR_PROFILE_CONFLICT, "revision_conflict");
#if defined(S31_WAVE4) && S31_WAVE4 == 1
                } else if ((op == PERSONA_SAVE || (op == WEB_SAVE && atomic_load(&session_active))) &&
                           !same_people(stored, p)) {
                    result = QR_PROFILE_BUSY;
                } else if (!memory_changes_allowed(stored, p)) {
                    result = fail(QR_PROFILE_INVALID, "memory_invalid");
#endif
                } else if (!same_values(stored, p)) {
                    if (p->revision == UINT64_MAX) {
                        result = fail(QR_PROFILE_ERROR, "revision_limit");
                    } else {
                        uint64_t next = p->revision + 1;
                        /* Under the profile lock and revision check, an explicit
                         * save may replace a tombstone (also read as revision 0).
                         * Only legacy import must require a never-used path. */
                        result = persist(p, next, false, buf, NULL);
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

qr_profile_result_t qr_profile_migrate(void)
{
    return access_record(NULL, MIGRATE, NULL);
}

qr_profile_result_t qr_profile_load(qr_profile_t *p)
{
    return access_record(p, LOAD, NULL);
}

qr_profile_result_t qr_profile_save(qr_profile_t *p)
{
    return access_record(p, VOICE_SAVE, NULL);
}

qr_profile_result_t qr_profile_save_when_idle(qr_profile_t *p)
{
    return access_record(p, IDLE_SAVE, NULL);
}

#if defined(S31_WAVE4) && S31_WAVE4 == 1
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
#endif

#endif /* QR_PROFILE_DATA */

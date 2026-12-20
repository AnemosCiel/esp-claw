// SPDX-License-Identifier: Apache-2.0
#include "store_priv.h"
#include "txn/catalog.h"
#include "data_mount.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

// All callers transfer private snapshots. Only a synchronous waiter owns a
// reference to the reply; the asynchronous path stores no engine pointers.
typedef enum { BOOT, READ_FILE, WRITE_FILE, DELETE_FILE, MARKED, MARK, GET_KV, SET_KV, CATALOG } op_t;

typedef struct {
    op_t op;
    union {
        char path[DS_NAME_CAP];
        ds_domain_t domain;
        data_marker_t marker;
        ds_catalog_query_t query;
    };
    bool flag;
    uint64_t revision;
    ds_guard_t guard;
    data_kv_done_t done;
    SemaphoreHandle_t notify;
    data_status_t status;
    size_t cap, len;
    _Alignas(data_catalog_entry_t) unsigned char bytes[];
} request_t;

static atomic_flag started = ATOMIC_FLAG_INIT;
static atomic_bool volume_opened;
static _Atomic(const char *) failure = "store_not_started";
static _Atomic(data_kv_guard_t) kv_guard;
static QueueHandle_t mailbox;
static TaskHandle_t owner;

void *ds_alloc(size_t n)
{
    return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

void ds_free(void *memory, size_t n)
{
    if (!memory) return;
    volatile unsigned char *p = memory;
    while (n--) *p++ = 0;
    heap_caps_free(memory);
}

const char *data_status_name(data_status_t status)
{
    static const char *const names[] = {
        "ok", "not_found", "exists", "invalid", "busy", "io", "full", "read_only",
        "limit", "rate", "cancelled", "conflict"
    };
    return (unsigned)status < sizeof(names) / sizeof(*names) ? names[status] : "unknown";
}

data_status_t ds_fault(const char *reason)
{
    atomic_store(&failure, reason);
    return DATA_READ_ONLY;
}

bool data_store_ready(void)
{
    return atomic_load(&failure) == NULL && data_mount_ready();
}

bool data_store_volume_ready(void)
{
    return atomic_load(&volume_opened);
}

const char *data_store_reason(void)
{
    const char *reason = atomic_load(&failure);
    return reason ? reason : data_mount_reason();
}

static data_status_t boot(void)
{
    atomic_store(&failure, "store_mounting");
    atomic_store(&volume_opened, false);
    if (data_mount_open() != ESP_OK) {
        const char *reason = data_mount_reason();
        return ds_fault(reason && *reason ? reason : "mount_failed");
    }
    atomic_store(&volume_opened, true);
    ds_kv_reset();
    atomic_store(&failure, "store_recovery");
    data_status_t rc = ds_recover();
    if (rc == DATA_OK) atomic_store(&failure, NULL);
    else if (rc != DATA_READ_ONLY) ds_fault(rc == DATA_FULL ? "journal_full" : "journal_io");
    return rc;
}

static data_status_t execute(request_t *r)
{
    if (r->op == BOOT) return boot();
    if (!data_store_ready()) return DATA_READ_ONLY;
    if (!ds_active(r->guard)) return DATA_CANCELLED;
    switch (r->op) {
    case READ_FILE:
        return ds_read(r->path, r->bytes, r->cap, &r->len);
    case CATALOG:
        return ds_catalog_run(&r->query, r->bytes, r->cap);
    case WRITE_FILE:
    case DELETE_FILE:
        return ds_update(r->path, r->bytes, r->len, r->revision, r->flag,
                         r->op == DELETE_FILE, r->guard);
    case MARK:
    case MARKED:
        return ds_marker(r->marker, r->op == MARK, &r->flag);
    case GET_KV:
    case SET_KV:
        return ds_kv(&r->domain, r->op == SET_KV, r->bytes, &r->len, r->guard);
    default:
        return DATA_INVALID;
    }
}

static void release(request_t *r)
{
    ds_free(r, sizeof(*r) + r->cap);
}

static void service(void *arg)
{
    (void)arg;
    for (;;) {
        request_t *r;
        if (xQueueReceive(mailbox, &r, portMAX_DELAY) != pdTRUE) continue;
        r->status = execute(r);
        if (r->status == DATA_OK && !data_mount_ready()) r->status = DATA_READ_ONLY;
        if (r->done) {
            bool ok = r->status == DATA_OK && ds_active(r->guard);
            bool read = ok && r->op == GET_KV;
            r->done(r->guard.id, ok, read ? (const char *)r->bytes : NULL, read ? r->len : 0);
            release(r);
        } else {
            // No further access after waking the (possibly higher priority) waiter.
            xSemaphoreGive(r->notify);
        }
    }
}

static request_t *make_request(op_t op, size_t cap)
{
    request_t *r = ds_alloc(sizeof(*r) + cap);
    if (r) {
        r->op = op;
        r->cap = r->len = cap;
    }
    return r;
}

static data_status_t wait_result(request_t *r)
{
    if (r->op != BOOT && !data_store_ready()) return DATA_READ_ONLY;
    if (xTaskGetCurrentTaskHandle() == owner) return DATA_BUSY;
    r->notify = xSemaphoreCreateBinary();
    if (!r->notify) return DATA_BUSY;
    data_status_t status = DATA_BUSY;
    if (xQueueSend(mailbox, &r, 0) == pdTRUE) {
        // Never abandon a queued request or let a borrowed stack escape.
        while (xSemaphoreTake(r->notify, portMAX_DELAY) != pdTRUE) {}
        status = r->status;
    }
    vSemaphoreDelete(r->notify);
    return status;
}

static data_status_t start_owner(void)
{
    request_t *r = make_request(BOOT, 0);
    if (!r) return ds_fault("store_no_memory");
    data_status_t rc = wait_result(r);
    release(r);
    if (rc == DATA_BUSY) return ds_fault("store_busy");
    return rc;
}

data_status_t data_store_start(void)
{
    if (atomic_flag_test_and_set(&started)) return data_store_ready() ? DATA_OK : DATA_READ_ONLY;
    mailbox = xQueueCreate(6, sizeof(request_t *));
    if (!mailbox) return ds_fault("store_queue");
    if (xTaskCreatePinnedToCoreWithCaps(service, "store", 12 * 1024, NULL, 4, &owner, 0,
                                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
        vQueueDelete(mailbox);
        mailbox = NULL;
        return ds_fault("store_task");
    }
    return start_owner();
}

#ifdef DATA_STORE_TEST
data_status_t data_test_reboot(void)
{
    return start_owner();
}
#endif

static data_status_t file_request(op_t op, const char *rel, const void *input, void *output,
                                  size_t n, size_t *len, uint64_t rev, bool create_only,
                                  ds_guard_t guard)
{
    if (len) *len = 0;
    if (!ds_public_path(rel)) return DATA_INVALID;
    if (!data_store_ready()) return DATA_READ_ONLY;
    if (n > DATA_FILE_MAX) return DATA_LIMIT;
    request_t *r = make_request(op, n);
    if (!r) return DATA_BUSY;
    strcpy(r->path, rel);
    r->revision = rev;
    r->flag = create_only;
    r->guard = guard;
    if (input && n) memcpy(r->bytes, input, n);
    data_status_t rc = wait_result(r);
    if (rc == DATA_OK && len) {
        memcpy(output, r->bytes, r->len);
        *len = r->len;
    }
    release(r);
    return rc;
}

data_status_t data_read(const char *rel, void *buf, size_t cap, size_t *len)
{
    if (!buf || !len) return DATA_INVALID;
    return file_request(READ_FILE, rel, NULL, buf, cap > DATA_FILE_MAX ? DATA_FILE_MAX : cap,
                        len, 0, false, (ds_guard_t){0});
}

data_status_t data_write(const char *rel, const void *buf, size_t len,
                         uint64_t revision, bool create_only)
{
    if (!buf || !len) return DATA_INVALID;
    return file_request(WRITE_FILE, rel, buf, NULL, len, NULL, revision, create_only, (ds_guard_t){0});
}

#if defined(S31_WAVE4) && S31_WAVE4 == 1
data_status_t data_write_guarded(const char *rel, const void *buf, size_t len,
                                 uint64_t revision, bool create_only,
                                 bool (*current)(void *), void *ctx)
{
    if (!buf || !len || !current) return DATA_INVALID;
    return file_request(WRITE_FILE, rel, buf, NULL, len, NULL, revision, create_only,
                        (ds_guard_t){.file_current = current, .ctx = ctx});
}
#endif

data_status_t data_delete(const char *rel, uint64_t revision)
{
    return file_request(DELETE_FILE, rel, NULL, NULL, 0, NULL, revision, false, (ds_guard_t){0});
}

data_status_t data_catalog_list(data_catalog_entry_t *entries, size_t cap,
                                size_t *count, uint64_t *rev)
{
    if (!count || !rev || (cap && !entries)) return DATA_INVALID;
    *count = 0;
    *rev = 0;
    if (cap > DATA_CATALOG_MAX) cap = DATA_CATALOG_MAX;
    request_t *r = make_request(CATALOG, cap * sizeof(*entries));
    if (!r) return DATA_BUSY;
    r->query.op = CAT_LIST;
    data_status_t rc = wait_result(r);
    if (rc == DATA_OK) {
        *count = r->query.count;
        *rev = r->query.rev;
        if (*count) memcpy(entries, r->bytes, *count * sizeof(*entries));
    }
    release(r);
    return rc;
}

data_status_t data_catalog_read(const char *rel, uint64_t expected_rev,
                                void *buf, size_t cap, data_catalog_entry_t *info)
{
    if (!ds_catalog_path(rel) || !info || (!buf && cap)) return DATA_INVALID;
    if (cap > DATA_FILE_MAX) cap = DATA_FILE_MAX;
    request_t *r = make_request(CATALOG, cap);
    if (!r) return DATA_BUSY;
    r->query.op = CAT_READ;
    strcpy(r->query.files[0].rel, rel);
    r->query.rev = expected_rev;
    data_status_t rc = wait_result(r);
    if (rc == DATA_OK && buf && r->query.files[0].size > cap) rc = DATA_LIMIT;
    if (rc == DATA_OK) {
        *info = r->query.files[0];
        if (buf) memcpy(buf, r->bytes, info->size);
    }
    release(r);
    return rc;
}

static data_status_t submit_edits(const data_catalog_edit_t *edits, size_t count,
                                  data_catalog_guard_t guard, void *ctx,
                                  uint64_t *new_rev, bool seeding)
{
    if (!edits || !count || count > 2) return DATA_INVALID;
    size_t bytes = 0;
    for (size_t i = 0; i < count; ++i) {
        const data_catalog_edit_t *e = &edits[i];
        if (!ds_catalog_path(e->rel) || (seeding && (e->expected_rev || e->deleting)) ||
            (e->deleting ? e->data || e->size || !e->expected_rev : !e->data || !e->size)) {
            return DATA_INVALID;
        }
        size_t limit = !strncmp(e->rel, "skills/", 7) ? DATA_CATALOG_SKILL_MAX : DATA_CATALOG_SOURCE_MAX;
        if (e->size > limit) return DATA_LIMIT;
        bytes += e->size;
    }
    if (count == 2 && (edits[0].deleting != edits[1].deleting ||
                       !ds_catalog_pair(edits[0].rel, edits[1].rel))) return DATA_INVALID;
    request_t *r = make_request(CATALOG, bytes);
    if (!r) return DATA_BUSY;
    ds_catalog_query_t *q = &r->query;
    q->op = seeding ? CAT_SEED : CAT_APPLY;
    q->guard = guard;
    q->ctx = ctx;
    q->count = count;
    size_t offset = 0;
    for (size_t i = 0; i < count; ++i) {
        q->edits[i] = edits[i];
        strcpy(q->files[i].rel, edits[i].rel);
        q->edits[i].rel = q->files[i].rel;
        if (edits[i].size) {
            memcpy(r->bytes + offset, edits[i].data, edits[i].size);
            q->edits[i].data = r->bytes + offset;
            offset += edits[i].size;
        }
    }
    data_status_t rc = wait_result(r);
    if (rc == DATA_OK && new_rev) *new_rev = q->rev;
    release(r);
    return rc;
}

data_status_t data_catalog_apply(const data_catalog_edit_t *edits, size_t count,
                                data_catalog_guard_t guard, void *ctx, uint64_t *new_rev)
{
    return submit_edits(edits, count, guard, ctx, new_rev, false);
}

data_status_t data_catalog_seed(const data_catalog_edit_t *edits, size_t count, uint64_t *new_rev)
{
    return submit_edits(edits, count, NULL, NULL, new_rev, true);
}

static data_status_t marker_request(data_marker_t marker, bool *done)
{
    if (marker != DATA_SEED_DONE && marker != DATA_QRP1_DONE) return DATA_INVALID;
    request_t *r = make_request(done ? MARKED : MARK, 0);
    if (!r) return DATA_BUSY;
    r->marker = marker;
    data_status_t rc = wait_result(r);
    if (done && rc == DATA_OK) *done = r->flag;
    release(r);
    return rc;
}

data_status_t data_marked(data_marker_t marker, bool *done)
{
    return done ? marker_request(marker, done) : DATA_INVALID;
}

data_status_t data_mark(data_marker_t marker)
{
    return marker_request(marker, NULL);
}

static data_status_t kv_request(bool write, uint8_t slot, const char *script, const char *key,
                                const void *input, void *output, size_t n, size_t *len,
                                uint64_t id, data_kv_done_t done)
{
    if (len) *len = 0;
    if (!ds_domain_valid(slot, script, key) || (write && n && !input)) return DATA_INVALID;
    if (!data_store_ready()) return DATA_READ_ONLY;
    if (n > DATA_KV_VALUE_MAX) return DATA_LIMIT;
    request_t *r = make_request(write ? SET_KV : GET_KV, n);
    if (!r) return DATA_BUSY;
    r->domain.slot = slot;
    strcpy(r->domain.script, script);
    strcpy(r->domain.key, key);
    if (write && n) memcpy(r->bytes, input, n);
    if (done) {
        r->guard = (ds_guard_t){.current = atomic_load(&kv_guard), .id = id};
        r->done = done;
        if (xQueueSend(mailbox, &r, 0) == pdTRUE) return DATA_OK;
        release(r);
        return DATA_BUSY;
    }
    data_status_t rc = wait_result(r);
    if (rc == DATA_OK && !write) {
        memcpy(output, r->bytes, r->len);
        *len = r->len;
    }
    release(r);
    return rc;
}

data_status_t data_kv_get(uint8_t slot, const char *script, const char *key,
                          void *buf, size_t cap, size_t *len)
{
    if (!buf || !len) return DATA_INVALID;
    return kv_request(false, slot, script, key, NULL, buf, cap > DATA_KV_VALUE_MAX ?
                      DATA_KV_VALUE_MAX : cap, len, 0, NULL);
}

data_status_t data_kv_set(uint8_t slot, const char *script, const char *key,
                          const void *buf, size_t len)
{
    return kv_request(true, slot, script, key, buf, NULL, len, NULL, 0, NULL);
}

void data_kv_set_guard(data_kv_guard_t is_current)
{
    atomic_store(&kv_guard, is_current);
}

bool data_kv_submit(uint64_t id, uint8_t slot, const char *script, const char *key,
                    bool write, const char *value, size_t length, data_kv_done_t done)
{
    if (!done || (!write && length)) return false;
    return kv_request(write, slot, script, key, value, NULL, write ? length : DATA_KV_VALUE_MAX,
                      NULL, id, done) == DATA_OK;
}

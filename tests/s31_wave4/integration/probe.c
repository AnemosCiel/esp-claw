// SPDX-License-Identifier: Apache-2.0
// Exactly one process per boot. All file access goes through the DATA owner.
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "data_catalog.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#include "qr_memory.h"
#include "qr_volume.h"
#include "store_priv.h"

_Static_assert(QR_PROFILE_COUNT == 3 && QR_MEMORY_COUNT == 10 && QR_MEMORY_BYTES == 128, "W4 ABI");
void nor_load(void);
void nor_save(void);
void web_request(const char *mode);
unsigned txn_syncs(void);

static const char people[] = "profile/people.json", volume[] = "profile/volume.json";
static const char *cut;
static bool torn, cancel_memory, stale, supersede;
static unsigned opens;

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out)
{
    assert(mode == NVS_READONLY && !strcmp(name, "qwen_profile") && out && !opens);
    ++opens;
    return ESP_ERR_NVS_NOT_FOUND;
}

data_status_t data_test_cut(const char *stage)
{
    if (!strcmp(stage, "after_data")) {
        if (cancel_memory) stale = true;
        if (supersede) {
            supersede = false;
            assert(qr_volume_set_guarded(69, 0, NULL, NULL));
        }
    }
    if (cut && !strcmp(stage, cut)) {
        if (strstr(stage, "_torn")) {
            // txn.c itself writes the partial sector before returning DATA_IO.
            torn = true;
            return DATA_IO;
        }
        nor_save();
        assert(!fflush(stdout));
        _Exit(73); // no cleanup, no opportunity to complete the transaction
    }
    return DATA_OK;
}

static bool current(void *ctx)
{
    return !ctx || *(bool *)ctx;
}

static bool fresh_turn(void *ctx)
{
    assert(xTaskGetCurrentTaskHandle() && ctx == &stale);
    return !stale;
}

static void state(int level, bool muted, bool saved)
{
    qr_volume_state_t v = qr_volume_get();
    assert(v.level == level && v.muted == muted && v.saved == saved);
}

static void tick(int64_t us)
{
    host_advance(us);
    qr_volume_poll();
}

static qr_profile_t load(void)
{
    qr_profile_t p;
    assert(qr_profile_load(&p) == QR_PROFILE_OK && qr_profile_valid(&p));
    return p;
}

static void edit(qr_profile_t *p, qr_memory_request_t *req, unsigned index)
{
    qr_profile_t verified;
    assert(qr_memory_mutate(p->active, p->revision, req, fresh_turn, &stale, &verified) == QR_PROFILE_OK);
    assert(verified.active == p->active && verified.revision == p->revision + 1);
    assert(!strcmp(verified.people[p->active - 1].memories[index], req->text));
    *p = load();
    assert(verified.revision == p->revision && p->active == verified.active);
    assert(!strcmp(p->people[p->active - 1].memories[index], req->text));
}

static void populate(void)
{
    qr_profile_t p = load(), unused;
    assert(!p.active && !p.revision && opens == 1);
    state(100, false, false);
    qr_memory_request_t add = {.op = QR_MEMORY_ADD, .text = "guest"};
    assert(qr_memory_mutate(0, 1, &add, current, NULL, &unused) == QR_PROFILE_INVALID);
    strcpy(p.soul, "shared");
    strcpy(p.styles[1], "calm");
    for (unsigned slot = 1; slot <= 3; ++slot) {
        p.active = slot;
        snprintf(p.people[slot - 1].relation, 121, "person%u", slot);
        assert(qr_profile_save_when_idle(&p) == QR_PROFILE_OK);
        for (unsigned i = 0; i < 10; ++i) {
            memset(add.text, 0, sizeof(add.text));
            snprintf(add.text, sizeof(add.text), "slot%u item%u", slot, i);
            edit(&p, &add, i);
        }
        strcpy(add.text, "overflow item");
        assert(qr_memory_mutate(slot, p.revision, &add, current, NULL, &unused) == QR_PROFILE_INVALID);
        qr_memory_request_t update = {.op = QR_MEMORY_UPDATE, .text = "updated"};
        assert(qr_memory_id(&p, 4, update.id));
        edit(&p, &update, 4);
        qr_memory_request_t remove = {.op = QR_MEMORY_DELETE};
        strcpy(remove.id, update.id);
        assert(qr_memory_mutate(slot, p.revision, &remove, current, NULL, &unused) == QR_PROFILE_INVALID);
        assert(qr_memory_id(&p, 2, remove.id));
        edit(&p, &remove, 2);
        assert(!qr_memory_id(&p, 2, remove.id));
        memset(add.text, 0, sizeof(add.text));
        strcpy(add.text, "refilled");
        edit(&p, &add, 2);
        if (slot == 1) {
            unsigned syncs = txn_syncs();
            assert(qr_volume_set_guarded(31, -1, current, NULL));
            tick(400000);
            assert(qr_volume_set_guarded(47, 1, current, NULL));
            tick(499999);
            state(47, true, false);
            assert(txn_syncs() == syncs);
            tick(1);
            state(47, true, true);
            assert(txn_syncs() == syncs + 3);
        }
    }
}

static void reject(qr_profile_t *p)
{
    bool no = false;
    qr_profile_t out = {.revision = 999};
    qr_memory_request_t req = {.op = QR_MEMORY_DELETE};
    assert(qr_memory_id(p, 0, req.id));
    assert(qr_memory_mutate(1, p->revision, &req, current, NULL, &out) == QR_PROFILE_CONFLICT);
    assert(qr_memory_mutate(3, p->revision - 1, &req, current, NULL, &out) == QR_PROFILE_CONFLICT);
    qr_profile_t wrong = *p;
    wrong.active = 1;
    assert(qr_memory_id(&wrong, 0, req.id));
    assert(qr_memory_mutate(3, p->revision, &req, current, NULL, &out) == QR_PROFILE_INVALID);
    assert(qr_memory_id(p, 0, req.id));
    assert(qr_memory_mutate(3, p->revision, &req, current, &no, &out) == QR_PROFILE_ERROR);
    assert(!strcmp(qr_profile_diag(), "data_cancelled") && out.revision == 999);
    assert(data_write_guarded(volume, "bad", 3, 1, false, current, &no) == DATA_CANCELLED);
    assert(!qr_volume_set_guarded(1, 0, current, &no));
    tick(1000000);
    state(47, true, true);
    qr_profile_session_active(true);
    wrong = *p;
    strcpy(wrong.soul, "pending");
    --wrong.revision;
    assert(qr_profile_save_web(&wrong, true) == QR_PROFILE_CONFLICT);
    ++wrong.revision;
    for (unsigned i = 0; i < QR_PROFILE_COUNT; ++i) {
        for (unsigned j = 0; j < QR_MEMORY_COUNT; ++j) {
            wrong.people[i].memories[j][0] = 0;
            assert(qr_profile_save_web(&wrong, true) == QR_PROFILE_BUSY);
            wrong.people[i] = p->people[i];
        }
    }
    p->active = 2;
    assert(qr_profile_save_when_idle(p) == QR_PROFILE_BUSY);
    qr_profile_session_active(false);
}

static void guest(qr_profile_t *p)
{
    qr_profile_t out = {.revision = 999};
    qr_memory_request_t req = {.op = QR_MEMORY_ADD, .text = "not attributed"};
    assert(!p->active && p->revision && !qr_memory_id(p, 0, req.id));
    assert(qr_memory_mutate(0, p->revision, &req, current, NULL, &out) == QR_PROFILE_INVALID);
    assert(qr_memory_mutate(3, p->revision, &req, current, NULL, &out) == QR_PROFILE_CONFLICT);
    assert(out.revision == 999);
}

static void late_cancel(qr_profile_t *p)
{
    qr_memory_request_t req = {.op = QR_MEMORY_DELETE};
    assert(qr_memory_id(p, 0, req.id));
    unsigned syncs = txn_syncs();
    cancel_memory = true;
    qr_profile_t out = {.revision = 999};
    assert(qr_memory_mutate(3, p->revision, &req, fresh_turn, &stale, &out) == QR_PROFILE_ERROR);
    assert(stale && !strcmp(qr_profile_diag(), "data_cancelled") && out.revision == 999);
    cancel_memory = false;
    assert(txn_syncs() == syncs + 1);
    supersede = true;
    assert(qr_volume_set_guarded(17, 0, current, NULL));
    tick(500000);
    state(69, false, false);
    assert(!supersede && txn_syncs() == syncs + 2);
    // Reboot before the replacement is due. Neither staged value may appear.
}

static void fault(const char *name)
{
    bool blank = !strcmp(name, "blank");
    assert(!data_store_ready() && data_store_volume_ready() == !blank);
    assert(!strcmp(data_store_reason(), blank ? "storage_invalid_or_uninitialized" : name));
    qr_profile_t p = {0};
    assert(qr_profile_migrate() == QR_PROFILE_ERROR && qr_profile_load(&p) == QR_PROFILE_ERROR);
    p.active = 1;
    assert(qr_profile_save_when_idle(&p) == QR_PROFILE_ERROR);
    qr_memory_request_t req = {.op = QR_MEMORY_ADD, .text = "unavailable"};
    assert(qr_memory_mutate(1, 1, &req, current, NULL, &p) == QR_PROFILE_ERROR);
    assert(data_write_guarded(people, "bad", 3, 1, false, current, NULL) == DATA_READ_ONLY);
    qr_volume_init();
    state(100, false, false);
    assert(qr_volume_set_guarded(20, 1, current, NULL));
    tick(500000);
    tick(2000000);
    state(20, true, false);
    assert(!opens);
    puts(data_store_reason());
}

static void dump(const char *path)
{
    char data[DATA_FILE_MAX];
    size_t len;
    assert(data_read(path, data, sizeof(data), &len) == DATA_OK && len);
    assert(fwrite(data, 1, len, stdout) == len);
    putchar('\n');
    data_catalog_entry_t info;
    assert(data_catalog_read(path, 0, NULL, 0, &info) == DATA_INVALID);
    data_catalog_edit_t e = {.rel = path, .data = "bad", .size = 3};
    uint64_t rev;
    assert(data_catalog_apply(&e, 1, NULL, NULL, &rev) == DATA_INVALID);
}

static void snapshot(void)
{
    qr_profile_t p = load();
    qr_volume_state_t v = qr_volume_get();
    printf("[%" PRIu64 ",%u,%u,%d,%d]\n", p.revision, p.active, v.level, v.muted, v.saved);
    dump(people);
    dump(volume);
    data_catalog_entry_t rows[DATA_CATALOG_MAX];
    size_t count;
    uint64_t rev;
    assert(data_catalog_list(rows, DATA_CATALOG_MAX, &count, &rev) == DATA_OK && count);
    printf("[%" PRIu64, rev);
    for (size_t i = 0; i < count; ++i) {
        printf(",[\"%s\",%" PRIu64 ",%zu,%" PRIu32 "]", rows[i].rel, rows[i].rev, rows[i].size, rows[i].crc32);
    }
    puts("]");
}

int main(int argc, char **argv)
{
    assert(argc == 2 || argc == 3);
    const char *op = argv[1];
    nor_load();
    data_status_t rc = data_store_start();
    if (rc != DATA_OK) {
        fault(op);
        nor_save();
        return 0;
    }
    assert(data_store_ready() && qr_profile_migrate() == QR_PROFILE_OK);
    qr_volume_init();
    qr_profile_t p = load();
    if (argc == 3) cut = argv[2];
    if (!strcmp(op, "populate")) populate();
    else if (!strncmp(op, "web", 3)) web_request(op);
    else if (!strcmp(op, "reject")) reject(&p);
    else if (!strcmp(op, "guest")) guest(&p);
    else if (!strcmp(op, "cancel")) late_cancel(&p);
    else if (!strcmp(op, "people")) {
        qr_memory_request_t req = {.op = QR_MEMORY_UPDATE, .text = "durable edit"};
        assert(qr_memory_id(&p, 8, req.id));
        qr_profile_t out;
        qr_profile_result_t result = qr_memory_mutate(p.active, p.revision, &req, fresh_turn, &stale, &out);
        assert(result == (cut ? QR_PROFILE_ERROR : QR_PROFILE_OK));
    } else if (!strcmp(op, "volume")) {
        assert(qr_volume_set_guarded(88, 0, current, NULL));
        tick(500000);
        state(88, false, !cut);
    } else assert(!strcmp(op, "cold") || !strcmp(op, "recovery"));
    if (cut) {
        assert(torn && !data_store_ready());
        nor_save();
        return 73;
    }
    assert(data_store_ready() && opens == (unsigned)!strcmp(op, "populate"));
    snapshot();
    nor_save();
    return 0;
}

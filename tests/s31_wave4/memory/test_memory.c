// SPDX-License-Identifier: Apache-2.0
#include "qr_memory.h"
#include "qr_volume.h"
#include "esp_timer.h"
#include "data_catalog.h"
#include "store_host.h"
#include "store_priv.h"
#include "freertos/FreeRTOS.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(QR_PROFILE_COUNT == 3 && QR_MEMORY_COUNT == 10 && QR_MEMORY_BYTES == 128,
               "dedicated memory limits");
void txn_profile_migrate(void);
unsigned txn_profile_nvs_reads(void);

static unsigned checks, prepares, commits;
#define CHECK(expr) do { \
    if (!(expr)) { fprintf(stderr, "memory4 failed at line %d\n", __LINE__); exit(1); } \
    ++checks; \
} while (0)

static const char people[] = "profile/people.json";
static const char volume[] = "profile/volume.json";
static qr_profile_t p;
static bool live = true;
static const char *cancel_at, *error_at;
static bool fail_readback;
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t event = PTHREAD_COND_INITIALIZER;
static bool pause_writer, staged;

data_status_t data_test_cut(const char *stage)
{
    if (!strcmp(stage, "prepare_sync")) ++prepares;
    if (!strcmp(stage, "commit_sync")) ++commits;
    if (cancel_at && !strcmp(cancel_at, stage)) {
        cancel_at = NULL;
        live = false;
    }
    if (error_at && !strcmp(error_at, stage)) {
        error_at = NULL;
        return DATA_IO;
    }
    if (fail_readback && !strcmp(stage, "after_cleanup")) {
        fail_readback = false;
        host_fail_allocation();
    }
    if (!strcmp(stage, "after_data")) {
        pthread_mutex_lock(&gate);
        if (pause_writer) {
            staged = true;
            pthread_cond_signal(&event);
            while (pause_writer) pthread_cond_wait(&event, &gate);
        }
        pthread_mutex_unlock(&gate);
    }
    return DATA_OK;
}

static bool current(void *ctx)
{
    // The RTOS shim exposes a non-NULL task only on the real store owner.
    if (!xTaskGetCurrentTaskHandle() || ctx != &live) abort();
    return live;
}

static qr_profile_result_t apply(const qr_memory_request_t *r)
{
    return qr_memory_mutate(p.active, p.revision, r, current, &live, &p);
}

static void reload(void)
{
    qr_profile_t actual;
    CHECK(qr_profile_load(&actual) == QR_PROFILE_OK);
    CHECK(!memcmp(&actual, &p, sizeof(p)));
}

static void reject(qr_memory_request_t r)
{
    qr_profile_t before = p;
    unsigned n = prepares;
    CHECK(apply(&r) == QR_PROFILE_INVALID);
    CHECK(n == prepares && !memcmp(&p, &before, sizeof(p)));
}

static void accept(qr_memory_request_t r)
{
    uint64_t rev = p.revision;
    unsigned writes = prepares, syncs = commits;
    CHECK(apply(&r) == QR_PROFILE_OK);
    CHECK(p.revision == rev + 1 && prepares == writes + 1 && commits == syncs + 1);
    reload();
}

static void validation(void)
{
    const qr_memory_request_t add = {.op = QR_MEMORY_ADD, .text = "示例"};
    CHECK(qr_memory_mutate(0, p.revision, &add, current, &live, &p) == QR_PROFILE_INVALID);
    CHECK(qr_memory_mutate(4, p.revision, &add, current, &live, &p) == QR_PROFILE_INVALID);
    CHECK(qr_memory_mutate(1, p.revision, &add, current, &live, &p) == QR_PROFILE_CONFLICT);
    CHECK(qr_memory_mutate(3, 0, &add, current, &live, &p) == QR_PROFILE_INVALID);
    CHECK(qr_memory_mutate(3, p.revision, NULL, current, &live, &p) == QR_PROFILE_INVALID);
    CHECK(qr_memory_mutate(3, p.revision, &add, NULL, &live, &p) == QR_PROFILE_INVALID);
    CHECK(qr_memory_mutate(3, p.revision, &add, current, &live, NULL) == QR_PROFILE_INVALID);
    char buf[QR_MEMORY_ID_CAP];
    CHECK(!qr_memory_id(NULL, 1, buf) && !qr_memory_id(&p, 0, NULL));
    CHECK(!qr_memory_id(&p, 10, buf) && !qr_memory_id(&p, 4, buf));
    reject((qr_memory_request_t){.op = (qr_memory_op_t)99, .text = "x"});
    reject((qr_memory_request_t){.op = QR_MEMORY_DELETE});
    reject((qr_memory_request_t){.op = QR_MEMORY_DELETE, .id = "all"});
    reject((qr_memory_request_t){.op = QR_MEMORY_UPDATE, .text = "x"});
    reject((qr_memory_request_t){.op = QR_MEMORY_ADD, .id = "1", .text = "x"});
    qr_memory_request_t bad = add;
    memset(bad.text, 'x', sizeof(bad.text));
    reject(bad);
    bad = (qr_memory_request_t){.op = QR_MEMORY_DELETE};
    memset(bad.id, 'a', sizeof(bad.id));
    reject(bad);
    bad = add;
    bad.text[30] = 'x';
    reject(bad);
    const char *const invalid[] = {
        "", "  　", "\xc2\xa0\xe2\x80\x82", "x\nx", "x\r", "\x7f", "\xc2\x85",
        "\xc0\xaf", "\xe2\x82", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xe2\x80\xae",
        "\xef\xbb\xbf", "\xe2\x80\x8b", "密 码", "密　钥", "验证码", "私钥", "口令",
        "ＡＰＩ＿ＫＥＹ", "api-key", "Pa SSword", "access_TOKEN", "Bearer ", "S K-",
        "secret", "PRIVATE KEY", "PIN:", "令牌", "助记词", "key=", "session_id",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        qr_memory_request_t r = {.op = QR_MEMORY_ADD};
        strcpy(r.text, invalid[i]);
        reject(r);
    }
    reload();
}

static void changes(void)
{
    qr_profile_t before = p;
    qr_memory_request_t add = {.op = QR_MEMORY_ADD, .text = "　2026年，我不想周末7:30起床，8:05更好。  "};
    accept(add);
    CHECK(!strcmp(p.people[2].memories[4], "2026年，我不想周末7:30起床，8:05更好。"));
    CHECK(!memcmp(before.people, p.people, 2 * sizeof(qr_person_t)));
    CHECK(!strcmp(p.soul, before.soul) && !memcmp(p.styles, before.styles, sizeof(p.styles)));
    reject(add);
    qr_memory_request_t edit = {.op = QR_MEMORY_UPDATE, .text = "新内容"};
    CHECK(qr_memory_id(&p, 4, edit.id) && strlen(edit.id) == 32);
    char id[QR_MEMORY_ID_CAP];
    CHECK(qr_memory_id(&p, 4, id) && !strcmp(id, edit.id));
    CHECK(qr_memory_id(&p, 0, id) && strcmp(id, edit.id));
    qr_memory_request_t bad = edit;
    bad.op = QR_MEMORY_DELETE;
    reject(bad);
    bad.op = QR_MEMORY_ADD;
    reject(bad);
    bad = edit;
    strcpy(bad.text, p.people[2].memories[1]);
    reject(bad);
    bad = edit;
    bad.text[0] = 0;
    reject(bad);
    bad = edit;
    bad.id[1] = 'X';
    reject(bad);
    qr_profile_t foreign = p;
    foreign.active = 1;
    bad = edit;
    CHECK(qr_memory_id(&foreign, 0, bad.id));
    reject(bad);
    foreign.active = 0;
    CHECK(!qr_memory_id(&foreign, 0, bad.id));
    accept(edit);
    CHECK(!strcmp(p.people[2].memories[4], edit.text));
    qr_memory_request_t del = {.op = QR_MEMORY_DELETE};
    strcpy(del.id, edit.id);
    reject(del); // Correct current revision, old ID.
    CHECK(qr_memory_id(&p, 4, del.id) && strcmp(del.id, edit.id));
    CHECK(qr_memory_mutate(3, p.revision - 1, &del, current, &live, &p) == QR_PROFILE_CONFLICT);
    accept(del);
    CHECK(!p.people[2].memories[4][0]);
    reject(del);
    qr_memory_request_t limit = {.op = QR_MEMORY_ADD};
    memset(limit.text, 'a', 125);
    memcpy(limit.text + 125, "字", 4);
    accept(limit);
    CHECK(strlen(p.people[2].memories[4]) == QR_MEMORY_BYTES);
    CHECK(qr_memory_id(&p, 1, del.id));
    accept(del);
    CHECK(!p.people[2].memories[1][0] && !strcmp(p.people[2].memories[4], limit.text));
    accept(add);
    CHECK(p.people[2].memories[1][0] && !strcmp(p.people[2].memories[4], limit.text));
}

static void cancellation(void)
{
    const qr_memory_request_t r = {.op = QR_MEMORY_ADD, .text = "事件甲"};
    unsigned before = prepares;
    live = false;
    CHECK(apply(&r) == QR_PROFILE_ERROR && before == prepares);
    CHECK(!strcmp(qr_profile_diag(), "data_cancelled"));
    live = true;
    cancel_at = "after_data";
    CHECK(apply(&r) == QR_PROFILE_ERROR && !cancel_at && !live && before == prepares);
    CHECK(!strcmp(qr_profile_diag(), "data_cancelled"));
    CHECK(data_test_reboot() == DATA_OK);
    reload();
    live = true;
    cancel_at = "after_prepare";
    accept(r);
    CHECK(!cancel_at && !live && p.people[2].memories[5][0]);
    live = true;
    CHECK(data_test_reboot() == DATA_OK);
    reload();
}

static void *writer(void *arg)
{
    qr_profile_result_t *rc = arg;
    *rc = apply(&(qr_memory_request_t){.op = QR_MEMORY_ADD, .text = "事件乙"});
    return NULL;
}

static void web_conflict(void)
{
    qr_profile_t web = p;
    strcpy(web.soul, "编辑");
    qr_profile_result_t rc = QR_PROFILE_ERROR;
    pthread_t thread;
    pause_writer = true;
    CHECK(!pthread_create(&thread, NULL, writer, &rc));
    pthread_mutex_lock(&gate);
    while (!staged) pthread_cond_wait(&event, &gate);
    pthread_mutex_unlock(&gate);
    CHECK(qr_profile_save_when_idle(&web) == QR_PROFILE_BUSY);
    pthread_mutex_lock(&gate);
    pause_writer = false;
    pthread_cond_signal(&event);
    pthread_mutex_unlock(&gate);
    CHECK(!pthread_join(thread, NULL) && rc == QR_PROFILE_OK);
    CHECK(qr_profile_save_when_idle(&web) == QR_PROFILE_CONFLICT);
    reload();
    qr_profile_t stale = p;
    p.active = 1;
    CHECK(qr_profile_save_when_idle(&p) == QR_PROFILE_OK);
    qr_memory_request_t r = {.op = QR_MEMORY_ADD, .text = "事件丙"};
    CHECK(qr_memory_mutate(stale.active, stale.revision, &r, current, &live, &p) == QR_PROFILE_CONFLICT);
    CHECK(qr_memory_mutate(stale.active, p.revision, &r, current, &live, &p) == QR_PROFILE_CONFLICT);
    p.active = 0;
    CHECK(qr_profile_save_when_idle(&p) == QR_PROFILE_OK);
    CHECK(apply(&r) == QR_PROFILE_INVALID);
    CHECK(qr_memory_mutate(1, p.revision, &r, current, &live, &p) == QR_PROFILE_CONFLICT);
    reload();
    p.active = 1;
    CHECK(qr_profile_save_when_idle(&p) == QR_PROFILE_OK);
}

static void web_policy(void)
{
    qr_profile_t edited = p;
    unsigned before = prepares;
    strcpy(edited.people[1].memories[9], "API_KEY");
    CHECK(qr_profile_save_when_idle(&edited) == QR_PROFILE_INVALID);
    CHECK(qr_profile_save(&edited) == QR_PROFILE_INVALID);
    edited = p;
    strcpy(edited.people[0].memories[0], " 　");
    CHECK(qr_profile_save_when_idle(&edited) == QR_PROFILE_INVALID);
    strcpy(edited.people[0].memories[0], "验证码");
    CHECK(qr_profile_save_when_idle(&edited) == QR_PROFILE_INVALID);
    CHECK(prepares == before);
    reload();

    // Create a synthetic, pre-policy QRP2 field without bypassing the real
    // journal. It must not lock users out of unrelated changes or deletion.
    strcpy(p.people[0].memories[9], "old text");
    CHECK(qr_profile_save_when_idle(&p) == QR_PROFILE_OK);
    static char raw[DATA_FILE_MAX + 1];
    size_t n;
    CHECK(data_read(people, raw, DATA_FILE_MAX, &n) == DATA_OK);
    char *marker = strstr(raw, "old text");
    CHECK(marker != NULL);
    memcpy(marker, "password", 8);
    CHECK(data_write(people, raw, n, p.revision, false) == DATA_OK);
    CHECK(data_test_reboot() == DATA_OK);
    CHECK(qr_profile_load(&p) == QR_PROFILE_OK && !strcmp(p.people[0].memories[9], "password"));
    strcpy(p.people[0].relation, "test entry");
    strcpy(p.people[0].memories[0], "  2026年，我不想早起。　");
    CHECK(qr_profile_save_when_idle(&p) == QR_PROFILE_OK);
    CHECK(!strcmp(p.people[0].memories[0], "  2026年，我不想早起。　"));
    reload();
    edited = p;
    strcpy(edited.people[0].memories[9], "TOKEN");
    CHECK(qr_profile_save_when_idle(&edited) == QR_PROFILE_INVALID);
    p.people[0].memories[9][0] = 0;
    CHECK(qr_profile_save_when_idle(&p) == QR_PROFILE_OK);
    CHECK(qr_profile_load(&p) == QR_PROFILE_OK && !p.people[0].memories[9][0]);
}

static void volume_check(void)
{
    qr_volume_init();
    qr_volume_state_t state = qr_volume_get();
    CHECK(state.saved && state.level == 37 && !state.muted);
}

static void volume_tests(void)
{
    data_catalog_entry_t info;
    CHECK(data_write("profile/other.json", "x", 1, 1, false) == DATA_INVALID);
    CHECK(data_write_guarded(volume, "37", 2, 1, false, NULL, &live) == DATA_INVALID);
    CHECK(data_catalog_read(volume, 0, NULL, 0, &info) == DATA_INVALID);
    const data_catalog_edit_t edits[] = {{volume, "37", 2, 0, false}, {"scripts/volume.lua", "x", 1, 0, false}};
    CHECK(data_catalog_apply(edits, 1, NULL, NULL, NULL) == DATA_INVALID);
    CHECK(data_catalog_apply(edits, 2, NULL, NULL, NULL) == DATA_INVALID);
    CHECK(data_catalog_apply(edits + 1, 1, NULL, NULL, NULL) == DATA_OK);
    qr_volume_init();
    CHECK(qr_volume_set_guarded(37, 0, NULL, NULL));
    host_advance(3000000);
    qr_volume_poll();
    CHECK(qr_volume_get().saved);
    CHECK(data_test_reboot() == DATA_OK);
    volume_check();
    reload();
    cancel_at = "after_data";
    CHECK(data_write_guarded(volume, "25", 2, 2, false, current, &live) == DATA_CANCELLED);
    CHECK(!cancel_at && !live);
    live = true;
    CHECK(data_test_reboot() == DATA_OK);
    volume_check();
    CHECK(data_catalog_read("scripts/volume.lua", 0, NULL, 0, &info) == DATA_OK);
    reload();
}

static void faults(void)
{
    const qr_memory_request_t r = {.op = QR_MEMORY_ADD, .text = "事件丁"};
    host_mount_fault(true);
    CHECK(apply(&r) == QR_PROFILE_ERROR);
    host_mount_fault(false);
    host_fail_allocation();
    CHECK(apply(&r) == QR_PROFILE_BUSY);
    error_at = "after_data";
    CHECK(apply(&r) == QR_PROFILE_ERROR && !error_at);
    CHECK(data_test_reboot() == DATA_OK);
    reload();
    uint64_t rev = p.revision;
    error_at = "after_prepare";
    CHECK(apply(&r) == QR_PROFILE_ERROR && !error_at && !data_store_ready());
    CHECK(p.revision == rev && data_test_reboot() == DATA_OK);
    CHECK(qr_profile_load(&p) == QR_PROFILE_OK && p.revision == rev + 1);
    CHECK(!strcmp(p.people[0].memories[4], r.text));
    reject(r);
    fail_readback = true;
    CHECK(apply(&(qr_memory_request_t){.op = QR_MEMORY_ADD, .text = "事件戊"}) == QR_PROFILE_ERROR);
    CHECK(!fail_readback && !strcmp(qr_profile_diag(), "readback_failed"));
    CHECK(p.revision == rev + 1 && data_test_reboot() == DATA_OK);
    CHECK(qr_profile_load(&p) == QR_PROFILE_OK && p.revision == rev + 2);
    CHECK(!strcmp(p.people[0].memories[5], "事件戊"));
    volume_check();
}

static void capacity(void)
{
    for (unsigned s = 1; s <= QR_PROFILE_COUNT; ++s) {
        p.active = s;
        CHECK(qr_profile_save_when_idle(&p) == QR_PROFILE_OK);
        for (unsigned i = 0; i < QR_MEMORY_COUNT; ++i) {
            if (p.people[s - 1].memories[i][0]) continue;
            qr_memory_request_t r = {.op = QR_MEMORY_ADD};
            snprintf(r.text, sizeof(r.text), "example %u", i);
            accept(r);
        }
        reject((qr_memory_request_t){.op = QR_MEMORY_ADD, .text = "overflow"});
    }
    CHECK(data_test_reboot() == DATA_OK);
    reload();
    volume_check();
}

static void revision_limit(void)
{
    static char raw[DATA_FILE_MAX + 1];
    size_t n;
    CHECK(data_read(people, raw, DATA_FILE_MAX, &n) == DATA_OK);
    const char field[] = "\"revision\":\"";
    char *r = strstr(raw, field);
    CHECK(r != NULL);
    r += strlen(field);
    char *end = strchr(r, '"');
    CHECK(end && n + 20 < sizeof(raw));
    memmove(r + 20, end, strlen(end) + 1);
    memcpy(r, "18446744073709551615", 20);
    CHECK(data_write(people, raw, strlen(raw), UINT64_MAX, false) == DATA_OK);
    CHECK(qr_profile_load(&p) == QR_PROFILE_OK && p.revision == UINT64_MAX);
    qr_memory_request_t del = {.op = QR_MEMORY_DELETE};
    CHECK(qr_memory_id(&p, 9, del.id));
    unsigned nprep = prepares;
    CHECK(apply(&del) == QR_PROFILE_ERROR && prepares == nprep);
    CHECK(!strcmp(qr_profile_diag(), "revision_limit"));
    reload();
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    host_volume("volume");
    CHECK(data_store_start() == DATA_OK);
    if (!strcmp(argv[1], "exercise")) {
        const qr_memory_request_t add = {.op = QR_MEMORY_ADD, .text = "x"};
        CHECK(qr_memory_mutate(3, UINT32_MAX, &add, current, &live, &p) == QR_PROFILE_ERROR);
        CHECK(!prepares && !txn_profile_nvs_reads());
        txn_profile_migrate();
        CHECK(qr_profile_load(&p) == QR_PROFILE_OK && p.revision == UINT32_MAX && p.active == 3);
        CHECK(txn_profile_nvs_reads() == 1);
        validation();
        qr_profile_session_active(true);
        CHECK(qr_profile_save_when_idle(&p) == QR_PROFILE_BUSY);
        changes();
        cancellation();
        qr_profile_session_active(false);
        web_conflict();
        web_policy();
        volume_tests();
        faults();
        capacity();
        revision_limit();
        CHECK(txn_profile_nvs_reads() == 1);
    } else {
        CHECK(!strcmp(argv[1], "reopen") && qr_profile_migrate() == QR_PROFILE_OK);
        CHECK(qr_profile_load(&p) == QR_PROFILE_OK && p.revision == UINT64_MAX);
        CHECK(!txn_profile_nvs_reads());
        for (unsigned s = 0; s < QR_PROFILE_COUNT; ++s) {
            for (unsigned i = 0; i < QR_MEMORY_COUNT; ++i) CHECK(p.people[s].memories[i][0]);
        }
        volume_check();
        host_volume("untracked");
        CHECK(data_test_reboot() == DATA_READ_ONLY);
        CHECK(!strcmp(data_store_reason(), "profile_missing_journal"));
    }
    printf("%u\n", checks);
    return 0;
}

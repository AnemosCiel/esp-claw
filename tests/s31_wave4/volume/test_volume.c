// SPDX-License-Identifier: Apache-2.0
#include "qr_volume.h"
#include "esp_timer.h"
#include "store_host.h"
#include "store_priv.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "volume4:%d %s (store=%s)\n", __LINE__, #expr, data_store_reason()); \
        exit(1); \
    } \
    ++checks; \
} while (0)

static unsigned checks, prepares;
static enum { NORMAL, REPLACE_EARLY, REPLACE_LATE, FULL, LOST_READBACK, POWER_CUT } fault;

// Called by the real store owner while the poller waits. Re-entering the
// control API here also detects any lock held across storage I/O.
data_status_t data_test_cut(const char *stage)
{
    if (!strcmp(stage, "after_prepare")) ++prepares;
    if (fault == FULL && !strcmp(stage, "before_data")) {
        fault = NORMAL;
        return DATA_FULL;
    }
    if (fault == POWER_CUT && !strcmp(stage, "after_prepare")) {
        fault = NORMAL;
        return DATA_IO;
    }
    if (fault == LOST_READBACK && !strcmp(stage, "after_commit")) {
        fault = NORMAL;
        host_fail_allocation();
    }
    if ((fault == REPLACE_EARLY && !strcmp(stage, "after_data")) ||
        (fault == REPLACE_LATE && !strcmp(stage, "after_prepare"))) {
        fault = NORMAL;
        CHECK(qr_volume_set_guarded(-1, !qr_volume_get().muted, NULL, NULL));
        host_advance(500000);
        qr_volume_poll();
    }
    return DATA_OK;
}

static void state(unsigned level, bool muted, bool saved)
{
    qr_volume_state_t v = qr_volume_get();
    CHECK(v.level == level && v.muted == muted && v.saved == saved);
}

static void tick(int64_t us)
{
    host_advance(us);
    qr_volume_poll();
}

static void apply(int level, int muted)
{
    CHECK(qr_volume_set_guarded(level, muted, NULL, NULL));
}

// Hold the voice caller at guard evaluation while a web update wins.
// The voice caller must recheck its guard and preserve the other field.
typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    bool entered, resume, cancel, applied;
    unsigned calls;
} race_t;

static bool current(void *ctx)
{
    race_t *r = ctx;
    // Only stall the first, pre-lock call. No further writes to cancel
    // occur after the first call observes resume under the mutex.
    if (++r->calls > 1) return !r->cancel;
    pthread_mutex_lock(&r->mutex);
    bool valid = !r->cancel;
    r->entered = true;
    pthread_cond_signal(&r->cond);
    while (!r->resume) pthread_cond_wait(&r->cond, &r->mutex);
    pthread_mutex_unlock(&r->mutex);
    return valid;
}

static bool revoked_before_publish(void *ctx)
{
    return ++*(unsigned *)ctx == 1;
}

static void *voice(void *ctx)
{
    race_t *r = ctx;
    r->applied = qr_volume_set_guarded(-1, 1, current, r);
    return NULL;
}

static void race(bool cancel)
{
    race_t r = {.mutex = PTHREAD_MUTEX_INITIALIZER, .cond = PTHREAD_COND_INITIALIZER};
    pthread_t t;
    CHECK(!pthread_create(&t, NULL, voice, &r));
    pthread_mutex_lock(&r.mutex);
    while (!r.entered) pthread_cond_wait(&r.cond, &r.mutex);
    apply(cancel ? 31 : 32, -1);
    state(cancel ? 31 : 32, false, false);
    r.resume = true;
    r.cancel = cancel;
    pthread_cond_signal(&r.cond);
    pthread_mutex_unlock(&r.mutex);
    CHECK(!pthread_join(t, NULL));
    CHECK(r.applied == !cancel && r.calls == 2);
    state(cancel ? 31 : 32, !cancel, false);
    CHECK(!pthread_cond_destroy(&r.cond));
    CHECK(!pthread_mutex_destroy(&r.mutex));
}

static void exercise(void)
{
    state(100, false, false);
    unsigned calls = 0;
    CHECK(!qr_volume_set_guarded(0, 1, revoked_before_publish, &calls));
    CHECK(calls == 2);
    state(100, false, false);
    tick(1000000);
    CHECK(!prepares);
    const int invalid[][2] = {{-1,-1}, {-2,0}, {101,1}, {80,-2}, {100,2}};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        CHECK(!qr_volume_set_guarded(invalid[i][0], invalid[i][1], NULL, NULL));
    state(100, false, false);
    apply(100, 0);
    tick(500000);
    state(100, false, true);
    CHECK(prepares == 1);
    apply(100, -1);
    tick(600000);
    state(100, false, true);
    CHECK(prepares == 1);
    apply(-1, 1);
    for (int i = 100; i >= 0; --i) {
        apply(i, -1);
        state(i, true, false);
        tick(10000);
    }
    tick(489999);
    CHECK(prepares == 1);
    tick(1);
    state(0, true, true);
    CHECK(prepares == 2);
    apply(-1, 0);
    state(0, false, false);
    apply(-1, 1);
    tick(500000);
    state(0, true, true);
    CHECK(prepares == 2);
    apply(-1, 0);
    race(true);
    race(false);
    tick(500000);
    state(32, true, true);
    CHECK(prepares == 3);

    apply(33, -1);
    fault = REPLACE_EARLY;
    tick(500000);
    state(33, false, false);
    CHECK(fault == NORMAL && prepares == 3);
    tick(0);
    state(33, false, true);
    CHECK(prepares == 4);
    apply(34, -1);
    fault = REPLACE_LATE;
    tick(500000);
    state(34, true, false);
    CHECK(fault == NORMAL && prepares == 5);
    tick(0);
    state(34, true, true);
    CHECK(prepares == 6);

    apply(35, 0);
    fault = FULL;
    tick(500000);
    state(35, false, false);
    CHECK(fault == NORMAL && prepares == 6);
    tick(1999999);
    CHECK(prepares == 6);
    tick(1);
    state(35, false, true);
    CHECK(prepares == 7);
    apply(36, -1);
    fault = LOST_READBACK;
    tick(500000);
    state(36, false, false);
    CHECK(fault == NORMAL && prepares == 8);
    tick(2000000);
    state(36, false, true);
    CHECK(prepares == 8);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    host_volume("volume");
    bool down = !strcmp(argv[1], "unavailable");
    host_mount_fault(down);
    CHECK((data_store_start() == DATA_OK) == !down);
    qr_volume_init();
    if (!strcmp(argv[1], "exercise")) {
        exercise();
    } else if (!strcmp(argv[1], "recover")) {
        state(36, false, true);
        apply(0, 1);
        fault = POWER_CUT;
        tick(500000);
        CHECK(!data_store_ready() && fault == NORMAL);
        state(0, true, false);
    } else if (!strcmp(argv[1], "corrupt")) {
        state(0, true, true);
        const char *bad[] = {"{}", "{\"v\":1,\"level\":101,\"muted\":false,\"check\":154}",
                             "{\"v\":1,\"level\":1,\"muted\":true,\"check\":127}",
                             "{\"v\":1,\"level\":0,\"muted\":true,\"check\":127}x",
                             "{\"v\":1,\"level\":0,\"muted\":2,\"check\":127}"};
        for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
            CHECK(data_write("profile/volume.json", bad[i], strlen(bad[i]), i + 1, false) == DATA_OK);
            qr_volume_init();
            state(100, false, false);
        }
        apply(71, 1);
        tick(500000);
        state(71, true, true);
    } else {
        CHECK(down);
        state(100, false, false);
        apply(0, 1);
        tick(500000);
        state(0, true, false);
        apply(99, -1);
        tick(500000);
        state(99, true, false);
        CHECK(!prepares);
    }
    printf("checks=%u\n", checks);
    return 0;
}

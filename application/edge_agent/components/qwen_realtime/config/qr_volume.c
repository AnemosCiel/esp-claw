// SPDX-License-Identifier: Apache-2.0
#include "qr_volume.h"

#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "data_store.h"
#include "esp_timer.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
#define ENTER() portENTER_CRITICAL(&lock)
#define LEAVE() portEXIT_CRITICAL(&lock)
#else
#include <pthread.h>
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
#define ENTER() pthread_mutex_lock(&lock)
#define LEAVE() pthread_mutex_unlock(&lock)
#endif

#define VOLUME_PATH "profile/volume.json"
enum {
    DEFAULT_LEVEL = 100, MUTE = 128, SAVED = 256, LEVEL_MASK = 127,
    DEBOUNCE_US = 500000, RETRY_US = 2000000, MAX_RETRY_US = 30000000,
    RECORD_CAP = 80
};

_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "volume snapshot must be lock-free");
static atomic_uint snapshot = DEFAULT_LEVEL;
static atomic_uint revision;
// Serialize the final guard check, publication and scheduling. Storage
// always runs outside this lock. The DATA owner only reads the revision.
static int64_t due;
static unsigned retry_us;
static bool writing, pending;

qr_volume_state_t qr_volume_get(void)
{
    unsigned v = atomic_load(&snapshot);
    return (qr_volume_state_t){v & LEVEL_MASK, (v & MUTE) != 0, (v & SAVED) != 0};
}

// Private canonical form. The complement covers both independent fields,
// including single-digit corruption that still looks like a valid level.
#define PREFIX "{\"v\":1,\"level\":"
static size_t encode(unsigned v, char *out)
{
    int n = snprintf(out, RECORD_CAP, PREFIX "%u,\"muted\":%s,\"check\":%u}",
                     v & LEVEL_MASK, v & MUTE ? "true" : "false", 255u - v);
    return n > 0 && n < RECORD_CAP ? (size_t)n : 0;
}

static bool decode(const char *in, size_t n, unsigned *value)
{
    size_t i = sizeof(PREFIX) - 1;
    if (n <= i || memcmp(in, PREFIX, i)) return false;
    unsigned level = 0;
    while (i < n && in[i] >= '0' && in[i] <= '9') {
        level = 10 * level + (unsigned)(in[i++] - '0');
        if (level > 100) return false;
    }
    char expected[RECORD_CAP];
    for (unsigned v = level; v <= level + MUTE; v += MUTE) {
        if (encode(v, expected) == n && !memcmp(in, expected, n)) {
            *value = v;
            return true;
        }
    }
    return false;
}

void qr_volume_init(void)
{
    char bytes[RECORD_CAP];
    size_t n;
    unsigned v = DEFAULT_LEVEL;
    if (data_read(VOLUME_PATH, bytes, sizeof(bytes), &n) == DATA_OK && decode(bytes, n, &v))
        v |= SAVED;
    atomic_store(&snapshot, v);
    atomic_store(&revision, 0);
    pending = writing = false;
    retry_us = RETRY_US;
}

bool qr_volume_set_guarded(int level, int muted, bool (*current)(void *), void *ctx)
{
    if (level < -1 || level > 100 || muted < -1 || muted > 1 ||
        (level == -1 && muted == -1)) return false;

    if (current && !current(ctx)) return false;
    ENTER();
    unsigned old = atomic_load(&snapshot);
    unsigned next = level < 0 ? old & LEVEL_MASK : (unsigned)level;
    if (muted < 0 ? (old & MUTE) != 0 : muted != 0) next |= MUTE;
    if (current && !current(ctx)) {
        LEAVE();
        return false;
    }
    if (next != (old & ~SAVED) || (!(old & SAVED) && !pending)) {
        atomic_fetch_add(&revision, 1);
        atomic_store(&snapshot, next);
        pending = true;
        retry_us = RETRY_US;
        due = esp_timer_get_time() + DEBOUNCE_US;
    }
    LEAVE();
    return true;
}

static bool still_current(void *ctx)
{
    return atomic_load(&revision) == *(const unsigned *)ctx;
}

static bool persist(unsigned v, unsigned rev)
{
    char record[RECORD_CAP], bytes[RECORD_CAP];
    size_t len = encode(v, record), n;
    if (!len) return false;
    // A previous write may have succeeded despite a lost readback, or a
    // slider may have returned to the last durable position.
    data_status_t rc = data_read(VOLUME_PATH, bytes, sizeof(bytes), &n);
    if (rc == DATA_OK && n == len && !memcmp(bytes, record, len)) return true;
    if (rc != DATA_OK && rc != DATA_NOT_FOUND && rc != DATA_LIMIT) return false;
    if (data_write_guarded(VOLUME_PATH, record, len, rev, false, still_current, &rev) != DATA_OK)
        return false;
    return data_read(VOLUME_PATH, bytes, sizeof(bytes), &n) == DATA_OK &&
           n == len && !memcmp(bytes, record, len);
}

void qr_volume_poll(void)
{
    ENTER();
    if (!pending || writing || esp_timer_get_time() < due) {
        LEAVE();
        return;
    }
    writing = true;
    unsigned rev = atomic_load(&revision);
    unsigned v = atomic_load(&snapshot);
    LEAVE();

    bool ok = persist(v, rev);

    ENTER();
    writing = false;
    if (rev == atomic_load(&revision)) {
        if (ok) {
            atomic_store(&snapshot, v | SAVED);
            pending = false;
        } else {
            due = esp_timer_get_time() + retry_us;
            retry_us = retry_us < MAX_RETRY_US / 2 ? retry_us * 2 : MAX_RETRY_US;
        }
    }
    LEAVE();
}
#endif

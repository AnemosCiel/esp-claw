// SPDX-License-Identifier: Apache-2.0
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "engine_internal.h"
#include "board_profile.h"
#include "qr_indicator.h"
#include "qr_output.h"
#include "qr_light.h"

static unsigned checks;
#define CHECK(expr) do { ++checks; assert(expr); } while (0)
static _Thread_local bool owner_thread, in_engine, in_led;
static pthread_mutex_t engine_mutex = PTHREAD_MUTEX_INITIALIZER;
static atomic_int_fast64_t offset;
static int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000 + atomic_load(&offset);
}

static void pause_ms(void)
{
    struct timespec t = { .tv_nsec = 1000000 };
    nanosleep(&t, NULL);
}

#define AWAIT(expr) do { \
    int64_t limit = esp_timer_get_time() + 2000000; \
    while (!(expr)) { assert(esp_timer_get_time() < limit); pause_ms(); } \
    ++checks; \
} while (0)

void e_lock(void)
{
    assert(!in_led && !in_engine);
    pthread_mutex_lock(&engine_mutex);
    in_engine = true;
}
void e_unlock(void)
{
    assert(in_engine);
    in_engine = false;
    pthread_mutex_unlock(&engine_mutex);
}
void e_notify(e_worker_t worker) { (void)worker; }
bool e_workers_start(void) { return true; }
bool e_voice_owner(void) { assert(!owner_thread); return true; }

typedef pthread_mutex_t portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED PTHREAD_MUTEX_INITIALIZER
#define portENTER_CRITICAL(m) do { assert(!in_led && !in_engine); pthread_mutex_lock(m); in_led = true; } while (0)
#define portEXIT_CRITICAL(m) do { assert(in_led); in_led = false; pthread_mutex_unlock(m); } while (0)
typedef uint32_t TickType_t;
typedef atomic_bool StaticSemaphore_t;
typedef atomic_bool *SemaphoreHandle_t;
typedef pthread_t *TaskHandle_t;
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(n) ((TickType_t)(n))
enum { pdTRUE = 1, pdPASS = 1, MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2 };
static atomic_bool notified, stopping, sleeping;
static pthread_mutex_t signal_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t signal_cond = PTHREAD_COND_INITIALIZER;

static void give(atomic_bool *flag)
{
    pthread_mutex_lock(&signal_mutex);
    atomic_store(flag, true);
    pthread_cond_broadcast(&signal_cond);
    pthread_mutex_unlock(&signal_mutex);
}

static void take(atomic_bool *flag, TickType_t wait)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += wait / 1000;
    until.tv_nsec += (wait % 1000) * 1000000;
    until.tv_sec += until.tv_nsec / 1000000000;
    until.tv_nsec %= 1000000000;
    pthread_mutex_lock(&signal_mutex);
    while (!atomic_exchange(flag, false)) {
        if (pthread_cond_timedwait(&signal_cond, &signal_mutex, &until)) break;
    }
    pthread_mutex_unlock(&signal_mutex);
}
static pthread_t worker;
static void (*entry)(void *);
static bool fail_start = true;

static void *run_owner(void *arg)
{
    owner_thread = true;
    entry(arg);
    return NULL;
}

static int xTaskCreatePinnedToCoreWithCaps(void (*fn)(void *), const char *name, unsigned stack,
                                           void *arg, unsigned priority, TaskHandle_t *task,
                                           unsigned core, unsigned caps)
{
    assert(!in_led && !strcmp(name, "led") && stack == 3072 && priority == 3 && core == 0);
    assert(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) && !entry);
    if (fail_start) return 0;
    entry = fn;
    *task = &worker;
    return pthread_create(&worker, NULL, run_owner, arg) == 0;
}

static void xTaskNotifyGive(TaskHandle_t task)
{
    assert(task == &worker && !in_led && !in_engine);
    give(&notified);
}

static void ulTaskNotifyTake(int clear, TickType_t wait)
{
    assert(owner_thread && clear && !in_led && !in_engine);
    atomic_store(&sleeping, true);
    take(&notified, wait);
    if (atomic_load(&stopping)) pthread_exit(NULL);
    atomic_store(&sleeping, false);
}

static SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *s) { return s; }
static void xSemaphoreGive(SemaphoreHandle_t s)
{
    assert(!in_led && !in_engine);
    give(s);
}

static void xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    assert(!owner_thread && !in_led && !in_engine);
    take(s, wait);
}

enum { ESP_OK, ESP_BOARD_PERIPH_ROLE_TX };
typedef int *rmt_channel_handle_t;
typedef int *rmt_encoder_handle_t;
typedef int rmt_copy_encoder_config_t;
typedef struct { unsigned level0, duration0, level1, duration1; } rmt_symbol_word_t;
typedef struct { struct { bool queue_nonblocking; } flags; } rmt_transmit_config_t;
typedef struct { rmt_channel_handle_t channel; } periph_rmt_handle_t;
typedef struct {
    int role;
    struct {
        struct {
            int gpio_num, resolution_hz;
            struct { bool invert_out; } flags;
        } tx;
    } channel_config;
} periph_rmt_config_t;

static int hw, encoder;
static atomic_uint refs, encoders, enables, disables, drains, resets, frames, blacks, color;
static atomic_bool fail_disable, fail_drain, fail_reset, fail_enable, fail_submit;
static atomic_bool timeout_once, hold_wait, inside_wait, kill_wait, wake_wait, fault_wait;
static bool online, interrupted, drained, reset_done;
static const rmt_symbol_word_t *borrowed;
static rmt_symbol_word_t copy[25];

static void driver(void)
{
    assert(owner_thread && !in_engine && !in_led);
    if (borrowed) assert(!memcmp(borrowed, copy, sizeof(copy)));
}

static int esp_board_manager_get_periph_config(const char *name, void **out)
{
    static periph_rmt_config_t cfg = {
        .role = ESP_BOARD_PERIPH_ROLE_TX,
        .channel_config.tx = { .gpio_num = BOARD_RGB_GPIO, .resolution_hz = BOARD_RGB_RESOLUTION_HZ },
    };
    driver();
    assert(!strcmp(name, BOARD_RGB_PERIPH));
    *out = &cfg;
    return ESP_OK;
}
static int esp_board_periph_ref_handle(const char *name, void **out)
{
    static periph_rmt_handle_t h = { .channel = &hw };
    driver();
    assert(!strcmp(name, BOARD_RGB_PERIPH) && ++refs == 1);
    *out = &h;
    return ESP_OK;
}
static int esp_board_periph_unref_handle(const char *name) { (void)name; assert(false); return -1; }
static int rmt_new_copy_encoder(const rmt_copy_encoder_config_t *cfg, rmt_encoder_handle_t *out)
{
    driver();
    assert(cfg && ++encoders == 1);
    *out = &encoder;
    return ESP_OK;
}

static int rmt_enable(rmt_channel_handle_t ch)
{
    driver();
    assert(ch == &hw && !online && (!interrupted || reset_done));
    ++enables;
    if (fail_enable) return -1;
    borrowed = NULL;
    interrupted = drained = reset_done = false;
    online = true;
    return ESP_OK;
}

static int rmt_disable(rmt_channel_handle_t ch)
{
    driver();
    assert(ch == &hw && online && interrupted);
    ++disables;
    if (fail_disable) return -1;
    online = false;
    return ESP_OK;
}

static int rmt_encoder_reset(rmt_encoder_handle_t enc)
{
    driver();
    assert(enc == &encoder && !online && drained);
    ++resets;
    if (fail_reset) return -1;
    reset_done = true;
    return ESP_OK;
}

static int rmt_transmit(rmt_channel_handle_t ch, rmt_encoder_handle_t enc,
                        const void *data, size_t size, const rmt_transmit_config_t *cfg)
{
    driver();
    assert(ch == &hw && enc == &encoder && size == sizeof(copy) && cfg->flags.queue_nonblocking);
    assert(online && !borrowed && !interrupted);
    borrowed = data;
    memcpy(copy, data, size);
    ++frames;
    if (atomic_exchange(&fail_submit, false)) {
        interrupted = true;
        return -1;
    }
    return ESP_OK;
}

static int rmt_tx_wait_all_done(rmt_channel_handle_t ch, int ms)
{
    driver();
    assert(ch == &hw && ms == 20 && borrowed);
    if (!online) {
        assert(interrupted && !drained);
        ++drains;
        if (fail_drain) return -1;
        drained = true;
        return ESP_OK;
    }
    if (atomic_exchange(&kill_wait, false)) {
        engine_kill_all();
        assert(!e_safety_step() && !engine_quiescent());
    }
    if (atomic_exchange(&wake_wait, false)) qr_indicator_wake();
    if (atomic_exchange(&fault_wait, false)) qr_indicator_fault(true);
    if (hold_wait) {
        inside_wait = true;
        while (hold_wait) pause_ms();
        inside_wait = false;
    }
    if (atomic_exchange(&timeout_once, false)) {
        interrupted = true;
        return -1;
    }
    unsigned grb = 0;
    for (unsigned i = 0; i < 24; ++i) {
        assert(copy[i].level0 == 1 && !copy[i].level1);
        assert((copy[i].duration0 == 9 && copy[i].duration1 == 6) ||
               (copy[i].duration0 == 3 && copy[i].duration1 == 9));
        grb = (grb << 1) | (copy[i].duration0 == 9);
    }
    assert(copy[24].duration0 == 1500 && copy[24].duration1 == 1500);
    assert((grb >> 16) <= 64 && ((grb >> 8) & 255) <= 64 && (grb & 255) <= 64);
    if (!grb) ++blacks;
    borrowed = NULL;
    color = ((grb >> 8) & 0xff00) | ((grb << 8) & 0xff0000) | (grb & 255);
    return ESP_OK;
}

#include "qr_light.c"
#include "qr_indicator.c"

enum guard_action { ALLOW, DENY, REVOKE, REVOKE_STUCK, WAKE, DELAY, STOP, PACKET, LATE_WAKE };
static enum guard_action action;
static unsigned before_count, after_count;
static bool guard(bool before)
{
    assert(!owner_thread && !in_led && !in_engine && engine_voice_epoch() == engine_epoch());
    if (before) {
        ++before_count;
        assert(!qr_light_set(0, 0, 0));
        if (action == WAKE) qr_indicator_wake();
        if (action == STOP) engine_kill_all();
        if (action == DELAY) offset += 10000;
        return action != DENY;
    }
    ++after_count;
    if (action == PACKET) assert(color == 0x010203);
    if (action == LATE_WAKE) qr_indicator_wake();
    if (action == REVOKE_STUCK) {
        fail_disable = timeout_once = true;
        return false;
    }
    return action != REVOKE;
}

static bool guarded(enum guard_action next)
{
    action = next;
    before_count = after_count = 0;
    e_service.voice_epoch = engine_epoch();
    bool ok = qr_light_set_guarded(1, 2, 3, guard);
    e_service.voice_epoch = 0;
    return ok;
}

static bool idle(void)
{
    lock_led();
    bool ready = led.state == SLOT_FREE && !led.blackout && led.known &&
                 led.displayed == desired() && !notified && sleeping;
    unlock_led();
    return ready;
}

static void states(void)
{
    CHECK(qr_light_safe_off());
    CHECK(engine_init(&(engine_config_t){ .safe_outputs = qr_light_safe_off }));
    CHECK(!qr_light_set(1, 2, 3));
    qr_indicator_network(QR_NET_PROVISIONING);
    CHECK(!qr_indicator_start());
    fail_start = false;
    CHECK(qr_indicator_start() && qr_indicator_start());
    AWAIT(color == 0x401000 && idle());
    CHECK(!qr_light_set(1, 2, 3));
    qr_indicator_fault(true);
    AWAIT(color == 0x400000);
    qr_indicator_network(QR_NET_OFFLINE);
    qr_indicator_voice(QR_IND_CONNECTING);
    AWAIT(idle());
    CHECK(color == 0x400000 && !qr_light_set(0, 0, 0));
    qr_indicator_fault(false);
    AWAIT(color == 0x403000);
    qr_indicator_network(QR_NET_ONLINE);
    AWAIT(color == 0x000040);
    qr_indicator_voice(QR_IND_PROCESSING);
    AWAIT(color >= 32 && color < 64);
    unsigned first = color;
    AWAIT(color != first && color >= 32 && color <= 64);
    qr_indicator_fault(true);
    AWAIT(color == 0x400000 && idle());
    qr_indicator_network(QR_NET_OFFLINE);
    AWAIT(idle());
    CHECK(color == 0x400000);
    qr_indicator_fault(false);
    AWAIT(color == 0x403000 && idle());
    qr_indicator_network(QR_NET_ONLINE);
    AWAIT(color >= 32 && color <= 64);
    qr_indicator_voice(QR_IND_LISTENING);
    AWAIT(color == 0x004040);
    qr_indicator_voice(QR_IND_SPEAKING);
    AWAIT(color == 0x280040);
    CHECK(qr_light_set(255, 128, 1) && color == 0x402000);
    qr_indicator_voice(QR_IND_PROCESSING);
    AWAIT(color == 0x402000 && idle());
    qr_indicator_network(QR_NET_OFFLINE);
    AWAIT(color == 0x403000);
    CHECK(!qr_light_set(3, 4, 5));
    qr_indicator_network(QR_NET_ONLINE);
    AWAIT(color == 0x402000);
    CHECK(qr_light_set(0, 0, 0) && !color);
    qr_indicator_voice(QR_IND_SPEAKING);
    qr_indicator_fault(true);
    AWAIT(color == 0x400000);
    qr_indicator_fault(false);
    AWAIT(!color && idle());
    qr_indicator_wake();
    AWAIT(color == 0x280040);
    CHECK(qr_light_set(1, 2, 3));
    qr_indicator_network(QR_NET_PROVISIONING);
    AWAIT(color == 0x401000);
    qr_indicator_wake();
    qr_indicator_voice(QR_IND_IDLE);
    qr_indicator_network(QR_NET_ONLINE);
    AWAIT(color == 0x000400 && idle());
    qr_indicator_guard_pulse();
    AWAIT(color == 0x002010 && idle());
    AWAIT(color == 0x000400 && idle());
    qr_indicator_guard_pulse();
    AWAIT(color == 0x002010);
    qr_indicator_fault(true);
    qr_indicator_guard_pulse();
    AWAIT(color == 0x400000 && idle());
    qr_indicator_fault(false);
    AWAIT(color == 0x000400 && idle());
    CHECK(qr_light_set(0, 0, 0));
    qr_indicator_guard_pulse();
    AWAIT(!color && idle());
    qr_indicator_wake();
    AWAIT(color == 0x000400 && idle());
    qr_indicator_voice((qr_indicator_voice_t)-1);
    qr_indicator_network((qr_indicator_net_t)99);
    CHECK(refs == 1 && encoders == 1 && enables == 1 && !disables);
}

static void cancellations(void)
{
    unsigned n = frames;
    e_service.voice_epoch = engine_epoch() + 2;
    CHECK(!qr_light_set(1, 2, 3));
    e_service.voice_epoch = 0;
    CHECK(!guarded(DENY) && before_count == 1 && !after_count);
    CHECK(!guarded(WAKE) && !after_count);
    CHECK(!guarded(DELAY) && !after_count);
    CHECK(frames == n);
    CHECK(guarded(PACKET) && before_count == 1 && after_count == 1);
    qr_indicator_wake();
    AWAIT(color == 0x000400 && idle());
    n = blacks;
    CHECK(!guarded(REVOKE) && after_count == 1);
    CHECK(blacks > n);
    AWAIT(color == 0x000400 && idle());
    CHECK(!guarded(LATE_WAKE) && after_count == 1);
    AWAIT(color == 0x000400 && idle());
    wake_wait = true;
    CHECK(!qr_light_set(9, 9, 9));
    AWAIT(color == 0x000400 && idle());
    fault_wait = true;
    CHECK(!qr_light_set(9, 9, 9));
    AWAIT(color == 0x400000 && idle());
    qr_indicator_fault(false);
    AWAIT(color == 0x000400 && idle());

    // A timed-out producer can disappear with its frame in WAIT. No newer
    // caller may consume the delayed ACK or use the borrowed payload.
    hold_wait = true;
    CHECK(!qr_light_set(8, 9, 10) && inside_wait);
    CHECK(!qr_light_set(3, 2, 1));
    n = blacks;
    hold_wait = false;
    AWAIT(blacks > n && color == 0x000400 && idle());
    CHECK(guarded(ALLOW) && color == 0x010203);
    qr_indicator_wake();
    AWAIT(color == 0x000400 && idle());

    // Old caller expires before staging while an automatic frame is held.
    hold_wait = true;
    qr_indicator_voice(QR_IND_CONNECTING);
    AWAIT(inside_wait);
    n = frames;
    CHECK(!guarded(ALLOW) && !before_count && !after_count);
    hold_wait = false;
    AWAIT(idle());
    CHECK(color == 0x000040 && frames == n);
}

static void recovery_cases(void)
{
    unsigned n = frames;
    fail_disable = fail_drain = fail_reset = fail_enable = timeout_once = true;
    CHECK(!qr_light_set(1, 2, 3));
    AWAIT(disables >= 2);
    CHECK(!drains && frames == n + 1 && !qr_light_set(1, 2, 3));
    fail_disable = false;
    AWAIT(drains >= 2);
    CHECK(!resets && frames == n + 1);
    fail_drain = false;
    AWAIT(resets >= 2);
    CHECK(enables == 1 && frames == n + 1);
    fail_reset = false;
    AWAIT(enables >= 3);
    CHECK(frames == n + 1 && refs == 1);
    fail_enable = false;
    AWAIT(idle() && color == 0x000040);
    CHECK(qr_light_set(11, 22, 33) && color == 0x0b1621);
    fail_submit = true;
    CHECK(!qr_light_set(1, 2, 3));
    AWAIT(idle() && color == 0x0b1621);
    CHECK(refs == 1 && encoders == 1);
    n = blacks;
    CHECK(!guarded(REVOKE_STUCK) && after_count == 1);
    CHECK(blacks == n && !qr_light_set(1, 2, 3));
    qr_indicator_wake();
    fail_disable = false;
    AWAIT(blacks > n && idle() && color == 0x000040);
    CHECK(qr_light_set(11, 22, 33));
}

static void safety(void)
{
    // A latched engine cannot re-arm until the failed black WAIT is retired.
    fail_disable = timeout_once = true;
    unsigned n = disables;
    engine_kill_all();
    CHECK(e_safety_step() && !engine_quiescent());
    AWAIT(disables > n);
    CHECK(!engine_arm() && !qr_light_set(1, 2, 3));
    qr_indicator_fault(true);
    qr_indicator_network(QR_NET_OFFLINE);
    qr_indicator_voice(QR_IND_SPEAKING);
    fail_disable = false;
    AWAIT(!color && !e_safety_step() && engine_quiescent());
    n = frames;
    qr_indicator_voice(QR_IND_IDLE);
    qr_indicator_wake();
    for (unsigned i = 0; i < 50; ++i) pause_ms();
    CHECK(!color && frames == n);
    CHECK(engine_arm());
    AWAIT(color == 0x400000);
    qr_indicator_fault(false);
    AWAIT(color == 0x403000);
    qr_indicator_network(QR_NET_ONLINE);
    AWAIT(color == 0x000400 && idle());

    n = frames;
    CHECK(!guarded(STOP) && !after_count);
    AWAIT(!e_safety_step() && engine_quiescent());
    CHECK(!color && frames == n + 1);
    CHECK(engine_arm());
    AWAIT(color == 0x000400 && idle());

    kill_wait = true;
    CHECK(!qr_light_set(1, 2, 3));
    AWAIT(!e_safety_step() && engine_quiescent() && !color);
    CHECK(engine_arm());
    AWAIT(color == 0x000400 && idle());
    CHECK(qr_light_set(0, 0, 0));
    engine_kill_all();
    CHECK(!e_safety_step() && engine_quiescent());
    CHECK(engine_arm());
    AWAIT(color == 0x000400 && idle());
}

int main(void)
{
    states();
    cancellations();
    recovery_cases();
    safety();
    stopping = true;
    give(&notified);
    CHECK(!pthread_join(worker, NULL));
    printf("light4: %u/%u checks PASS\n", checks, checks);
    return 0;
}

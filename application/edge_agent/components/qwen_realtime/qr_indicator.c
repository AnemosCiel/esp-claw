// SPDX-License-Identifier: Apache-2.0
#include "include/qr_indicator.h"
#include "include/qr_output.h"
#include "qr_light.h"
#include "qr_modules.h"
#include "qr_wake.h"
#include "engine.h"

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#endif

// A single synchronous producer owns this slot until ACK or abandonment.
// Nobody stores the caller's guard, job, stack or task handle. The semaphore
// only signals a state change. An old signal cannot approve a new transaction.
typedef enum {
    SLOT_FREE, QUEUED, STAGED, PERMITTED, IN_FLIGHT, SENT, COMPENSATE, REJECTED
} request_state_t;

static struct {
    TaskHandle_t owner;
    bool starting, fault, manual;
    qr_indicator_net_t net;
    qr_indicator_voice_t voice;
    uint32_t manual_rgb;
    int64_t blink_start, blink_us;
    bool known, unsafe, blackout;
    uint32_t displayed;
    request_state_t state;
    uint64_t serial;
    uint32_t epoch, rgb;
    int64_t deadline, permit_until, pulse_until;
} led;

static portMUX_TYPE metadata = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t completion_storage;
static SemaphoreHandle_t completion;

static void lock_led(void) { portENTER_CRITICAL(&metadata); }
static void unlock_led(void) { portEXIT_CRITICAL(&metadata); }

static void signal_owner(void)
{
    lock_led();
    TaskHandle_t owner = led.owner;
    unlock_led();
    if (owner) xTaskNotifyGive(owner);
}

// Locked helpers. Neither the guard nor any engine lock or driver call is
// entered under the metadata lock. Engine epoch reads are atomic snapshots.
static bool overridden(void)
{
    return led.fault || led.net != QR_NET_ONLINE;
}

static uint32_t desired(void)
{
    static const uint32_t voice[] = {
        [QR_IND_IDLE] = 0x000400, [QR_IND_LISTENING] = 0x004040,
        [QR_IND_CONNECTING] = 0x000040, [QR_IND_SPEAKING] = 0x280040,
    };
    if (led.fault) return 0x400000;
    if (led.net == QR_NET_PROVISIONING) return 0x401000;
    if (led.net == QR_NET_OFFLINE) return 0x403000;
    if (led.manual) {
        if (led.blink_us && ((esp_timer_get_time() - led.blink_start) / led.blink_us) % 2) return 0;
        return led.manual_rgb;
    }
    if (led.voice == QR_IND_IDLE && led.pulse_until > esp_timer_get_time()) return 0x002010;
    if (led.voice == QR_IND_IDLE && qr_wake_guard_active()) return 0x080400;
    if (led.voice == QR_IND_PROCESSING) {
        // A 1.28 s triangle on blue only. Stay within the usual 64 peak.
        unsigned step = (esp_timer_get_time() / 40000) % 32;
        return 32 + 2 * (step <= 16 ? step : 32 - step);
    }
    return voice[led.voice];
}

static bool pending(void)
{
    return led.state != SLOT_FREE && led.state != REJECTED;
}

static bool reject(void)
{
    if (!pending()) return false;
    if (led.state == IN_FLIGHT || led.state == SENT) led.blackout = true;
    led.state = REJECTED;
    return true;
}

static void publish(bool rejected)
{
    unlock_led();
    if (rejected) xSemaphoreGive(completion);
    signal_owner();
}

void qr_indicator_fault(bool active)
{
    lock_led();
    led.fault = active;
    if (active) led.pulse_until = 0;
    publish(active && reject());
}

void qr_indicator_network(qr_indicator_net_t state)
{
    if ((unsigned)state > QR_NET_OFFLINE) return;
    lock_led();
    led.net = state;
    if (state != QR_NET_ONLINE) led.pulse_until = 0;
    publish(state != QR_NET_ONLINE && reject());
}

void qr_indicator_voice(qr_indicator_voice_t state)
{
    if ((unsigned)state > QR_IND_SPEAKING) return;
    lock_led();
    if (led.voice == state) {
        unlock_led();
        return;
    }
    led.voice = state;
    led.pulse_until = 0;
    publish(false);
}

void qr_indicator_guard_pulse(void)
{
    lock_led();
    if (led.voice != QR_IND_IDLE || led.manual || overridden() || pending() ||
        led.blackout || !engine_epoch_valid(engine_epoch())) {
        unlock_led();
        return;
    }
    led.pulse_until = esp_timer_get_time() + 160000;
    publish(false);
}

void qr_indicator_wake(void)
{
    lock_led();
    led.pulse_until = 0;
    led.manual = false;
    publish(reject());
}

bool qr_light_safe_off(void)
{
    // Safety retries outside the engine lock. Never wait for the task or
    // acquire hardware here, including during failed engine startup.
    lock_led();
    if (engine_epoch_valid(engine_epoch())) {
        unlock_led();
        return false;
    }
    led.manual = false;
    led.pulse_until = 0;
    bool rejected = reject();
    bool safe = !led.unsafe;
    led.blackout = !safe;
    publish(rejected);
    qr_gpio_safe_off();
    return safe;
}

bool qr_light_set(uint8_t red, uint8_t green, uint8_t blue)
{
    return qr_light_set_guarded(red, green, blue, NULL);
}

bool qr_light_set_guarded(uint8_t red, uint8_t green, uint8_t blue, qr_light_guard_t guard)
{
    // The voice epoch and job authority are local to the calling worker.
    uint32_t epoch = engine_voice_epoch();
    if (!epoch) epoch = engine_epoch();
    return qr_light_pattern(red, green, blue, 0, epoch, guard);
}

bool qr_light_pattern(uint8_t red, uint8_t green, uint8_t blue, unsigned ms,
                      uint32_t epoch, qr_light_guard_t guard)
{
    int64_t deadline = esp_timer_get_time() + 100000;
    lock_led();
    if (!led.owner || led.state != SLOT_FREE || led.blackout || overridden() ||
        !engine_epoch_valid(epoch)) {
        unlock_led();
        return false;
    }
    led.serial++;
    led.pulse_until = 0;
    led.rgb = ((uint32_t)red << 16) | ((uint32_t)green << 8) | blue;
    led.epoch = epoch;
    led.deadline = deadline;
    led.state = QUEUED;
    unlock_led();
    signal_owner();

    for (;;) {
        int64_t left = deadline - esp_timer_get_time();
        if (left > 0) xSemaphoreTake(completion, pdMS_TO_TICKS(left / 1000) + 1);
        lock_led();
        request_state_t state = led.state;
        unlock_led();
        // Revalidate only once hardware is staged. A packet arriving after
        // the grant is not by itself a revocation of an accepted command.
        bool check = state == STAGED || state == SENT;
        int64_t checked_at = esp_timer_get_time();
        bool allowed = checked_at < deadline && (!check || !guard || guard(state == STAGED));
        lock_led();
        int64_t now = esp_timer_get_time();
        if (!allowed && led.state == SENT && state == SENT && now < deadline &&
            engine_epoch_valid(epoch)) {
            // Preserve synchronous revocation semantics. Keep the slot until
            // black completes or this caller's original budget runs out.
            // A timeout never clears the owner's outstanding blackout.
            led.blackout = true;
            led.state = COMPENSATE;
            unlock_led();
            signal_owner();
            continue;
        }
        if (!allowed || now >= deadline || !engine_epoch_valid(epoch) || led.state == REJECTED) {
            reject();
            led.state = SLOT_FREE;
            unlock_led();
            signal_owner();
            return false;
        }
        if (state == STAGED && led.state == STAGED) {
            // Never leave an authorization waiting behind hardware setup,
            // recovery, or an unrelated frame.
            led.permit_until = checked_at + 5000;
            led.state = PERMITTED;
            unlock_led();
            signal_owner();
        } else if (state == SENT && led.state == SENT) {
            led.manual_rgb = led.rgb;
            led.blink_start = now;
            led.blink_us = (int64_t)ms * 1000;
            led.manual = true;
            led.state = SLOT_FREE;
            unlock_led();
            signal_owner();
            return true;
        } else {
            unlock_led();
        }
    }
}

// Owner only. Recheck the slot after every operation that can block. A late
// setup or completion may retire its own frame but cannot ACK a newer slot.
static void manual_step(uint64_t serial, uint32_t epoch, uint32_t rgb, bool stage)
{
    bool ready = stage ? qr_light_stage(rgb) : engine_output_begin(epoch);
    lock_led();
    bool same = led.serial == serial && led.state == (stage ? QUEUED : PERMITTED);
    int64_t now = esp_timer_get_time();
    bool valid = same && ready && engine_epoch_valid(epoch) && now < led.deadline &&
                 (stage || now < led.permit_until);
    if (!valid || stage) {
        if (valid) led.state = STAGED;
        else if (same) reject();
        unlock_led();
        if (!stage && ready) engine_output_end();
        if (same) xSemaphoreGive(completion);
        return;
    }
    led.state = IN_FLIGHT;
    led.unsafe = true;
    unlock_led();

    bool sent = qr_light_transmit();
    lock_led();
    led.known = sent;
    led.displayed = rgb;
    led.unsafe = !sent || rgb;
    same = led.serial == serial && led.state == IN_FLIGHT;
    if (same && sent && engine_epoch_valid(epoch) && esp_timer_get_time() < led.deadline) {
        led.state = SENT;
    } else {
        led.blackout = led.unsafe;
        if (same) reject();
    }
    unlock_led();
    engine_output_end();
    if (same) xSemaphoreGive(completion);
}

// Return true for a delayed retry. Safety black is unconditional and cannot
// deadlock trying to acquire an admission that is closed by the latch.
static bool refresh(uint32_t epoch, uint32_t rgb, bool black)
{
    if (!qr_light_stage(rgb)) return true;
    if (!black && !engine_output_begin(epoch)) return true;
    lock_led();
    bool valid = black ? led.blackout :
                 engine_epoch_valid(epoch) && !led.blackout && !pending() && desired() == rgb;
    if (valid) led.unsafe = true;
    unlock_led();
    bool sent = valid && qr_light_transmit();
    if (valid) {
        lock_led();
        led.known = sent;
        led.displayed = rgb;
        led.unsafe = !sent || rgb;
        led.blackout = !sent;
        bool compensated = black && sent && led.state == COMPENSATE;
        if (compensated) led.state = REJECTED;
        unlock_led();
        if (compensated) xSemaphoreGive(completion);
    }
    if (!black) engine_output_end();
    return valid && !sent;
}

static TickType_t service(void)
{
    const TickType_t retry = pdMS_TO_TICKS(25) + 1;
    lock_led();
    uint32_t phase = engine_epoch();
    bool stopped = !engine_epoch_valid(phase);
    if (stopped) {
        led.manual = false;
        led.pulse_until = 0;
        led.blackout = led.unsafe;
    }
    if (pending() && (stopped || led.epoch != phase || esp_timer_get_time() >= led.deadline)) {
        reject();
        unlock_led();
        xSemaphoreGive(completion);
        return 0;
    }
    if (led.blackout) {
        unlock_led();
        return refresh(phase, 0, true) ? retry : 0;
    }
    if (stopped) {
        unlock_led();
        return retry; // engine_arm has no notification hook
    }
    if (pending()) {
        bool stage = led.state == QUEUED;
        bool run = stage || led.state == PERMITTED;
        uint64_t serial = led.serial;
        uint32_t rgb = led.rgb;
        unlock_led();
        if (run) manual_step(serial, phase, rgb, stage);
        return run ? 0 : retry;
    }
    uint32_t rgb = desired();
    bool changed = !led.known || led.displayed != rgb;
    bool animate = !overridden() && !led.manual &&
                   (led.voice == QR_IND_PROCESSING || (led.voice == QR_IND_IDLE && rgb == 0x002010));
    int64_t next = led.manual && led.blink_us && !overridden() ?
        led.blink_us - (esp_timer_get_time() - led.blink_start) % led.blink_us : 0;
    bool amber = !led.manual && rgb == 0x080400;
    unlock_led();
    if (!changed && next) return pdMS_TO_TICKS(next / 1000) + 1;
    if (!changed && amber) return pdMS_TO_TICKS(1000);
    if (!changed) return animate ? pdMS_TO_TICKS(40) + 1 : portMAX_DELAY;
    return refresh(phase, rgb, false) ? retry : 0;
}

static void led_task(void *arg)
{
    (void)arg;
    TickType_t wait = portMAX_DELAY;
    for (;;) {
        if (wait) ulTaskNotifyTake(pdTRUE, wait);
        wait = service();
    }
}

bool qr_indicator_start(void)
{
    lock_led();
    if (led.owner || led.starting) {
        bool started = led.owner != NULL;
        unlock_led();
        return started;
    }
    led.starting = true;
    unlock_led();
    TaskHandle_t owner = NULL;
    if (!completion) completion = xSemaphoreCreateBinaryStatic(&completion_storage);
    bool ok = completion &&
              xTaskCreatePinnedToCoreWithCaps(led_task, "led", 3 * 1024, NULL, 3, &owner, 0,
                                              MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) == pdPASS;
    lock_led();
    led.starting = false;
    if (ok) led.owner = owner;
    unlock_led();
    if (ok) signal_owner();
    return ok;
}

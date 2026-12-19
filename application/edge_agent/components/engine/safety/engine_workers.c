// SPDX-License-Identifier: Apache-2.0
#if !defined(ESP_PLATFORM) && !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "engine_internal.h"
#include <stdlib.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#if !CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM || !CONFIG_ESP_TASK_WDT_INIT
#error "S31 engine requires PSRAM worker stacks and an initialized TWDT"
#endif

static portMUX_TYPE metadata = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t workers[E_WORKERS];

void e_lock(void) { portENTER_CRITICAL(&metadata); }
void e_unlock(void) { portEXIT_CRITICAL(&metadata); }
void e_notify(e_worker_t worker) { xTaskNotifyGive(workers[worker]); }
bool e_voice_owner(void) { return xTaskGetCurrentTaskHandle() == workers[E_VOICE]; }
uint64_t e_now_us(void) { return (uint64_t)esp_timer_get_time(); }

static bool wait_for_work(e_worker_t worker, bool retry)
{
    if (worker == E_FLEET) {
        // Always give the idle task a turn, even under continuous submission.
        vTaskDelay(1);
    } else {
        ulTaskNotifyTake(pdTRUE, retry ? pdMS_TO_TICKS(10) + 1 : portMAX_DELAY);
    }
    return true;
}

static bool feed(void) { return esp_task_wdt_reset() == ESP_OK; }

#else
#include <pthread.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static pthread_mutex_t metadata = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wakeup = PTHREAD_COND_INITIALIZER;
static pthread_t workers[E_WORKERS];
static bool stopping, notified[E_WORKERS];
#ifdef ENGINE_HOST_TEST
void (*engine_host_probe)(e_probe_t point);
atomic_bool engine_host_twdt_error;
#endif

void e_lock(void) { pthread_mutex_lock(&metadata); }
void e_unlock(void) { pthread_mutex_unlock(&metadata); }
void e_notify(e_worker_t worker)
{
    e_lock();
    notified[worker] = true;
    pthread_cond_broadcast(&wakeup);
    e_unlock();
}

bool e_voice_owner(void) { return pthread_equal(pthread_self(), workers[E_VOICE]) != 0; }
uint64_t e_now_us(void)
{
#ifdef _WIN32
    LARGE_INTEGER counter, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return (uint64_t)(counter.QuadPart / frequency.QuadPart) * 1000000 +
           (uint64_t)(counter.QuadPart % frequency.QuadPart) * 1000000 / frequency.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
#endif
}

static bool wait_for_work(e_worker_t worker, bool retry)
{
    e_lock();
    if (worker == E_FLEET || retry) {
        struct timespec end;
        clock_gettime(CLOCK_REALTIME, &end);
        end.tv_nsec += retry ? 10000000 : 1000000;
        if (end.tv_nsec >= 1000000000) {
            end.tv_sec++;
            end.tv_nsec -= 1000000000;
        }
        while (!stopping && !notified[worker]) {
            if (pthread_cond_timedwait(&wakeup, &metadata, &end)) break;
        }
    } else {
        while (!stopping && !notified[worker]) pthread_cond_wait(&wakeup, &metadata);
    }
    notified[worker] = false;
    bool run = !stopping;
    e_unlock();
    return run;
}

static bool feed(void)
{
#ifdef ENGINE_HOST_TEST
    if (atomic_load(&engine_host_twdt_error)) return false;
#endif
    E_PROBE(E_FEED);
    return true;
}
#endif

static void worker_loop(e_worker_t worker)
{
    bool retry = false;
    while (wait_for_work(worker, retry)) {
        if (!engine_epoch()) continue;
        if (worker == E_SAFETY) {
            retry = e_safety_step();
        } else if (worker == E_VOICE) {
            e_voice_step();
        } else if (e_fleet_round() && !feed()) {
            e_watchdog_fault();
        }
    }
}

#ifdef ESP_PLATFORM
static void entry(void *arg)
{
    // Startup barrier. No task may own resources before all tasks exist and
    // the scheduler is subscribed. Failed startup deletes only blocked tasks.
    // Keep a second notification if an admission raced the startup signal.
    ulTaskNotifyTake(pdFALSE, portMAX_DELAY);
    worker_loop((e_worker_t)(uintptr_t)arg);
}

bool e_workers_start(void)
{
    if (xTaskCreatePinnedToCore(entry, "safety", 4096, (void *)(uintptr_t)E_SAFETY,
                                17, &workers[E_SAFETY], 1) != pdPASS) return false;
    unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (xTaskCreatePinnedToCoreWithCaps(entry, "voice", 32768, (void *)(uintptr_t)E_VOICE,
                                        4, &workers[E_VOICE], 1, caps) != pdPASS) goto fail_voice;
    if (xTaskCreatePinnedToCoreWithCaps(entry, "fleet", 32768, (void *)(uintptr_t)E_FLEET,
                                        3, &workers[E_FLEET], 1, caps) != pdPASS) goto fail_fleet;
    if (esp_task_wdt_add(workers[E_FLEET]) != ESP_OK) goto fail_twdt;
    for (unsigned i = 0; i < E_WORKERS; ++i) e_notify((e_worker_t)i);
    return true;
fail_twdt:
    vTaskDeleteWithCaps(workers[E_FLEET]);
fail_fleet:
    vTaskDeleteWithCaps(workers[E_VOICE]);
fail_voice:
    vTaskDelete(workers[E_SAFETY]);
    return false;
}
#else
static void *entry(void *arg)
{
    worker_loop((e_worker_t)(uintptr_t)arg);
    return NULL;
}

static void join_workers(unsigned count)
{
    e_lock();
    stopping = true;
    pthread_cond_broadcast(&wakeup);
    e_unlock();
    for (unsigned i = 0; i < count; ++i) pthread_join(workers[i], NULL);
}

#ifdef ENGINE_HOST_TEST
void engine_host_shutdown(void) { join_workers(E_WORKERS); }
#endif

bool e_workers_start(void)
{
    stopping = false;
    for (unsigned i = 0; i < E_WORKERS; ++i) {
        if (pthread_create(&workers[i], NULL, entry, (void *)(uintptr_t)i)) {
            join_workers(i);
            return false;
        }
    }
#ifdef ENGINE_HOST_TEST
    if (atomic_load(&engine_host_twdt_error)) {
        join_workers(E_WORKERS);
        return false;
    }
#endif
    return true;
}
#endif

// SPDX-License-Identifier: Apache-2.0
#include "store_host.h"
#include "claw_paths.h"
#include "data_mount.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

struct task {
    pthread_t thread;
    void (*entry)(void *);
    void *arg;
};

struct mailbox {
    pthread_mutex_t lock;
    pthread_cond_t ready;
    size_t capacity, width, count, start;
    void *pending[6];
};

static struct task owner;
static _Thread_local TaskHandle_t self;
static atomic_bool fail_alloc, fail_mount;
static atomic_llong now_us;
static const char *volume;

void host_volume(const char *name)
{
    volume = name;
}

void host_mount_fault(bool fault)
{
    fail_mount = fault;
}

void host_fail_allocation(void)
{
    fail_alloc = true;
}

esp_err_t data_mount_open(void)
{
    assert(self == &owner);
    return fail_mount ? ESP_FAIL : claw_paths_set(CLAW_PATH_DATA, volume);
}

bool data_mount_ready(void)
{
    return !fail_mount && claw_paths_get(CLAW_PATH_DATA);
}

const char *data_mount_reason(void)
{
    return data_mount_ready() ? "ok" : "storage_io_failed";
}

int64_t esp_timer_get_time(void)
{
    return now_us;
}

void host_advance(int64_t us)
{
    atomic_fetch_add(&now_us, us);
}

void *heap_caps_calloc(size_t count, size_t size, unsigned flags)
{
    assert(flags == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return atomic_exchange(&fail_alloc, false) ? NULL : calloc(count, size);
}

TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return self;
}

static void *worker(void *arg)
{
    self = arg;
    self->entry(self->arg);
    return NULL;
}

int xTaskCreatePinnedToCoreWithCaps(void (*entry)(void *), const char *name, size_t stack,
                                    void *arg, int priority, TaskHandle_t *out,
                                    int core, unsigned flags)
{
    assert(!owner.entry && !strcmp(name, "store") && stack == 12 * 1024 && priority == 4);
    assert(core == 0 && flags == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    owner.entry = entry;
    owner.arg = arg;
    *out = &owner;
    return pthread_create(&owner.thread, NULL, worker, &owner) == 0 ? pdPASS : 0;
}

QueueHandle_t xQueueCreate(size_t capacity, size_t width)
{
    assert((capacity == 6 && width == sizeof(void *)) || (capacity == 1 && !width));
    QueueHandle_t q = calloc(1, sizeof(*q));
    assert(q);
    assert(!pthread_mutex_init(&q->lock, NULL));
    assert(!pthread_cond_init(&q->ready, NULL));
    q->capacity = capacity;
    q->width = width;
    return q;
}

int xQueueSend(QueueHandle_t q, const void *message, int wait)
{
    assert(wait == 0);
    pthread_mutex_lock(&q->lock);
    int ok = q->count < q->capacity;
    if (ok) {
        if (q->width) memcpy(&q->pending[(q->start + q->count) % q->capacity], message, q->width);
        ++q->count;
        pthread_cond_signal(&q->ready);
    }
    pthread_mutex_unlock(&q->lock);
    return ok;
}

int xQueueReceive(QueueHandle_t q, void *message, int wait)
{
    assert(wait == portMAX_DELAY);
    pthread_mutex_lock(&q->lock);
    while (!q->count) pthread_cond_wait(&q->ready, &q->lock);
    if (q->width) memcpy(message, &q->pending[q->start], q->width);
    q->start = (q->start + 1) % q->capacity;
    --q->count;
    pthread_mutex_unlock(&q->lock);
    return pdTRUE;
}

void vQueueDelete(QueueHandle_t q)
{
    assert(!q->count);
    assert(!pthread_cond_destroy(&q->ready));
    assert(!pthread_mutex_destroy(&q->lock));
    free(q);
}

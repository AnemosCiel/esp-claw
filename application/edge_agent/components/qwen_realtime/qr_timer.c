// SPDX-License-Identifier: Apache-2.0
#include "qr_timer.h"

#include <stdatomic.h>
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

typedef struct {
    esp_timer_handle_t handle;
    atomic_bool fired;
    int64_t due_us;
    int duration_sec;
    char label[QR_TIMER_LABEL_BYTES + 1];
} slot_t;

// The serial Lua worker and RX share these boot-lifetime slots. The timer
// service never waits for either worker or touches the audio path.
static slot_t slots[QR_TIMER_COUNT];
static StaticSemaphore_t storage;
static SemaphoreHandle_t lock;

static void fire(void *arg)
{
    atomic_store(&((slot_t *)arg)->fired, true);
}

void qr_timer_init(void)
{
    lock = xSemaphoreCreateMutexStatic(&storage);
}

int qr_timer_set(int seconds, const char *label)
{
    if (seconds < 5 || seconds > 10800 || strlen(label) > QR_TIMER_LABEL_BYTES) return -1;
    int id = 0;
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < QR_TIMER_COUNT; ++i) {
        slot_t *s = &slots[i];
        if (s->due_us) continue;
        const esp_timer_create_args_t args = {.callback = fire, .arg = s, .name = "qr_alarm"};
        int64_t delay = seconds * INT64_C(1000000);
        int64_t deadline = esp_timer_get_time() + delay;
        if ((!s->handle && esp_timer_create(&args, &s->handle) != ESP_OK) ||
            esp_timer_start_once(s->handle, delay) != ESP_OK) {
            id = -1;
            break;
        }
        s->due_us = deadline;
        s->duration_sec = seconds;
        strcpy(s->label, label);
        id = i + 1;
        break;
    }
    xSemaphoreGive(lock);
    return id;
}

int qr_timer_list(qr_timer_info_t out[QR_TIMER_COUNT])
{
    int count = 0;
    xSemaphoreTake(lock, portMAX_DELAY);
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < QR_TIMER_COUNT; ++i) {
        const slot_t *s = &slots[i];
        if (!s->due_us) continue;
        qr_timer_info_t *item = &out[count++];
        item->id = i + 1;
        item->seconds = s->due_us > now ? (s->due_us - now + 999999) / 1000000 : 0;
        strcpy(item->label, s->label);
    }
    xSemaphoreGive(lock);
    return count;
}

int qr_timer_cancel(int id)
{
    int count = 0;
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < QR_TIMER_COUNT; ++i) {
        slot_t *s = &slots[i];
        if (!s->due_us || (id && id != i + 1)) continue;
        // Wait out a callback racing cancellation before reusing this slot.
        esp_timer_stop_blocking(s->handle, portMAX_DELAY);
        atomic_store(&s->fired, false);
        s->due_us = 0;
        ++count;
    }
    xSemaphoreGive(lock);
    return count;
}

bool qr_timer_poll(qr_audio_handle_t audio, qr_timer_info_t *fired)
{
    for (int i = 0; i < QR_TIMER_COUNT; ++i) {
        slot_t *s = &slots[i];
        if (!atomic_load(&s->fired)) continue;
        xSemaphoreTake(lock, portMAX_DELAY);
        // Leave the alarm pending while a reply or a previous ring drains.
        bool play = atomic_load(&s->fired) && qr_audio_alarm(audio);
        if (play) {
            *fired = (qr_timer_info_t){.id = i + 1, .seconds = s->duration_sec};
            strcpy(fired->label, s->label);
            atomic_store(&s->fired, false);
            s->due_us = 0;
        }
        xSemaphoreGive(lock);
        return play;
    }
    return false;
}

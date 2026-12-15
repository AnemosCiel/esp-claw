// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

// Only workers which never write flash may use this pair. The owner reaps
// stopped tasks so teardown never needs a temporary self-deletion task.
static inline bool qr_worker_start(TaskFunction_t fn, const char *name, uint32_t stack,
                                   void *arg, unsigned priority, TaskHandle_t *handle)
{
#if CONFIG_QWEN_REALTIME_ONLY
#if !CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
#error "Realtime audio workers require PSRAM stack support"
#endif
    return xTaskCreateWithCaps(fn, name, stack, arg, priority, handle,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
#else
    return xTaskCreate(fn, name, stack, arg, priority, handle) == pdPASS;
#endif
}

static inline void qr_worker_delete(TaskHandle_t task)
{
#if CONFIG_QWEN_REALTIME_ONLY
    vTaskDeleteWithCaps(task);
#else
    vTaskDelete(task);
#endif
}

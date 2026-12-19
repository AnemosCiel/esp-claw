// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct mailbox *QueueHandle_t;
typedef struct mailbox *SemaphoreHandle_t;
typedef struct task *TaskHandle_t;
enum { pdTRUE = 1, pdPASS = 1, portMAX_DELAY = -1 };

QueueHandle_t xQueueCreate(size_t capacity, size_t width);
int xQueueSend(QueueHandle_t q, const void *message, int wait);
int xQueueReceive(QueueHandle_t q, void *message, int wait);
void vQueueDelete(QueueHandle_t q);

#define xSemaphoreCreateBinary() xQueueCreate(1, 0)
#define xSemaphoreTake(q, wait) xQueueReceive(q, NULL, wait)
#define xSemaphoreGive(q) xQueueSend(q, NULL, 0)
#define vSemaphoreDelete(q) vQueueDelete(q)

TaskHandle_t xTaskGetCurrentTaskHandle(void);
int xTaskCreatePinnedToCoreWithCaps(void (*entry)(void *), const char *name, size_t stack,
                                    void *arg, int priority, TaskHandle_t *out,
                                    int core, unsigned flags);

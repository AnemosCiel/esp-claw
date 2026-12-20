// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>

typedef int esp_err_t;
typedef unsigned TickType_t;
typedef void *SemaphoreHandle_t, *TaskHandle_t, *i2c_master_bus_handle_t, *i2s_chan_handle_t;
typedef void (*TaskFunction_t)(void *);
typedef void audio_codec_ctrl_if_t, audio_codec_if_t;
typedef struct { void *handle, *data; int mode; } afe_aec_handle_t;

enum { ESP_OK, ESP_ERR_INVALID_ARG, ESP_ERR_NO_MEM, ESP_ERR_INVALID_SIZE,
       AFE_TYPE_FD, AFE_MODE_LOW_COST, AEC_MODE_FD_LOW_COST, MALLOC_CAP_SPIRAM,
       MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL, pdTRUE, pdPASS, portMAX_DELAY };
#define CONFIG_QR_AEC_DELAY_MS 80
#define CONFIG_QR_PLAYBACK_GAIN_PERCENT 35
#define ESP_RETURN_ON_FALSE(cond, err, ...) do { if (!(cond)) return (err); } while (0)
#define ESP_RETURN_ON_ERROR(call, ...) do { int rc = (call); if (rc) return rc; } while (0)
#define ESP_LOGI(tag, ...) do { (void)(tag); if (0) printf(__VA_ARGS__); } while (0)
#define ESP_LOGE ESP_LOGI
#define ESP_LOGW ESP_LOGI
#define pdMS_TO_TICKS(ms) (ms)

const char *esp_err_to_name(int);
afe_aec_handle_t *afe_aec_create(const char *, int, int, int);
int afe_aec_get_chunksize(afe_aec_handle_t *);
size_t afe_aec_process(afe_aec_handle_t *, int16_t *, int16_t *);
void afe_aec_destroy(afe_aec_handle_t *);
void *heap_caps_calloc(size_t, size_t, unsigned);
void *heap_caps_malloc(size_t, unsigned);
void *heap_caps_aligned_alloc(size_t, size_t, unsigned);
void heap_caps_free(void *);
size_t heap_caps_get_largest_free_block(unsigned);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateBinary(void);
void vSemaphoreDelete(SemaphoreHandle_t);
int xTaskCreate(TaskFunction_t, const char *, unsigned, void *, unsigned, TaskHandle_t *);
void vTaskDelete(TaskHandle_t);
TickType_t xTaskGetTickCount(void);
int64_t esp_timer_get_time(void);
void vTaskSuspend(TaskHandle_t);
void vTaskDelay(unsigned);
int xSemaphoreTake(SemaphoreHandle_t, unsigned);
void xSemaphoreGive(SemaphoreHandle_t);

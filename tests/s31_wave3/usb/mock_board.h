// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define CONFIG_ESP_CONSOLE_UART_DEFAULT 1
#define CONFIG_ESP_CONSOLE_SECONDARY_NONE 1
#define ESP_LOGW(...) ((void)0)
enum { MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2, MALLOC_CAP_SPIRAM = 4,
       pdPASS = 1, portMAX_DELAY = 1000000 };

typedef struct {
    uint32_t tx_buffer_size, rx_buffer_size;
} usb_serial_jtag_driver_config_t;
bool usb_serial_jtag_is_driver_installed(void);
esp_err_t usb_serial_jtag_driver_install(usb_serial_jtag_driver_config_t *config);
esp_err_t usb_serial_jtag_driver_uninstall(void);
bool usb_serial_jtag_is_connected(void);
int usb_serial_jtag_read_bytes(void *out, uint32_t max, uint32_t ticks);
int usb_serial_jtag_write_bytes(const void *src, size_t len, uint32_t ticks);
esp_err_t usb_serial_jtag_wait_tx_done(uint32_t ticks);
int64_t esp_timer_get_time(void);

typedef struct worker *TaskHandle_t;
int xTaskCreatePinnedToCoreWithCaps(void (*run)(void *), const char *name, int stack, void *arg,
                                   unsigned priority, TaskHandle_t *out, int core, uint32_t caps);
void vTaskDeleteWithCaps(TaskHandle_t task);
void xTaskNotifyGive(TaskHandle_t task);
void ulTaskNotifyTake(int clear, unsigned ticks);
void vTaskDelay(unsigned ticks);
void *heap_caps_calloc(size_t count, size_t size, uint32_t caps);
void heap_caps_free(void *ptr);
uint32_t heap_caps_get_free_size(uint32_t caps);
uint32_t heap_caps_get_minimum_free_size(uint32_t caps);
uint32_t heap_caps_get_largest_free_block(uint32_t caps);

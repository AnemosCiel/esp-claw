// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

enum {
    MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_SPIRAM = 2, MALLOC_CAP_8BIT = 4,
    ESP_OK = 0, HTTP_TRANSPORT_OVER_SSL = 2, portTICK_PERIOD_MS = 1, pdPASS = 1,
};

typedef struct {
    const char *host, *path, *query;
    int transport_type, timeout_ms, buffer_size, buffer_size_tx;
    int (*crt_bundle_attach)(void *);
    bool disable_auto_redirect;
} esp_http_client_config_t;
typedef struct reply *esp_http_client_handle_t;

int esp_crt_bundle_attach(void *cfg);
int64_t esp_timer_get_time(void);
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *opts);
int esp_http_client_open(esp_http_client_handle_t http, int len);
void esp_http_client_set_timeout_ms(esp_http_client_handle_t http, int ms);
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t http);
int esp_http_client_get_status_code(esp_http_client_handle_t http);
int esp_http_client_read(esp_http_client_handle_t http, char *buf, int len);
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t http);
void esp_http_client_cleanup(esp_http_client_handle_t http);
int xTaskCreate(void (*entry)(void *), const char *name, unsigned stack, void *arg,
                unsigned priority, void *handle);
void vTaskDelay(unsigned ticks);
void vTaskDelete(void *task);
void *heap_caps_malloc(size_t n, unsigned flags);
void *heap_caps_calloc(size_t n, size_t size, unsigned flags);

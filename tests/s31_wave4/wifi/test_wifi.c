// SPDX-License-Identifier: Apache-2.0
#include <assert.h>
#include <pthread.h>
#include <stdio.h>

typedef int esp_err_t;
typedef pthread_mutex_t StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;
enum { ESP_OK, ESP_ERR_WIFI_NOT_INIT, ESP_ERR_WIFI_NOT_STARTED };
enum { WIFI_PS_NONE, WIFI_PS_MIN_MODEM };
static unsigned checks, warnings, writes;
static int driver_error, policy = WIFI_PS_MIN_MODEM;
#define CHECK(expr) do { ++checks; assert(expr); } while (0)
#define ESP_LOGW(tag, ...) ((void)(tag), ++warnings)
#define pdTRUE 1
#define xSemaphoreCreateMutexStatic(p) (pthread_mutex_init(p, NULL) == 0 ? (p) : NULL)
#define xSemaphoreTake(p, timeout) (pthread_mutex_lock(p) == 0)
#define xSemaphoreGive(p) assert(pthread_mutex_unlock(p) == 0)

static esp_err_t esp_wifi_set_ps(int requested)
{
    ++writes;
    if (!driver_error) policy = requested;
    return driver_error;
}

#include "qr_latency.h"

static void *other_user(void *arg)
{
    qr_wifi_lease_t *lease = arg;
    for (unsigned i = 0; i < 10000; ++i) {
        assert(qr_wifi_begin(lease));
        assert(qr_wifi_end(lease));
    }
    return NULL;
}

int main(void)
{
    qr_wifi_lease_t prefetch = {0}, session = {0};
    CHECK(!qr_wifi_begin(&session) && qr_wifi_end(&session) && warnings == 1);
    qr_wifi_ps_init();
    CHECK(qr_wifi_end(&session) && writes == 0);
    CHECK(qr_wifi_begin(&prefetch) && policy == WIFI_PS_NONE);
    CHECK(qr_wifi_begin(&prefetch) && qr_wifi_begin(&session) && writes == 1 && qr_ps_users == 2);
    CHECK(qr_wifi_end(&prefetch) && qr_wifi_end(&prefetch) && writes == 1 && qr_ps_users == 1);
    CHECK(qr_wifi_end(&session) && writes == 2 && policy == WIFI_PS_MIN_MODEM && !qr_ps_users);

    driver_error = ESP_ERR_WIFI_NOT_INIT;
    CHECK(!qr_wifi_begin(&session) && qr_wifi_end(&session) && !qr_ps_users);
    driver_error = ESP_ERR_WIFI_NOT_STARTED;
    CHECK(!qr_wifi_begin(&prefetch) && qr_wifi_end(&prefetch) && !qr_ps_users);
    CHECK(warnings == 3 && writes == 4 && policy == WIFI_PS_MIN_MODEM);
    driver_error = ESP_OK;
    CHECK(qr_wifi_begin(&session));
    driver_error = ESP_ERR_WIFI_NOT_STARTED;
    CHECK(!qr_wifi_end(&session) && !qr_ps_users);
    driver_error = ESP_OK;
    CHECK(qr_wifi_end(&session) && policy == WIFI_PS_MIN_MODEM);

    CHECK(qr_wifi_begin(&prefetch));
    driver_error = ESP_ERR_WIFI_NOT_STARTED;
    CHECK(!qr_wifi_end(&prefetch) && !qr_wifi_end(&prefetch) && !qr_ps_users);
    driver_error = ESP_OK;
    CHECK(qr_wifi_begin(&session));
    CHECK(qr_wifi_end(&prefetch) && policy == WIFI_PS_NONE && qr_ps_users == 1);
    unsigned before = writes;
    pthread_t threads[2];
    qr_wifi_lease_t other[2] = {0};
    for (int i = 0; i < 2; ++i) CHECK(!pthread_create(&threads[i], NULL, other_user, &other[i]));
    for (int i = 0; i < 2; ++i) CHECK(!pthread_join(threads[i], NULL));
    CHECK(writes == before && qr_ps_users == 1);
    CHECK(qr_wifi_end(&session) && policy == WIFI_PS_MIN_MODEM && !qr_ps_users);
    CHECK(!pthread_mutex_destroy(qr_ps_mutex));
    printf("wifi4: %u/%u checks PASS\n", checks, checks);
    return 0;
}

// SPDX-License-Identifier: Apache-2.0
#include "qr_weather.h"

#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include "qr_config.h"
#include "s31_json.h"
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef QR_WEATHER_HOST
#include "weather_host.h"
#else
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

enum { BODY_LIMIT = 4096, HTTP_BLOCK = 512, QUERY_CAP = 320 };
typedef enum { GEOCODE, LOCATE_IP, FORECAST } endpoint_t;
static const struct { const char *host, *path; } endpoints[] = {
    [GEOCODE] = { "geocoding-api.open-meteo.com", "/v1/search" },
    [LOCATE_IP] = { "ipwho.is", "/" },
    [FORECAST] = { "api.open-meteo.com", "/v1/forecast" },
};
static atomic_flag busy = ATOMIC_FLAG_INIT;

// DNS, TLS and socket teardown can block beyond a transport timeout. A single
// worker owns the HTTP handles. It never retains the caller's stack, Lua VM,
// configuration or cancellation context. No second worker can queue behind it.
typedef struct {
    atomic_uint refs;
    atomic_bool done, cancelled;
    int64_t deadline;
    const char *error;
    qr_weather_result_t result;
} weather_job_t;

static void release(weather_job_t *job)
{
    if (atomic_fetch_sub(&job->refs, 1) == 1) {
        free(job);
        atomic_flag_clear(&busy);
    }
}

static int remaining_ms(const weather_job_t *job)
{
    if (atomic_load(&job->cancelled)) return 0;
    int64_t left = job->deadline - esp_timer_get_time();
    return left > 0 ? (int)(left / 1000) : 0;
}

static const char *read_body(weather_job_t *job, esp_http_client_handle_t http,
                             char *body, size_t *used)
{
    if (esp_http_client_open(http, 0) != ESP_OK) return "network";
    int left = remaining_ms(job);
    if (!left) return "timeout";
    esp_http_client_set_timeout_ms(http, left);
    int64_t length = esp_http_client_fetch_headers(http);
    if (length < 0 || esp_http_client_get_status_code(http) != 200) return "network";
    if (length > BODY_LIMIT) return "too_large";
    // Always read even when the parser already saw the final byte during
    // fetch_headers. IDF still holds that body prefix in its internal cache.
    for (;;) {
        left = remaining_ms(job);
        if (!left) return "timeout";
        esp_http_client_set_timeout_ms(http, left);
        size_t cap = BODY_LIMIT + 1 - *used;
        int n = esp_http_client_read(http, body + *used, cap > HTTP_BLOCK ? HTTP_BLOCK : (int)cap);
        if (n < 0) return "network";
        *used += n;
        if (*used > BODY_LIMIT) return "too_large";
        // The first read is as large as the IDF RX buffer and therefore
        // drains any cached prefix. A chunk terminator alone can return 0.
        if (esp_http_client_is_complete_data_received(http)) {
            return !length || *used == (size_t)length ? NULL : "network";
        }
        if (!n) return "network";
    }
}

// Pass a fixed host and path separately. The SDK's full URL parser can log
// its input on failure. No external string can select a host or a path.
static const char *get_json(weather_job_t *job, endpoint_t endpoint, const char *query,
                            char *body, cJSON **root)
{
    int left = remaining_ms(job);
    if (!left) return "timeout";
    esp_http_client_config_t options = {
        .host = endpoints[endpoint].host, .path = endpoints[endpoint].path, .query = query,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .crt_bundle_attach = esp_crt_bundle_attach, .disable_auto_redirect = true,
        .timeout_ms = left, .buffer_size = HTTP_BLOCK, .buffer_size_tx = HTTP_BLOCK,
    };
    esp_http_client_handle_t http = esp_http_client_init(&options);
    if (!http) return "network";
    size_t used = 0;
    const char *error = read_body(job, http, body, &used);
    esp_http_client_cleanup(http);
    if (!remaining_ms(job)) return "timeout";
    if (error) return error;
    *root = s31_json_parse(body, used, BODY_LIMIT, 8, 160);
    return cJSON_IsObject(*root) ? NULL : "invalid_response";
}

static const cJSON *field(const cJSON *obj, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(obj, key);
}

static bool within(const cJSON *v, int min, int max)
{
    return cJSON_IsNumber(v) && v->valuedouble >= min && v->valuedouble <= max;
}

static const char *location(weather_job_t *job, char *body, double *lat, double *lon)
{
    char params[QUERY_CAP];
    bool ip = !job->result.city[0];
    if (ip) {
        strcpy(params, "fields=success,city,latitude,longitude");
    } else {
        static const char hex[] = "0123456789ABCDEF";
        char encoded[3 * sizeof(job->result.city)];
        char *dst = encoded;
        for (const unsigned char *p = (const unsigned char *)job->result.city; *p; ++p) {
            *dst++ = '%';
            *dst++ = hex[*p >> 4];
            *dst++ = hex[*p & 15];
        }
        *dst = 0;
        int n = snprintf(params, sizeof(params), "name=%s&count=1&language=zh&format=json", encoded);
        if (n < 0 || n >= (int)sizeof(params)) return "invalid_city";
    }
    cJSON *root = NULL;
    const char *error = get_json(job, ip ? LOCATE_IP : GEOCODE, params, body, &root);
    if (!error) {
        const cJSON *results = field(root, "results");
        const cJSON *place = ip ? root : cJSON_GetArrayItem(results, 0);
        const cJSON *x = field(place, "latitude"), *y = field(place, "longitude");
        const char *name = cJSON_GetStringValue(field(place, ip ? "city" : "name"));
        if (ip && !cJSON_IsTrue(field(root, "success"))) {
            error = "location_failed";
        } else if (!ip && !results && cJSON_IsNumber(field(root, "generationtime_ms"))) {
            error = "city_not_found";
        } else if (!ip && cJSON_IsArray(results) && !place) {
            error = "city_not_found";
        } else if ((!ip && !cJSON_IsArray(results)) || !cJSON_IsObject(place) ||
                   !within(x, -90, 90) || !within(y, -180, 180) ||
                   !name || !qr_city_normalize(name, job->result.city) || !job->result.city[0]) {
            error = ip ? "location_failed" : "invalid_response";
        } else {
            *lat = x->valuedouble;
            *lon = y->valuedouble;
        }
    }
    cJSON_Delete(root);
    if (ip && error && (!strcmp(error, "invalid_response") || !strcmp(error, "network"))) {
        return "location_failed";
    }
    return error;
}

static bool weather_code(const cJSON *v)
{
    return within(v, 0, 99) && v->valuedouble == v->valueint;
}

static bool pair(const cJSON *v)
{
    return cJSON_IsArray(v) && cJSON_GetArraySize(v) == 2;
}

static bool forecast(const cJSON *root, qr_weather_result_t *out)
{
    const cJSON *now = field(root, "current"), *daily = field(root, "daily");
    const cJSON *temp = field(now, "temperature_2m"), *feel = field(now, "apparent_temperature");
    const cJSON *rh = field(now, "relative_humidity_2m"), *wind = field(now, "wind_speed_10m");
    const cJSON *code = field(now, "weather_code"), *codes = field(daily, "weather_code");
    const cJSON *max = field(daily, "temperature_2m_max"), *min = field(daily, "temperature_2m_min");
    if (!within(temp, -100, 100) || !within(feel, -150, 150) || !within(rh, 0, 100) ||
        !within(wind, 0, 500) || !weather_code(code) || !pair(max) || !pair(min) || !pair(codes)) {
        return false;
    }
    out->temperature = (int)lround(temp->valuedouble);
    out->apparent = (int)lround(feel->valuedouble);
    out->humidity = (int)lround(rh->valuedouble);
    out->wind = (int)lround(wind->valuedouble);
    out->code = code->valueint;
    for (int i = 0; i < 2; ++i) {
        const cJSON *high = cJSON_GetArrayItem(max, i), *low = cJSON_GetArrayItem(min, i);
        const cJSON *wmo = cJSON_GetArrayItem(codes, i);
        if (!within(high, -100, 100) || !within(low, -100, 100) ||
            high->valuedouble < low->valuedouble || !weather_code(wmo)) return false;
        out->days[i] = (qr_weather_day_t) {
            .high = (int)lround(high->valuedouble), .low = (int)lround(low->valuedouble),
            .code = wmo->valueint,
        };
    }
    return true;
}

static const char *query(weather_job_t *job, char *body)
{
    double lat = 0, lon = 0;
    const char *error = location(job, body, &lat, &lon);
    if (error) return error;
    char params[QUERY_CAP];
    int n = snprintf(params, sizeof(params),
                     "latitude=%.5f&longitude=%.5f"
                     "&current=temperature_2m,apparent_temperature,relative_humidity_2m,wind_speed_10m,weather_code"
                     "&daily=temperature_2m_max,temperature_2m_min,weather_code&timezone=auto&forecast_days=2",
                     lat, lon);
    if (n < 0 || n >= (int)sizeof(params)) return "invalid_response";
    cJSON *root = NULL;
    error = get_json(job, FORECAST, params, body, &root);
    if (!error && !forecast(root, &job->result)) error = "invalid_response";
    cJSON_Delete(root);
    return error;
}

static void weather_worker(void *arg)
{
    weather_job_t *job = arg;
    char *body = heap_caps_malloc(BODY_LIMIT + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    job->error = body ? query(job, body) : "network";
    free(body);
    atomic_store(&job->done, true);
    release(job);
    vTaskDelete(NULL);
}

const char *qr_weather_query(const char *city, const char *default_city,
                             bool (*current)(void *), void *ctx, qr_weather_result_t *out)
{
    // Reserve two scheduler ticks for the waiting task to wake and return.
    int64_t deadline = esp_timer_get_time() + 5000000 - 2 * portTICK_PERIOD_MS * 1000;
    if (!out || !current || !current(ctx)) return "cancelled";
    char name[64];
    if ((city && strlen(city) > 48) || !qr_city_normalize(city ? city : "", name)) return "invalid_city";
    const char *source = "voice";
    if (!name[0]) {
        if (!qr_city_normalize(default_city ? default_city : "", name)) return "invalid_city";
        source = name[0] ? "default" : "ip";
    }
    if (atomic_flag_test_and_set(&busy)) return "busy";
    weather_job_t *job = heap_caps_calloc(1, sizeof(*job), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!job) {
        atomic_flag_clear(&busy);
        return "network";
    }
    atomic_init(&job->refs, 2);
    atomic_init(&job->done, false);
    atomic_init(&job->cancelled, false);
    job->deadline = deadline;
    job->result.source = source;
    strcpy(job->result.city, name);
    if (xTaskCreate(weather_worker, "qr_weather", 8192, job, 3, NULL) != pdPASS) {
        free(job);
        atomic_flag_clear(&busy);
        return "network";
    }
    const char *error;
    for (;;) {
        if (!current(ctx)) {
            error = "cancelled";
            break;
        }
        if (!remaining_ms(job)) {
            error = "timeout";
            break;
        }
        if (atomic_load(&job->done)) {
            error = job->error;
            if (!error) *out = job->result;
            break;
        }
        vTaskDelay(1);
    }
    atomic_store(&job->cancelled, true);
    release(job);
    return error;
}
#endif

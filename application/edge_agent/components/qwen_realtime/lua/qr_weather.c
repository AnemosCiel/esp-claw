// SPDX-License-Identifier: Apache-2.0
#include "qr_weather.h"

#include "qr_config.h"
#include "s31_json.h"
#include "mbedtls/platform_util.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum { BODY_LIMIT = 4096, HTTP_BLOCK = 1024, QUERY_CAP = 320 };
static atomic_flag busy = ATOMIC_FLAG_INIT;

// DNS, TLS and socket teardown can block beyond a transport timeout. A single
// worker owns the HTTP handles. It never retains the caller's stack, Lua VM,
// configuration or cancellation context. No second worker can queue behind it.
typedef struct {
    atomic_uint refs;
    atomic_bool done, cancelled;
    _Atomic(const char *) step;
    atomic_uint infocode;
    int64_t deadline;
    char key[64];
    const char *error;
    qr_weather_result_t result;
} weather_job_t;

static void release(weather_job_t *job)
{
    if (atomic_fetch_sub(&job->refs, 1) == 1) {
        mbedtls_platform_zeroize(job->key, sizeof(job->key));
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

static const cJSON *field(const cJSON *obj, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(obj, key);
}

static bool digits(const char *value, size_t length)
{
    return value && strlen(value) == length && strspn(value, "0123456789") == length;
}

// Supply host/path separately: the SDK's URL parser can log its input on failure.
static const char *get_json(weather_job_t *job, const char *step, const char *path,
                            const char *params, char *body, cJSON **root)
{
    atomic_store(&job->step, step);
    atomic_store(&job->infocode, 0);
    int left = remaining_ms(job);
    if (!left) return "timeout";
    char query[QUERY_CAP];
    int n = snprintf(query, sizeof(query), "%s%skey=%s", params, *params ? "&" : "", job->key);
    if (n < 0 || n >= (int)sizeof(query)) return "invalid_city";
    esp_http_client_config_t options = {
        .host = "restapi.amap.com", .path = path, .query = query,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .crt_bundle_attach = esp_crt_bundle_attach, .disable_auto_redirect = true,
        .timeout_ms = left, .buffer_size = HTTP_BLOCK, .buffer_size_tx = HTTP_BLOCK,
    };
    esp_http_client_handle_t http = esp_http_client_init(&options);
    mbedtls_platform_zeroize(query, sizeof(query));
    if (!http) return "network";
    size_t used = 0;
    const char *error = read_body(job, http, body, &used);
    esp_http_client_cleanup(http);
    if (!remaining_ms(job)) return "timeout";
    if (error) return error;
    *root = s31_json_parse(body, used, BODY_LIMIT, 8, 160);
    if (!cJSON_IsObject(*root)) return "invalid_response";
    const char *info = cJSON_GetStringValue(field(*root, "infocode"));
    if (digits(info, 5)) atomic_store(&job->infocode, (unsigned)strtoul(info, NULL, 10));
    const char *status = cJSON_GetStringValue(field(*root, "status"));
    if (!status) return "invalid_response";
    return !strcmp(status, "1") ? NULL : "amap_error";
}

static const struct { const char *name; char adcode[7]; } cities[] = {
    {"北京", "110000"}, {"上海", "310000"}, {"广州", "440100"}, {"深圳", "440300"},
    {"东莞", "441900"}, {"佛山", "440600"}, {"珠海", "440400"}, {"惠州", "441300"},
    {"中山", "442000"}, {"杭州", "330100"}, {"南京", "320100"}, {"苏州", "320500"},
    {"无锡", "320200"}, {"宁波", "330200"}, {"温州", "330300"}, {"成都", "510100"},
    {"重庆", "500000"}, {"武汉", "420100"}, {"西安", "610100"}, {"天津", "120000"},
    {"郑州", "410100"}, {"长沙", "430100"}, {"青岛", "370200"}, {"济南", "370100"},
    {"厦门", "350200"}, {"福州", "350100"}, {"合肥", "340100"}, {"沈阳", "210100"},
    {"大连", "210200"}, {"哈尔滨", "230100"}, {"长春", "220100"}, {"昆明", "530100"},
    {"贵阳", "520100"}, {"南宁", "450100"}, {"海口", "460100"}, {"兰州", "620100"},
    {"太原", "140100"}, {"石家庄", "130100"}, {"南昌", "360100"}, {"乌鲁木齐", "650100"},
    {"拉萨", "540100"}, {"呼和浩特", "150100"}, {"香港", "810000"}, {"澳门", "820000"},
    {"西宁", "630100"}, {"银川", "640100"},
};

static const cJSON *item(const cJSON *obj, const char *name, int index)
{
    const cJSON *array = field(obj, name);
    return cJSON_IsArray(array) ? cJSON_GetArrayItem(array, index) : NULL;
}

// The single weather worker owns independent IP and last-district caches.
static const char *resolve(weather_job_t *job, char *body, char adcode[7])
{
    static struct location {
        char input[64], city[64], adcode[7];
        int64_t until;
    } cache[2];
    char *city = job->result.city;
    bool ip = !city[0];
    size_t len = strlen(city);
    const size_t suffix = sizeof("市") - 1;
    if (len > suffix && !strcmp(city + len - suffix, "市")) len -= suffix;
    for (size_t i = 0; i < sizeof(cities) / sizeof(cities[0]); ++i) {
        if (strlen(cities[i].name) == len && !memcmp(cities[i].name, city, len)) {
            strcpy(adcode, cities[i].adcode);
            return NULL;
        }
    }
    struct location *last = &cache[ip];
    if (esp_timer_get_time() < last->until && !strcmp(city, last->input)) {
        strcpy(city, last->city);
        strcpy(adcode, last->adcode);
        return NULL;
    }
    cJSON *root = NULL;
    const char *error;
    if (ip) {
        error = get_json(job, "ip", "/v3/ip", "", body, &root);
    } else {
        static const char hex[] = "0123456789ABCDEF";
        char params[QUERY_CAP] = "keywords=";
        char *dst = params + strlen(params);
        // 63 UTF-8 bytes expand to at most 189 encoded bytes.
        for (const unsigned char *p = (const unsigned char *)city; *p; ++p) {
            *dst++ = '%';
            *dst++ = hex[*p >> 4];
            *dst++ = hex[*p & 15];
        }
        strcpy(dst, "&subdistrict=0");
        error = get_json(job, "district", "/v3/config/district", params, body, &root);
    }
    if (!error) {
        const cJSON *place = ip ? root : item(root, "districts", 0);
        const cJSON *code = field(place, "adcode"), *name = field(place, ip ? "city" : "name");
        char resolved[64];
        // Unknown IPs can return [] instead of either string.
        if (!cJSON_IsString(code) || !digits(code->valuestring, 6) || !cJSON_IsString(name) ||
            !qr_city_normalize(name->valuestring, resolved) || !resolved[0]) {
            error = ip ? "location_failed" : "city_not_found";
        } else {
            strcpy(last->input, city);
            strcpy(last->city, resolved);
            strcpy(last->adcode, code->valuestring);
            last->until = esp_timer_get_time() + 3600000000LL;
            strcpy(city, resolved);
            strcpy(adcode, last->adcode);
        }
    }
    cJSON_Delete(root);
    return error;
}

static bool text_field(const cJSON *obj, const char *key, char *dst, size_t cap)
{
    const char *s = cJSON_GetStringValue(field(obj, key));
    if (!s || !*s || strlen(s) >= cap) return false;
    strcpy(dst, s);
    return true;
}

static bool number(const cJSON *obj, const char *key, int min, int *dst)
{
    const char *s = cJSON_GetStringValue(field(obj, key));
    if (!s || !*s) return false;
    char *end;
    long value = strtol(s, &end, 10);
    if (*end || value < min || value > 100) return false;
    *dst = (int)value;
    return true;
}

static bool live(const cJSON *root, qr_weather_result_t *out)
{
    const cJSON *now = item(root, "lives", 0);
    return text_field(now, "weather", out->weather, sizeof(out->weather)) &&
           number(now, "temperature", -100, &out->temperature) &&
           number(now, "humidity", 0, &out->humidity) &&
           text_field(now, "winddirection", out->winddirection, sizeof(out->winddirection)) &&
           text_field(now, "windpower", out->windpower, sizeof(out->windpower));
}

static bool forecast(const cJSON *root, qr_weather_result_t *out)
{
    const cJSON *area = item(root, "forecasts", 0);
    for (int i = 0; i < 2; ++i) {
        const cJSON *cast = item(area, "casts", i);
        qr_weather_day_t *d = &out->days[i];
        if (!text_field(cast, "dayweather", d->dayweather, sizeof(d->dayweather)) ||
            !text_field(cast, "nightweather", d->nightweather, sizeof(d->nightweather)) ||
            !number(cast, "daytemp", -100, &d->daytemp) ||
            !number(cast, "nighttemp", -100, &d->nighttemp)) return false;
    }
    return true;
}

static const char *query(weather_job_t *job, char *body)
{
    char adcode[7];
    const char *error = resolve(job, body, adcode);
    if (error) return error;
    for (int i = 0; i < 2; ++i) {
        const char *ext = i ? "all" : "base";
        char params[40];
        snprintf(params, sizeof(params), "city=%s&extensions=%s", adcode, ext);
        cJSON *root = NULL;
        error = get_json(job, ext, "/v3/weather/weatherInfo", params, body, &root);
        if (!error && !(i ? forecast(root, &job->result) : live(root, &job->result))) {
            error = "invalid_response";
        }
        cJSON_Delete(root);
        if (error) return error;
    }
    return NULL;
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

static const char *failure(const weather_job_t *job, const char *error, int64_t start)
{
    ESP_LOGW("qr_weather", "step=%s err=%s infocode=%u elapsed_ms=%u",
             job ? atomic_load(&job->step) : "setup", error, job ? atomic_load(&job->infocode) : 0,
             (unsigned)((esp_timer_get_time() - start) / 1000));
    return error;
}

const char *qr_weather_query(const char *city, const char *default_city, const char *amap_key,
                             bool (*current)(void *), void *ctx, qr_weather_result_t *out)
{
    // Reserve two scheduler ticks for the waiting task to wake and return.
    int64_t start = esp_timer_get_time();
    int64_t deadline = start + 6000000 - 2 * portTICK_PERIOD_MS * 1000;
    if (!out || !current || !current(ctx)) return failure(NULL, "cancelled", start);
    if (!amap_key || !amap_key[0]) return failure(NULL, "missing_key", start);
    char name[64];
    if ((city && strlen(city) > 48) || !qr_city_normalize(city ? city : "", name)) return failure(NULL, "invalid_city", start);
    const char *source = "voice";
    if (!name[0]) {
        if (!qr_city_normalize(default_city ? default_city : "", name)) return failure(NULL, "invalid_city", start);
        source = name[0] ? "default" : "ip";
    }
    if (atomic_flag_test_and_set(&busy)) return failure(NULL, "busy", start);
    weather_job_t *job = heap_caps_calloc(1, sizeof(*job), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!job) {
        atomic_flag_clear(&busy);
        return failure(NULL, "network", start);
    }
    atomic_init(&job->refs, 2);
    atomic_init(&job->step, "setup");
    atomic_init(&job->infocode, 0);
    atomic_init(&job->done, false);
    atomic_init(&job->cancelled, false);
    job->deadline = deadline;
    strcpy(job->key, amap_key);
    job->result.source = source;
    strcpy(job->result.city, name);
    if (xTaskCreate(weather_worker, "qr_weather", 8192, job, 3, NULL) != pdPASS) {
        mbedtls_platform_zeroize(job->key, sizeof(job->key));
        free(job);
        atomic_flag_clear(&busy);
        return failure(NULL, "network", start);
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
    if (error) failure(job, error, start);
    release(job);
    return error;
}

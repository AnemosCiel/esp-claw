// SPDX-License-Identifier: Apache-2.0
#include "weather_host.h"
#include "qr_weather.h"
#include <stdio.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "weather4:%d: %s\n", __LINE__, #expr); exit(1); \
} ++checks; } while (0)

static const char geo[] = "{\"results\":[{\"name\":\"北京\",\"latitude\":39.9,\"longitude\":116.4}]}";
static const char ip[] = "{\"success\":true,\"city\":\"Beijing\",\"latitude\":39.9,\"longitude\":116.4}";
static const char forecast[] =
    "{\"current\":{\"temperature_2m\":-2.5,\"apparent_temperature\":-5.3,\"relative_humidity_2m\":60,"
    "\"wind_speed_10m\":15.6,\"weather_code\":61},"
    "\"daily\":{\"temperature_2m_max\":[3.2,5.6],\"temperature_2m_min\":[-10,-7],\"weather_code\":[2,71]}}";
static struct reply {
    const char *payload;
    char url[384];
    int64_t open_us;
    int status, budget;
    size_t offset;
    bool chunked, incomplete, failed, prefetched, trailer, drained;
} replies[2];
static int64_t clock_us, cancel_at, query_deadline;
static int requests, closed;
static bool defer_worker, fail_task, fail_body, fail_job;
static void (*pending)(void *);
static void *pending_arg;

static void reset(void)
{
    CHECK(!pending && closed == requests);
    replies[0] = (struct reply){ .payload = geo, .status = 200 };
    replies[1] = (struct reply){ .payload = forecast, .status = 200, .chunked = true };
    requests = closed = 0;
    clock_us = 0;
    cancel_at = INT64_MAX;
    defer_worker = fail_task = fail_body = fail_job = false;
}

int esp_crt_bundle_attach(void *cfg) { (void)cfg; return ESP_OK; }
int64_t esp_timer_get_time(void) { return clock_us; }
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *opts)
{
    CHECK(requests < 2 && opts->disable_auto_redirect && opts->transport_type == HTTP_TRANSPORT_OVER_SSL);
    CHECK(opts->crt_bundle_attach == esp_crt_bundle_attach && opts->host && opts->path && opts->query);
    CHECK(opts->timeout_ms > 0 && opts->timeout_ms <= (query_deadline - clock_us) / 1000);
    struct reply *r = &replies[requests++];
    int n = snprintf(r->url, sizeof(r->url), "https://%s%s?%s", opts->host, opts->path, opts->query);
    CHECK(n > 0 && n < (int)sizeof(r->url) && n + 100 < opts->buffer_size_tx);
    r->budget = opts->timeout_ms;
    return r;
}

int esp_http_client_open(struct reply *r, int len)
{
    CHECK(!len);
    clock_us += r->open_us;
    return r->failed ? -1 : ESP_OK;
}

void esp_http_client_set_timeout_ms(struct reply *r, int ms)
{
    if (ms <= 0 || ms > r->budget || ms > (query_deadline - clock_us) / 1000) abort();
}

int64_t esp_http_client_fetch_headers(struct reply *r)
{
    return r->chunked ? 0 : (int64_t)strlen(r->payload);
}

int esp_http_client_get_status_code(struct reply *r) { return r->status; }
int esp_http_client_read(struct reply *r, char *buf, int len)
{
    size_t n = strlen(r->payload) - r->offset;
    if (!n && !r->incomplete && !r->trailer) abort(); // No extra read after message completion.
    if (!n) r->drained = true;
    if (!r->prefetched && n > 17) n = 17; // Split both JSON tokens and UTF-8 sequences.
    if (n > (size_t)len) n = (size_t)len;
    memcpy(buf, r->payload + r->offset, n);
    r->offset += n;
    return (int)n;
}

bool esp_http_client_is_complete_data_received(struct reply *r)
{
    return !r->incomplete && (!r->trailer || r->drained) && (r->prefetched || r->offset == strlen(r->payload));
}

void esp_http_client_cleanup(struct reply *r) { (void)r; ++closed; }
void *heap_caps_malloc(size_t n, unsigned flags)
{
    CHECK((flags & MALLOC_CAP_SPIRAM) && n == 4097);
    return fail_body ? NULL : malloc(n);
}

void *heap_caps_calloc(size_t n, size_t size, unsigned flags)
{
    CHECK(flags & MALLOC_CAP_INTERNAL);
    return fail_job ? NULL : calloc(n, size);
}

int xTaskCreate(void (*entry)(void *), const char *name, unsigned stack, void *arg,
                unsigned priority, void *handle)
{
    (void)name;
    (void)stack;
    (void)priority;
    (void)handle;
    if (fail_task) return 0;
    if (defer_worker) {
        CHECK(!pending);
        pending = entry;
        pending_arg = arg;
    } else {
        entry(arg);
    }
    return pdPASS;
}

void vTaskDelay(unsigned ticks) { clock_us += ticks * 1000; }
void vTaskDelete(void *task) { (void)task; }
static bool current(void *ctx) { return clock_us < *(int64_t *)ctx; }
static qr_weather_result_t result;

static void expect(const char *city, const char *configured, const char *error)
{
    memset(&result, 0, sizeof(result));
    strcpy(result.city, "unchanged");
    query_deadline = clock_us + 5000000;
    const char *code = qr_weather_query(city, configured, current, &cancel_at, &result);
    CHECK(error ? code && !strcmp(error, code) : !code);
    if (error) CHECK(!strcmp(result.city, "unchanged"));
}

static void routing(void)
{
    reset();
    expect(" 北京 ", "other", NULL);
    CHECK(!strcmp(replies[0].url, "https://geocoding-api.open-meteo.com/v1/search?"
                  "name=%E5%8C%97%E4%BA%AC&count=1&language=zh&format=json"));
    CHECK(!strcmp(replies[1].url, "https://api.open-meteo.com/v1/forecast?latitude=39.90000&longitude=116.40000"
                  "&current=temperature_2m,apparent_temperature,relative_humidity_2m,wind_speed_10m,weather_code"
                  "&daily=temperature_2m_max,temperature_2m_min,weather_code&timezone=auto&forecast_days=2"));
    CHECK(!strcmp(result.city, "北京") && !strcmp(result.source, "voice"));
    CHECK(result.temperature == -3 && result.apparent == -5 && result.humidity == 60);
    CHECK(result.wind == 16 && result.code == 61);
    CHECK(result.days[0].high == 3 && result.days[0].low == -10 && result.days[0].code == 2);
    CHECK(result.days[1].high == 6 && result.days[1].low == -7 && result.days[1].code == 71);
    reset();
    expect("", "New York", NULL);
    CHECK(!strcmp(result.source, "default") && strstr(replies[0].url, "name=%4E%65%77%20%59%6F%72%6B&"));
    reset();
    replies[0].payload = ip;
    expect(NULL, NULL, NULL);
    CHECK(!strcmp(replies[0].url, "https://ipwho.is/?fields=success,city,latitude,longitude"));
    CHECK(!strcmp(result.city, "Beijing") && !strcmp(result.source, "ip"));
    reset();
    char long_city[65];
    memset(long_city, 'x', 64);
    long_city[64] = 0;
    expect("", long_city, "invalid_city");
    long_city[63] = 0;
    expect(long_city, "", "invalid_city");
    expect("", long_city, NULL);
    reset();
    long_city[48] = 0;
    expect(long_city, "", NULL);
    reset();
    expect("http://evil.example", "safe", "invalid_city");
    expect("x&latitude=0", "", "invalid_city");
    expect("", "x\r\nHost:evil", "invalid_city");
    expect("x%00", "", "invalid_city");
    expect("\xff", "", "invalid_city");
    CHECK(!requests);
}

static void responses(void)
{
    // Both a Content-Length body and the final chunk can arrive with headers.
    reset();
    replies[0].prefetched = replies[1].prefetched = true;
    expect("x", "", NULL);
    CHECK(replies[0].offset == strlen(geo) && replies[1].offset == strlen(forecast));
    reset();
    replies[1].trailer = true;
    expect("x", "", NULL);
    CHECK(replies[1].drained);
    reset();
    replies[0].payload = "{\"results\":[{\"name\":\"  南极  \",\"latitude\":-90,\"longitude\":-180,"
                         "\"admin1\":\"ignored\",\"country\":\"ignored\"}],\"generationtime_ms\":0.01}";
    replies[1].payload =
        "{\"latitude\":-90,\"longitude\":-180,\"generationtime_ms\":0.125,\"utc_offset_seconds\":0,"
        "\"timezone\":\"GMT\",\"timezone_abbreviation\":\"GMT\",\"elevation\":2000,"
        "\"current_units\":{\"time\":\"iso8601\",\"interval\":\"seconds\",\"temperature_2m\":\"°C\","
        "\"apparent_temperature\":\"°C\",\"relative_humidity_2m\":\"%\",\"wind_speed_10m\":\"km/h\","
        "\"weather_code\":\"wmo code\"},\"current\":{\"time\":\"2026-12-24T12:00\",\"interval\":900,"
        "\"temperature_2m\":-100,\"apparent_temperature\":-150,\"relative_humidity_2m\":100,"
        "\"wind_speed_10m\":500,\"weather_code\":99},\"daily_units\":{\"time\":\"iso8601\","
        "\"temperature_2m_min\":\"°C\",\"temperature_2m_max\":\"°C\",\"weather_code\":\"wmo code\"},"
        "\"daily\":{\"time\":[\"2026-12-24\",\"2026-12-25\"],\"temperature_2m_max\":[-50,100],"
        "\"temperature_2m_min\":[-100,0],\"weather_code\":[0,99]}}";
    expect("x", "", NULL);
    CHECK(!strcmp(result.city, "南极") && result.temperature == -100 && result.code == 99);
    CHECK(strstr(replies[1].url, "latitude=-90.00000&longitude=-180.00000&"));
    CHECK(result.days[0].code == 0 && result.days[1].high == 100);
    reset();
    replies[0].payload = "{\"results\":[]}";
    expect("a", "", "city_not_found");
    CHECK(requests == 1);
    reset();
    replies[0].payload = "{\"generationtime_ms\":0.12}";
    expect("a", "", "city_not_found");
    reset();
    replies[0].payload = "{\"success\":false,\"message\":\"private string\"}";
    expect("", "", "location_failed");
    reset();
    replies[0].payload = "{\"success\":true,\"city\":\"bad\\nname\",\"latitude\":0,\"longitude\":0}";
    expect("", "", "location_failed");
    reset();
    replies[0].payload = "{\"results\":[{\"name\":\"x\",\"latitude\":0,\"longitude\":181}]}";
    expect("x", "", "invalid_response");
    CHECK(requests == 1);
    reset();
    replies[0].payload = "{\"results\":[{\"name\":\"x\\u0000y\",\"latitude\":0,\"longitude\":0}]}";
    expect("x", "", "invalid_response");
    reset();
    replies[0].payload = "{\"results\":[{\"name\":\"x\",\"latitude\":1e309,\"longitude\":0}]}";
    expect("x", "", "invalid_response");
    reset();
    replies[0].payload = "{\"results\":[{\"name\":\"https://evil\",\"latitude\":0,\"longitude\":0}]}";
    expect("x", "", "invalid_response");
    reset();
    replies[0].payload = "{\"results\":[],\"results\":[]}";
    expect("x", "", "invalid_response");
    reset();
    replies[0].status = 302;
    expect("x", "", "network");
    CHECK(requests == 1 && replies[0].offset == 0);
    reset();
    replies[1].status = 307;
    expect("x", "", "network");
    CHECK(requests == 2 && replies[1].offset == 0);
    reset();
    replies[1].failed = true;
    expect("x", "", "network");
    reset();
    replies[1].incomplete = true;
    expect("x", "", "network");
    reset();
    char data[4098];
    memset(data, ' ', sizeof(data));
    memcpy(data, forecast, strlen(forecast));
    data[4097] = 0;
    replies[0].payload = data;
    expect("x", "", "too_large");
    CHECK(replies[0].offset == 0);
    reset();
    replies[1].payload = data;
    expect("x", "", "too_large");
    CHECK(replies[1].offset == 4097);
    reset();
    data[4096] = 0;
    replies[1].payload = data;
    expect("x", "", NULL);
    const char *invalid[] = {"60", "61", "3.2", "-10", "71"};
    const char *values[] = {"-1", "-1", "1e9", "999", "[]"};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        reset();
        strcpy(data, forecast);
        memcpy(strstr(data, invalid[i]), values[i], strlen(values[i]));
        replies[1].payload = data;
        expect("x", "", "invalid_response");
    }
}

static void deadlines(void)
{
    reset();
    replies[0].open_us = 3000000;
    replies[1].open_us = 2000000;
    expect("x", "", "timeout");
    CHECK(requests == 2 && replies[1].budget <= 2000);
    reset();
    replies[0].open_us = 5000000;
    expect("x", "", "timeout");
    CHECK(requests == 1);
    reset();
    cancel_at = 0;
    expect("x", "", "cancelled");
    CHECK(!requests);
    // A stalled DNS/TLS worker is allowed to finish late, never to use the
    // old caller or start the next request. The single-flight gate then reopens.
    for (int i = 0; i < 2; ++i) {
        reset();
        defer_worker = true;
        if (i) cancel_at = 12000;
        expect("x", "", i ? "cancelled" : "timeout");
        CHECK(pending && clock_us <= (i ? 13000 : 5000000));
        cancel_at = INT64_MAX;
        expect("other", "", "busy");
        pending(pending_arg);
        pending = NULL;
        CHECK(!requests && !strcmp(result.city, "unchanged"));
        defer_worker = false;
        expect("other", "", NULL);
    }
    reset();
    fail_job = true;
    expect("x", "", "network");
    reset();
    fail_task = true;
    expect("x", "", "network");
    reset();
    fail_body = true;
    expect("x", "", "network");
    reset();
    expect("x", "", NULL);
    CHECK(closed == 2);
}

int main(void)
{
    routing();
    responses();
    deadlines();
    printf("weather4: %u/%u checks PASS\n", checks, checks);
    return 0;
}

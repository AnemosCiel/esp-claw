// SPDX-License-Identifier: Apache-2.0
#include "qr_modules.h"

#include <stdlib.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lua.h"
#include "lauxlib.h"
#include "mbedtls/platform_util.h"
#include "qr_config.h"
#include "qr_lua.h"
#include "qr_weather.h"

enum { LIMIT = 8192, MAX_MS = 6000 };

// No pointers into the VM or voice job cross the task boundary. A DNS or TLS
// call can outlive cancellation; the last owner releases the request.
typedef struct {
    atomic_uint refs;
    atomic_bool done, cancelled;
    int64_t start, deadline;
    const char *error;
    bool weather;
    union {
        struct {
            char city[49], default_city[64], key[64];
            qr_weather_result_t forecast;
        };
        struct {
            esp_http_client_method_t method;
            char *url, *headers, *body;
            int status;
            size_t length, used;
            char response[LIMIT + 1];
        };
    };
    char bytes[];
} request_t;

static void release(request_t *r)
{
    if (atomic_fetch_sub(&r->refs, 1) == 1) {
        if (r->weather) mbedtls_platform_zeroize(r->key, sizeof(r->key));
        free(r);
    }
}

static int detach(lua_State *L)
{
    request_t **owner = lua_touserdata(L, 1);
    if (*owner) {
        atomic_store(&(*owner)->cancelled, true);
        release(*owner);
        *owner = NULL;
    }
    return 0;
}

static int remaining(request_t *r)
{
    int64_t left = r->deadline - esp_timer_get_time();
    return left > 0 && !atomic_load(&r->cancelled) ? left / 1000 : 0;
}

static const char *transfer(request_t *r, esp_http_client_handle_t http)
{
    for (char *key = r->headers; *key;) {
        char *value = key + strlen(key) + 1;
        if (esp_http_client_set_header(http, key, value) != ESP_OK) return "invalid_header";
        key = value + strlen(value) + 1;
    }
    if (!remaining(r)) return "timeout";
    if (esp_http_client_open(http, r->length) != ESP_OK) return "network";
    size_t sent = 0;
    while (sent < r->length) {
        int ms = remaining(r);
        if (!ms) return "timeout";
        esp_http_client_set_timeout_ms(http, ms);
        int n = esp_http_client_write(http, r->body + sent, r->length - sent);
        if (n <= 0) return "network";
        sent += n;
    }
    int ms = remaining(r);
    if (!ms) return "timeout";
    esp_http_client_set_timeout_ms(http, ms);
    int64_t len = esp_http_client_fetch_headers(http);
    if (len < 0) return "network";
    if (len > LIMIT) return "too_large";
    r->status = esp_http_client_get_status_code(http);
    for (;;) {
        ms = remaining(r);
        if (!ms) return "timeout";
        esp_http_client_set_timeout_ms(http, ms);
        size_t cap = sizeof(r->response) - r->used;
        int n = esp_http_client_read(http, r->response + r->used, cap > 1024 ? 1024 : (int)cap);
        if (n < 0) return "network";
        r->used += n;
        if (r->used > LIMIT) return "too_large";
        if (esp_http_client_is_complete_data_received(http) || (!n && !len))
            return len && r->used != (size_t)len ? "network" : NULL;
        if (!n) return "network";
    }
}

static void worker(void *arg)
{
    request_t *r = arg;
    if (r->weather) {
        r->error = qr_weather_query(r->city, r->default_city, r->key, r->deadline,
                                    &r->cancelled, &r->forecast);
    } else {
        esp_http_client_config_t cfg = {
            .url = r->url, .method = r->method, .timeout_ms = remaining(r),
            .disable_auto_redirect = true, .crt_bundle_attach = esp_crt_bundle_attach,
            .buffer_size = 1024, .buffer_size_tx = 1024,
        };
        esp_http_client_handle_t http = cfg.timeout_ms ? esp_http_client_init(&cfg) : NULL;
        r->error = http ? transfer(r, http) : "network";
        if (http) esp_http_client_cleanup(http);
    }
    atomic_store(&r->done, true);
    release(r);
    vTaskDelete(NULL);
}

static void put_integer(lua_State *L, const char *key, int n)
{
    lua_pushinteger(L, n);
    lua_setfield(L, -2, key);
}

static void put_string(lua_State *L, const char *key, const char *value)
{
    lua_pushstring(L, value);
    lua_setfield(L, -2, key);
}

static int forecast(lua_State *L, const qr_weather_result_t *w)
{
    lua_createtable(L, 0, 9);
    put_string(L, "city", w->city);
    put_string(L, "source", w->source);
    put_string(L, "weather", w->weather);
    put_integer(L, "temperature", w->temperature);
    put_integer(L, "humidity", w->humidity);
    put_string(L, "winddirection", w->winddirection);
    put_string(L, "windpower", w->windpower);
    for (int i = 0; i < 2; ++i) {
        lua_createtable(L, 0, 4);
        put_string(L, "dayweather", w->days[i].dayweather);
        put_string(L, "nightweather", w->days[i].nightweather);
        put_integer(L, "daytemp", w->days[i].daytemp);
        put_integer(L, "nighttemp", w->days[i].nighttemp);
        lua_setfield(L, -2, i ? "tomorrow" : "today");
    }
    return 1;
}

static int failure(lua_State *L, const char *error)
{
    lua_pushnil(L);
    lua_pushstring(L, error);
    return 2;
}

static int wait_response(lua_State *L, int status, lua_KContext token)
{
    (void)status;
    request_t **owner = (request_t **)token;
    request_t *r = *owner;
    claw_lua_context_t *ctx = claw_lua_context(L);
    // Fleet suspends only its current coroutine. Voice checks cancellation
    // every tick without monopolizing the audio workers.
    while (!atomic_load(&r->done) && remaining(r) && claw_lua_current(ctx)) {
        if (ctx->mode == CLAW_FLEET) return lua_yieldk(L, 0, token, wait_response);
        vTaskDelay(1);
    }
    ctx->network_us += esp_timer_get_time() - r->start;
    int n;
    if (!claw_lua_current(ctx)) n = failure(L, "cancelled");
    else if (!remaining(r) || !atomic_load(&r->done)) n = failure(L, "timeout");
    else if (r->error) n = failure(L, r->error);
    else if (r->weather) n = forecast(L, &r->forecast);
    else {
        lua_createtable(L, 0, 2);
        put_integer(L, "status", r->status);
        lua_pushlstring(L, r->response, r->used);
        lua_setfield(L, -2, "body");
        n = 1;
    }
    atomic_store(&r->cancelled, true);
    *owner = NULL;
    release(r);
    return n;
}

static request_t **allocate(lua_State *L, size_t extra)
{
    request_t **owner = lua_newuserdatauv(L, sizeof(*owner), 0);
    *owner = NULL;
    if (luaL_newmetatable(L, "claw.request")) {
        lua_pushcfunction(L, detach);
        lua_setfield(L, -2, "__gc");
    }
    lua_setmetatable(L, -2);
    *owner = heap_caps_calloc(1, sizeof(request_t) + extra, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!*owner) luaL_error(L, "memory");
    atomic_init(&(*owner)->refs, 1);
    atomic_init(&(*owner)->cancelled, false);
    atomic_init(&(*owner)->done, false);
    return owner;
}

static int submit(lua_State *L, request_t **owner, int timeout)
{
    request_t *r = *owner;
    claw_lua_context_t *ctx = claw_lua_context(L);
    r->start = esp_timer_get_time();
    r->deadline = r->start + timeout * 1000;
    if (ctx->deadline_us && ctx->deadline_us < r->deadline) r->deadline = ctx->deadline_us;
    if (!claw_lua_current(ctx)) return failure(L, "cancelled");
    atomic_fetch_add(&r->refs, 1);
    if (xTaskCreate(worker, "lua_net", 8192, r, 3, NULL) != pdPASS) {
        release(r);
        release(r);
        *owner = NULL;
        return failure(L, "network");
    }
    return wait_response(L, LUA_OK, (lua_KContext)owner);
}

static int weather(lua_State *L)
{
    size_t n;
    const char *city = luaL_optlstring(L, 1, "", &n);
    if (n > 48 || !s31_utf8(city, n)) return failure(L, "invalid_city");
    const qr_lua_input_t *in = qr_lua_input(L);
    request_t **owner = allocate(L, 0);
    request_t *r = *owner;
    r->weather = true;
    strcpy(r->city, city);
    if (in && in->access) {
        strcpy(r->default_city, in->access->default_city);
        strcpy(r->key, in->access->amap_key);
    } else {
        qr_config_t cfg;
        if (qr_config_load(&cfg) == ESP_OK) {
            strcpy(r->default_city, cfg.default_city);
            strcpy(r->key, cfg.amap_key);
        }
        mbedtls_platform_zeroize(&cfg, sizeof(cfg));
    }
    return submit(L, owner, MAX_MS);
}

// Copy header pairs as a double-NUL-terminated sequence.
static bool headers(lua_State *L, int index, char *out, size_t *used)
{
    *used = 0;
    if (lua_isnil(L, index)) return true;
    if (!lua_istable(L, index)) return false;
    lua_pushnil(L);
    while (lua_next(L, index)) {
        for (int i = -2; i <= -1; ++i) {
            if (lua_type(L, i) != LUA_TSTRING) return false;
            size_t n;
            const char *s = lua_tolstring(L, i, &n);
            if (strlen(s) != n || strpbrk(s, "\r\n") || (i == -2 && (!n || strpbrk(s, " \t:"))))
                return false;
            if (out) memcpy(out + *used, s, n + 1);
            *used += n + 1;
        }
        lua_pop(L, 1);
    }
    return true;
}

static int http_request(lua_State *L)
{
    static const char *const names[] = {"GET", "POST", "PUT", "DELETE", NULL};
    static const esp_http_client_method_t methods[] = {
        HTTP_METHOD_GET, HTTP_METHOD_POST, HTTP_METHOD_PUT, HTTP_METHOD_DELETE,
    };
    size_t method_len;
    const char *name = lua_tolstring(L, 1, &method_len);
    unsigned method = 0;
    while (names[method] && (!name || method_len != strlen(names[method]) ||
                             memcmp(name, names[method], method_len))) ++method;
    if (!names[method]) return failure(L, "invalid_method");
    size_t url_len, body_len = 0, header_len;
    const char *url = luaL_checklstring(L, 2, &url_len);
    if (url_len != strlen(url) || strpbrk(url, " \r\n\t") ||
        (strncmp(url, "http://", 7) && strncmp(url, "https://", 8))) return failure(L, "invalid_url");
    const char *body = "";
    lua_Integer timeout = MAX_MS;
    if (lua_isnoneornil(L, 3)) lua_pushnil(L);
    else {
        luaL_checktype(L, 3, LUA_TTABLE);
        lua_getfield(L, 3, "timeout_ms");
        timeout = luaL_optinteger(L, -1, MAX_MS);
        if (timeout < 1) return failure(L, "invalid_timeout");
        if (timeout > MAX_MS) timeout = MAX_MS;
        lua_getfield(L, 3, "body");
        body = luaL_optlstring(L, -1, "", &body_len);
        lua_getfield(L, 3, "headers");
    }
    int index = lua_gettop(L);
    if (!headers(L, index, NULL, &header_len)) return failure(L, "invalid_header");
    request_t **owner = allocate(L, url_len + header_len + body_len + 2);
    request_t *r = *owner;
    r->method = methods[method];
    r->url = r->bytes;
    r->headers = r->url + url_len + 1;
    r->body = r->headers + header_len + 1;
    r->length = body_len;
    strcpy(r->url, url);
    memcpy(r->body, body, body_len);
    if (!headers(L, index, r->headers, &header_len)) return failure(L, "invalid_header");
    return submit(L, owner, timeout);
}

int qr_open_net(lua_State *L)
{
    static const luaL_Reg f[] = {{"weather", weather}, {"http", http_request}, {NULL, NULL}};
    luaL_newlib(L, f);
    return 1;
}

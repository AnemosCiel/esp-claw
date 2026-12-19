// SPDX-License-Identifier: Apache-2.0
#include "w1_lua.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "lua.h"
#include "lauxlib.h"
#include "w1_log.h"

_Static_assert(LUA_VERSION_RELEASE_NUM == 50501 && LUA_32BITS == 1, "check Lua baseline");
_Static_assert(sizeof(lua_Integer) == 4, "Lua integer ABI");
_Static_assert(sizeof(lua_Number) == 4, "Lua float ABI");

enum {
    SOURCE_MAX = 12 * 1024, VM_MAX = 128 * 1024, ADMIT_MAX = 96 * 1024,
    ADMIT_US = 25000, READ_SIZE = 256, VM_COUNT = 5,
};

typedef struct {
    size_t used, peak, limit;
    bool quota_hit, alloc_error;
} usage_t;

// Track requested live bytes, matching qr_lua.c. Lua supplies a type tag in
// osize on first allocation. Failed reallocations retain the old allocation.
static void *allocate(void *ud, void *ptr, size_t old, size_t size)
{
    usage_t *u = ud;
    size_t base = u->used - (ptr ? old : 0);
    if (!size) {
        heap_caps_free(ptr);
        u->used = base;
        return NULL;
    }
    if (base > u->limit || size > u->limit - base) {
        u->quota_hit = true;
        return NULL;
    }
    void *p = heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
        u->used = base + size;
        if (u->peak < u->used) {
            u->peak = u->used;
        }
    } else {
        u->alloc_error = true;
    }
    return p;
}

typedef struct {
    const char *source;
    size_t size, pos;
    int64_t deadline;
    bool late;
    int status;
} input_t;

static const char *read_source(lua_State *L, void *ud, size_t *size)
{
    (void)L;
    input_t *in = ud;
    size_t left = in->size - in->pos;
    if (!left || esp_timer_get_time() >= in->deadline) {
        in->late |= left != 0; // EOF can make a truncated but valid prefix compile.
        *size = 0;
        return NULL;
    }
    const char *chunk = in->source + in->pos;
    *size = left < READ_SIZE ? left : READ_SIZE;
    in->pos += *size;
    return chunk;
}

static int inert(lua_State *L)
{
    (void)L;
    return 0;
}

// Protected setup, same global names and argument shape as qr_lua.c. No
// standard libraries, no real hardware bindings, no call to the loaded chunk.
static int dry_load(lua_State *L)
{
    input_t *in = lua_touserdata(L, 1);
    static const luaL_Reg methods[] = {
        {"light", inert}, {"uptime_s", inert}, {"internal_free_kib", inert},
        {"psram_free_kib", inert}, {"local_time", inert}, {NULL, NULL},
    };
    luaL_newlib(L, methods);
    lua_setglobal(L, "device");
    lua_register(L, "tostring", inert);
    lua_createtable(L, 0, 4);
    for (unsigned i = 0; i < 4; ++i) {
        char key[65], value[192];
        memset(key, 'a' + i, sizeof(key) - 1);
        key[sizeof(key) - 1] = '\0';
        memset(value, 'A' + i, sizeof(value));
        lua_pushlstring(L, value, sizeof(value));
        lua_setfield(L, -2, key);
    }
    lua_setglobal(L, "args");
    in->status = lua_load(L, read_source, in, "=skill", "t");
    return 0;
}

enum kind { COMMENT, COMPUTE, GLOBALS, OVER };

static size_t fixture(char *source, enum kind kind)
{
    static const char init[] = "local x=1\n";
    static const char step[] = "x=(x*3+7)%10007\n";
    static const char table[] = "local t={";
    static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_";
    static const char tail[] = "return 'ok'\n--";
    size_t n = 0;
    if (kind == COMPUTE) {
        memcpy(source, init, sizeof(init) - 1);
        n = sizeof(init) - 1;
        while (n + sizeof(step) - 1 + sizeof(tail) - 1 <= SOURCE_MAX) {
            memcpy(source + n, step, sizeof(step) - 1);
            n += sizeof(step) - 1;
        }
    } else if (kind == GLOBALS) {
        // 3,000 different identifiers. The lexer and constant cache grow even
        // though the executed result would only be a short literal.
        memcpy(source, table, sizeof(table) - 1);
        n = sizeof(table) - 1;
        const unsigned radix = sizeof(letters) - 1;
        for (unsigned i = 0; i < 3000; ++i) {
            source[n++] = 'G';
            source[n++] = letters[i / radix];
            source[n++] = letters[i % radix];
            source[n++] = ',';
        }
        source[n++] = '}';
        source[n++] = '\n';
    }
    memcpy(source + n, tail, sizeof(tail) - 1);
    n += sizeof(tail) - 1;
    size_t size = SOURCE_MAX + (kind == OVER);
    memset(source + n, 'x', size - n);
    return size;
}

static bool measure(char *source, enum kind kind)
{
    static const char *const names[] = {"comment", "compute", "globals", "over"};
    size_t len = fixture(source, kind);
    usage_t u = {.limit = VM_MAX};
    int64_t t0 = esp_timer_get_time();
    unsigned us = 0;
    const char *result = "entry_too_large";
    bool ok = kind == OVER;
    if (len <= SOURCE_MAX) {
        input_t in = {.source = source, .size = len, .deadline = t0 + ADMIT_US, .status = LUA_ERRRUN};
        lua_State *L = lua_newstate(allocate, &u, 1);
        bool created = L != NULL;
        int status = LUA_ERRMEM;
        if (L) {
            lua_pushcfunction(L, dry_load);
            lua_pushlightuserdata(L, &in);
            status = lua_pcall(L, 1, 0, 0);
            if (status == LUA_OK) {
                status = in.status;
            }
            lua_close(L);
        }
        us = (unsigned)(esp_timer_get_time() - t0);
        bool late = in.late || us > ADMIT_US;
        if (!created || u.alloc_error || u.used || u.peak > VM_MAX) {
            result = "allocator_failure";
        } else if (u.quota_hit || u.peak > ADMIT_MAX) {
            result = "compile_memory";
            ok = kind == GLOBALS && (status == LUA_ERRMEM || status == LUA_OK);
        } else if (late) {
            result = "compile_timeout";
            ok = kind == GLOBALS || kind == COMPUTE;
        } else if (status != LUA_OK || in.pos != len) {
            result = "compile_error";
        } else {
            result = "accept";
            ok = kind == COMMENT || kind == COMPUTE;
        }
    }
    w1_log("W1 LUA case=%s bytes=%u peak=%u us=%u result=%s quota=%u live=%u ok=%u",
           names[kind], (unsigned)len, (unsigned)u.peak, us, result,
           (unsigned)u.quota_hit, (unsigned)u.used, (unsigned)ok);
    return ok;
}

esp_err_t w1_lua_run(void)
{
    w1_log("W1 LUA abi=" LUA_VERSION_MAJOR "." LUA_VERSION_MINOR "." LUA_VERSION_RELEASE
           " int=%u num=%u", (unsigned)sizeof(lua_Integer), (unsigned)sizeof(lua_Number));
    char *source = heap_caps_malloc(SOURCE_MAX + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!source) {
        return ESP_ERR_NO_MEM;
    }
    bool ok = true;
    for (enum kind i = COMMENT; i <= OVER; ++i) {
        ok &= measure(source, i);
    }
    heap_caps_free(source);
    return ok ? ESP_OK : ESP_FAIL;
}

static void yield_hook(lua_State *L, lua_Debug *ar)
{
    (void)ar;
    lua_yield(L, 0);
}

static int new_coroutine(lua_State *L)
{
    lua_newthread(L);
    return 1;
}

static bool park(lua_State *L)
{
    static const char body[] = "local n=0; for i=1,1000 do n=n+i end; return n";
    lua_pushcfunction(L, new_coroutine);
    if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        return false;
    }
    lua_State *co = lua_tothread(L, -1); // anchored until the parent VM closes
    if (!co || luaL_loadbufferx(co, body, sizeof(body) - 1, "=park", "t") != LUA_OK) {
        return false;
    }
    lua_sethook(co, yield_hook, LUA_MASKCOUNT, 100);
    int results = 0;
    return lua_resume(co, NULL, 0, &results) == LUA_YIELD && !results;
}

static void no_output(void *arg)
{
    (void)arg;
}

esp_err_t w1_kill_fixture(void)
{
    lua_State *vm[VM_COUNT] = {0};
    usage_t usage[VM_COUNT] = {0};
    esp_timer_handle_t timers[VM_COUNT] = {0};
    const esp_timer_create_args_t info = {.callback = no_output, .name = "w1_kill"};
    QueueHandle_t queue = xQueueCreate(VM_COUNT, sizeof(unsigned));
    if (!queue) {
        return ESP_ERR_NO_MEM;
    }
    bool ok = true;
    for (unsigned i = 0; i < VM_COUNT; ++i) {
        usage[i].limit = i < 4 ? VM_MAX / 2 : VM_MAX;
        vm[i] = lua_newstate(allocate, &usage[i], i + 1);
        if (!vm[i] || !park(vm[i]) || esp_timer_create(&info, &timers[i]) != ESP_OK ||
            esp_timer_start_once(timers[i], 60000000) != ESP_OK ||
            xQueueSend(queue, &i, 0) != pdPASS) {
            ok = false;
            break;
        }
    }
    int64_t ready = esp_timer_get_time(), received = -1;
    if (ok && uxQueueMessagesWaiting(queue) == VM_COUNT) {
        w1_log("W1 KILL_READY");
        received = w1_wait_kill();
    }
    ok &= received >= ready;
    unsigned active = 0, closed = 0;
    for (unsigned i = 0; i < VM_COUNT; ++i) {
        if (timers[i]) {
            ok &= esp_timer_is_active(timers[i]);
            ok &= esp_timer_stop_blocking(timers[i], pdMS_TO_TICKS(10)) == ESP_OK;
            active += esp_timer_is_active(timers[i]);
            ok &= esp_timer_delete(timers[i]) == ESP_OK;
        }
    }
    ok &= xQueueReset(queue) == pdPASS;
    unsigned queued = uxQueueMessagesWaiting(queue);
    vQueueDelete(queue);
    for (unsigned i = 0; i < VM_COUNT; ++i) {
        if (vm[i]) {
            lua_close(vm[i]);
            closed += usage[i].used == 0;
        }
    }
    int64_t elapsed = received < 0 ? -1 : esp_timer_get_time() - received;
    ok &= elapsed >= 0 && elapsed <= 200000 && !queued && !active && closed == VM_COUNT;
    w1_log("W1 KILL board_us=%lld closed=%u queued=%u timers=%u ok=%u",
           (long long)elapsed, closed, queued, active, (unsigned)ok);
    return ok ? ESP_OK : ESP_FAIL;
}

// SPDX-License-Identifier: Apache-2.0
#if !defined(ESP_PLATFORM) && !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "qr_lua.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "lua.h"
#include "lauxlib.h"
#include "engine_caps.h"
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_TEST)
#include "engine.h"
#include "engine_arena.h"
#endif
#ifdef ENGINE_HOST_TEST
#include "engine_internal.h"
#endif
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_timer.h"
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

_Static_assert(LUA_32BITS == 1 && sizeof(lua_Integer) == 4 && sizeof(lua_Number) == 4,
               "Lua ABI requires LUA_32BITS");
enum {
    MAX_SOURCE = 12 * 1024, MAX_ARGS = 4, MAX_NAME = 64, MAX_TEXT = 192,
    HEAP_LIMIT = 128 * 1024, HOOK_STEP = 100, INSTRUCTIONS = 50000, TIME_US = 100000
};

typedef struct {
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_TEST)
    engine_arena_t arena;
#endif
    const char *source;
    size_t length, count, offset;
    uint32_t epoch;
    const qr_lua_arg_t *args;
    bool allow_light;
    int64_t deadline;
    unsigned remaining;
    size_t used;
    const char *error;
    qr_lua_result_t result;
} run_t;

static int64_t now_us(void)
{
#ifdef ENGINE_HOST_TEST
    return (int64_t)e_now_us();
#elif defined(ESP_PLATFORM)
    return esp_timer_get_time();
#elif defined(_WIN32)
    return (int64_t)GetTickCount64() * 1000;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
#endif
}

static void *allocate(void *ud, void *ptr, size_t old, size_t size)
{
    run_t *r = ud;
    // For new objects Lua passes a type tag in place of the old size.
    size_t base = r->used - (ptr ? old : 0);
    if (!size) {
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_TEST)
        engine_arena_free(&r->arena, ptr);
#else
        free(ptr);
#endif
        r->used = base;
        return NULL;
    }
    if (size > HEAP_LIMIT - base) return NULL;
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_TEST)
    void *p = engine_arena_resize(&r->arena, ptr, size);
#else
    void *p = realloc(ptr, size);
#endif
    if (p) {
        r->used = base + size;
        if (r->used > r->result.peak_bytes) r->result.peak_bytes = r->used;
    }
    return p;
}

static run_t *context(lua_State *L)
{
    void *ud;
    lua_getallocf(L, &ud);
    return ud;
}

static int fail(lua_State *L, const char *reason)
{
    context(L)->error = reason;
    lua_pushnil(L);
    return lua_error(L);
}

static bool cancelled(const run_t *r)
{
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_TEST)
    return !engine_epoch_valid(r->epoch);
#else
    (void)r;
    return false;
#endif
}

static const char *read_source(lua_State *L, void *ud, size_t *size)
{
    (void)L;
    run_t *r = ud;
    *size = 0;
#ifdef ENGINE_HOST_TEST
    E_PROBE(E_VOICE_CHUNK);
#endif
    if (cancelled(r)) r->error = "cancelled";
    else if (now_us() >= r->deadline) r->error = "budget";
    if (r->error || r->offset == r->length) return NULL;
    size_t remaining = r->length - r->offset;
    *size = remaining > 256 ? 256 : remaining;
    const char *chunk = r->source + r->offset;
    r->offset += *size;
    return chunk;
}

static void budget(lua_State *L, lua_Debug *ar)
{
    (void)ar;
    run_t *r = context(L);
#ifdef ENGINE_HOST_TEST
    E_PROBE(E_VOICE_HOOK);
#endif
    if (cancelled(r)) {
        fail(L, "cancelled");
        return;
    }
    if (r->remaining <= HOOK_STEP || now_us() >= r->deadline) {
        fail(L, "budget");
        return;
    }
    r->remaining -= HOOK_STEP;
}

static int light(lua_State *L)
{
    run_t *r = context(L);
    if (!r->allow_light || r->result.set_light) return fail(L, "light_denied");
    if (lua_gettop(L) != 3) return fail(L, "invalid_rgb");
    uint8_t rgb[3];
    for (int i = 0; i < 3; ++i) {
        if (!lua_isinteger(L, i + 1)) return fail(L, "invalid_rgb");
        lua_Integer v = lua_tointeger(L, i + 1);
        if (v < 0 || v > 255) return fail(L, "invalid_rgb");
        rgb[i] = (uint8_t)v;
    }
    r->result.red = rgb[0];
    r->result.green = rgb[1];
    r->result.blue = rgb[2];
    r->result.set_light = true;
    return 0;
}

static int uptime(lua_State *L)
{
    lua_pushinteger(L, (lua_Integer)(now_us() / 1000000));
    return 1;
}

static int internal_free(lua_State *L)
{
#ifdef ESP_PLATFORM
    lua_pushinteger(L, heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
#else
    lua_pushinteger(L, 0);
#endif
    return 1;
}

static int psram_free(lua_State *L)
{
#ifdef ESP_PLATFORM
    lua_pushinteger(L, heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) / 1024);
#else
    lua_pushinteger(L, 0);
#endif
    return 1;
}

static int local_time(lua_State *L)
{
    time_t t = time(NULL);
    lua_pushnil(L);
    if (t < 1704067200) return 1; // Same clock-validity threshold as qr_net.
    t += 8 * 3600;
    struct tm tm;
#ifdef _WIN32
    if (gmtime_s(&tm, &t)) return 1;
#else
    if (!gmtime_r(&t, &tm)) return 1;
#endif
    char text[20];
    if (strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &tm) != 19) return 1;
    lua_pushstring(L, text);
    return 1;
}

// Do not expose luaL_tolstring's pointer formatting for functions or tables.
static int scalar_string(lua_State *L)
{
    lua_settop(L, 1);
    switch (lua_type(L, 1)) {
    case LUA_TBOOLEAN: lua_pushstring(L, lua_toboolean(L, 1) ? "true" : "false"); break;
    case LUA_TNIL: lua_pushliteral(L, "nil"); break;
    case LUA_TSTRING: case LUA_TNUMBER: (void)lua_tostring(L, 1); break;
    default: return fail(L, "invalid_scalar");
    }
    return 1;
}

static int deny_light(lua_State *L)
{
    return fail(L, "light_denied");
}

static int execute(lua_State *L)
{
    run_t *r = context(L);
    static const engine_capability_t caps[] = {
        {ENGINE_VOICE, ENGINE_PURE, NULL, "tostring", scalar_string, NULL},
        {ENGINE_VOICE, ENGINE_LIGHT, "device", "light", light, deny_light},
        {ENGINE_VOICE, ENGINE_DIAGNOSTICS, "device", "uptime_s", uptime, NULL},
        {ENGINE_VOICE, ENGINE_DIAGNOSTICS, "device", "internal_free_kib", internal_free, NULL},
        {ENGINE_VOICE, ENGINE_DIAGNOSTICS, "device", "psram_free_kib", psram_free, NULL},
        {ENGINE_VOICE, ENGINE_DIAGNOSTICS, "device", "local_time", local_time, NULL},
    };
    unsigned grants = ENGINE_DIAGNOSTICS | (r->allow_light ? ENGINE_LIGHT : 0);
    engine_bind_caps(L, ENGINE_VOICE, grants, caps, sizeof(caps) / sizeof(caps[0]));
    lua_createtable(L, 0, (int)r->count);
    for (size_t i = 0; i < r->count; ++i) {
        const qr_lua_arg_t *a = &r->args[i];
        switch (a->type) {
        case QR_LUA_INT: lua_pushinteger(L, a->number); break;
        case QR_LUA_STRING: lua_pushstring(L, a->text); break;
        case QR_LUA_BOOL: lua_pushboolean(L, a->number != 0); break;
        default: return fail(L, "invalid_args");
        }
        lua_setfield(L, -2, a->name);
    }
    lua_setglobal(L, "args");
    int status = lua_load(L, read_source, r, "=skill", "t");
    if (r->error) return fail(L, r->error);
    if (status != LUA_OK) return fail(L, status == LUA_ERRMEM ? "memory" : "syntax");
    if (cancelled(r)) return fail(L, "cancelled");
    if (now_us() >= r->deadline) return fail(L, "budget");
    lua_sethook(L, budget, LUA_MASKCOUNT, HOOK_STEP);
    lua_call(L, 0, LUA_MULTRET);
    if (lua_gettop(L) != 1 || lua_type(L, 1) != LUA_TSTRING) return fail(L, "invalid_result");
    return 1;
}

// Strict UTF-8 scalar values, single line, no C0/C1 controls or blank replies.
static bool valid_text(const char *s, size_t n)
{
    if (n > MAX_TEXT) return false;
    bool content = false;
    const unsigned char *p = (const unsigned char *)s;
    for (size_t i = 0; i < n;) {
        unsigned c = p[i++];
        if (c >= 0x80) {
            if (c < 0xc2 || c > 0xf4) return false;
            unsigned tail = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
            if (n - i < tail) return false;
            c &= 0x3f >> tail;
            for (unsigned j = 0; j < tail; ++j) {
                if ((p[i] & 0xc0) != 0x80) return false;
                c = (c << 6) | (p[i++] & 0x3f);
            }
            if ((tail == 2 && c < 0x800) || (tail == 3 && c < 0x10000) ||
                (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff) return false;
        }
        if (c < 32 || (c >= 127 && c <= 159) || c == 0x2028 || c == 0x2029) return false;
        if (c != 32 && c != 0xa0 && c != 0x3000) content = true;
    }
    return content;
}

static void run_vm(run_t *r)
{
    if (now_us() >= r->deadline) {
        r->error = "budget";
        return;
    }
    lua_State *L = lua_newstate(allocate, r, (unsigned)now_us());
    if (!L) {
        r->error = "memory";
        return;
    }
    // A zero-upvalue C function requires no allocation. All subsequent setup,
    // parsing and script execution run inside the same protected call.
    lua_pushcfunction(L, execute);
    int status = lua_pcall(L, 0, 1, 0);
    if (status == LUA_OK) {
        size_t n;
        const char *s = lua_tolstring(L, -1, &n);
        if (valid_text(s, n)) memcpy(r->result.text, s, n);
        else r->error = "invalid_result";
    } else if (!r->error) {
        r->error = status == LUA_ERRMEM ? "memory" : "runtime";
    }
    lua_close(L);
    if (cancelled(r)) r->error = "cancelled";
    else if (now_us() >= r->deadline) r->error = "budget";
}

const char *qr_lua_run(const char *source, size_t length, const qr_lua_arg_t *args,
                       size_t count, bool allow_light, qr_lua_result_t *out)
{
    if (!out) return "invalid_args";
    *out = (qr_lua_result_t){0};
    if (!source || !length || length > MAX_SOURCE || memchr(source, 0, length)) return "invalid_source";
    if (count > MAX_ARGS || (count && !args)) return "invalid_args";
    for (size_t i = 0; i < count; ++i) {
        const qr_lua_arg_t *a = &args[i];
        if (!a->name || !*a->name || strlen(a->name) > MAX_NAME ||
            (a->type != QR_LUA_INT && a->type != QR_LUA_BOOL && a->type != QR_LUA_STRING) ||
            (a->type == QR_LUA_STRING && (!a->text || strlen(a->text) > MAX_TEXT))) return "invalid_args";
        for (size_t j = 0; j < i; ++j) {
            if (!strcmp(a->name, args[j].name)) return "invalid_args";
        }
    }
    run_t run = {
        .source = source, .length = length, .count = count, .args = args, .allow_light = allow_light,
        .deadline = now_us() + TIME_US, .remaining = INSTRUCTIONS
    };
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_TEST)
    // Engine owns the permanent 32 KiB voice stack. Never execute on WS RX,
    // on another worker, or using a new epoch after a delayed job was killed.
    run.epoch = engine_voice_epoch();
    if (cancelled(&run)) return "cancelled";
    if (!engine_arena_open(&run.arena, HEAP_LIMIT)) return "memory";
#endif
    run_vm(&run);
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_TEST)
    engine_arena_close(&run.arena);
#endif
    const char *error = run.error;
    if (!error) *out = run.result;
    else out->peak_bytes = run.result.peak_bytes;
    return error;
}

// SPDX-License-Identifier: Apache-2.0
#if !defined(ESP_PLATFORM) && !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "qr_lua.h"
#include "qr_weather.h"
#include "qr_timer.h"
#include "qr_wake_guard.h"
#define QR_TRUSTED_SKILLS 1

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>
#include "qr_time.h"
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
    const skill_view_t *view;
#if QR_TRUSTED_SKILLS
    const qr_skill_access_t *access;
    bool queried;
#endif
    enum { LIB_UNLOADED, LIB_LOADING, LIB_LOADED } modules[SKILL_MAX_LIBS];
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
    if (r->view && !skill_view_live(r->view)) return true;
#if QR_TRUSTED_SKILLS
    if (r->access && !r->access->current(r->access->ctx)) return true;
#endif
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_TEST)
    return !engine_epoch_valid(r->epoch);
#else
    (void)r;
    return false;
#endif
}

static const char *interrupted(const run_t *r)
{
    if (cancelled(r)) return "cancelled";
    return now_us() >= r->deadline ? "budget" : NULL;
}

static const char *read_source(lua_State *L, void *ud, size_t *size)
{
    (void)L;
    run_t *r = ud;
    *size = 0;
#ifdef ENGINE_HOST_TEST
    E_PROBE(E_VOICE_CHUNK);
#endif
    if (!r->error) r->error = interrupted(r);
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
    const char *stop = interrupted(r);
    if (stop) return fail(L, stop);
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

static atomic_bool clock_synced;

void qr_time_mark_synced(void)
{
    atomic_store(&clock_synced, true);
}

static int local_time(lua_State *L)
{
    lua_pushnil(L);
    // A retained RTC value alone cannot confirm synchronization this boot.
    if (!atomic_load(&clock_synced)) return 1;
    time_t t = time(NULL);
    if (t < 1704067200) return 1; // Same clock-validity threshold as qr_net.
    struct tm tm;
#ifdef _WIN32
    if (localtime_s(&tm, &t)) return 1;
#else
    if (!localtime_r(&t, &tm)) return 1;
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

#if QR_TRUSTED_SKILLS
static int deny_weather(lua_State *L)
{
    return fail(L, "weather_denied");
}

static bool weather_current(void *ctx)
{
    return !cancelled(ctx);
}

static void put_integer(lua_State *L, const char *key, int n)
{
    lua_pushinteger(L, n);
    lua_setfield(L, -2, key);
}

static int deny_wake_guard(lua_State *L)
{
    return fail(L, "wake_guard_denied");
}

static int wake_guard(lua_State *L)
{
    run_t *r = context(L);
    const char *stop = interrupted(r);
    if (stop) return fail(L, stop);
    if (lua_gettop(L) > 2 || lua_type(L, 1) != LUA_TSTRING) return fail(L, "invalid_args");
    size_t n;
    const char *mode = lua_tolstring(L, 1, &n);
    bool strict = n == 6 && !memcmp(mode, "strict", 6);
    if (!strict && (n != 6 || memcmp(mode, "normal", 6))) return fail(L, "invalid_args");
    lua_Integer minutes = 60;
    if (strict && !lua_isnoneornil(L, 2)) {
        if (!lua_isinteger(L, 2)) return fail(L, "invalid_args");
        minutes = lua_tointeger(L, 2);
    }
    r->result.set_guard = true;
    r->result.guard_minutes = qr_guard_minutes(strict, minutes);
    lua_createtable(L, 0, 4);
    lua_pushvalue(L, 1);
    lua_setfield(L, -2, "mode");
    lua_pushboolean(L, strict);
    lua_setfield(L, -2, "active");
    put_integer(L, "minutes_remaining", r->result.guard_minutes);
    lua_pushboolean(L, strict);
    lua_setfield(L, -2, "requires_double_wake");
    return 1;
}

static void put_string(lua_State *L, const char *key, const char *value)
{
    lua_pushstring(L, value);
    lua_setfield(L, -2, key);
}

static int weather(lua_State *L)
{
    run_t *r = context(L);
    const char *stop = interrupted(r);
    if (stop) return fail(L, stop);
    if (!r->access || r->queried) return deny_weather(L);
    if (lua_gettop(L) != 1 || lua_type(L, 1) != LUA_TSTRING) return fail(L, "invalid_city");
    size_t length;
    const char *city = lua_tolstring(L, 1, &length);
    if (length > 48 || memchr(city, 0, length)) return fail(L, "invalid_city");
    r->queried = true;
    qr_weather_result_t w;
    // Suspend only the script's wall clock while the bounded network call
    // owns the wait. The instruction budget and original epoch never reset.
    int64_t start = now_us();
    const char *error = qr_weather_query(city, r->access->default_city, r->access->amap_key,
                                         weather_current, r, &w);
    r->deadline += now_us() - start;
    if (cancelled(r)) return fail(L, "cancelled");
    if (error) {
        lua_pushnil(L);
        lua_pushstring(L, error);
        return 2;
    }
    lua_createtable(L, 0, 9);
    put_string(L, "city", w.city);
    put_string(L, "source", w.source);
    put_string(L, "weather", w.weather);
    put_integer(L, "temperature", w.temperature);
    put_integer(L, "humidity", w.humidity);
    put_string(L, "winddirection", w.winddirection);
    put_string(L, "windpower", w.windpower);
    for (int i = 0; i < 2; ++i) {
        lua_createtable(L, 0, 4);
        put_string(L, "dayweather", w.days[i].dayweather);
        put_string(L, "nightweather", w.days[i].nightweather);
        put_integer(L, "daytemp", w.days[i].daytemp);
        put_integer(L, "nighttemp", w.days[i].nighttemp);
        lua_setfield(L, -2, i ? "tomorrow" : "today");
    }
    return 1;
}
#endif

// lua_load finishes consuming the entire reader before any Lua code runs.
// Nested requires can reuse its cursor, but never reset the VM's hook or clock.
static void call_source(lua_State *L, const char *source, size_t size, int results)
{
    run_t *r = context(L);
    r->source = source;
    r->length = size;
    r->offset = 0;
    int status = lua_load(L, read_source, r, "=skill", "t");
    if (r->error) fail(L, r->error);
    if (status != LUA_OK) fail(L, status == LUA_ERRMEM ? "memory" : "syntax");
    const char *stop = interrupted(r);
    if (stop) fail(L, stop);
    lua_call(L, 0, results);
    stop = interrupted(r);
    if (stop) fail(L, stop);
}

static int require_library(lua_State *L)
{
    run_t *r = context(L);
    const char *stop = interrupted(r);
    if (stop) return fail(L, stop);
    if (lua_gettop(L) != 1 || lua_type(L, 1) != LUA_TSTRING) return fail(L, "lib_denied");
    size_t len;
    const char *name = lua_tolstring(L, 1, &len);
    const skill_manifest_t *m = r->view->manifest;
    for (unsigned i = 0; i < m->lib_count; ++i) {
        if (strlen(m->libs[i]) != len || memcmp(m->libs[i], name, len)) continue;
        // The private registry key is stable for the lifetime of this VM.
        // Do not use truthiness as the cache flag: false is a valid export.
        if (r->modules[i] == LIB_LOADING) return fail(L, "lib_cycle");
        if (r->modules[i] == LIB_LOADED) {
            lua_rawgetp(L, LUA_REGISTRYINDEX, &r->modules[i]);
            return 1;
        }
        r->modules[i] = LIB_LOADING;
        call_source(L, r->view->libraries[i], r->view->library_sizes[i], 1);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_pushboolean(L, 1);
        }
        lua_pushvalue(L, -1);
        lua_rawsetp(L, LUA_REGISTRYINDEX, &r->modules[i]);
        r->modules[i] = LIB_LOADED;
        return 1;
    }
    return fail(L, "lib_denied");
}

static bool valid_text(const char *s, size_t n, size_t limit);

static int timer_set(lua_State *L)
{
    size_t len;
    const char *label = luaL_optlstring(L, 2, "", &len);
    if (len && !valid_text(label, len, QR_TIMER_LABEL_BYTES)) return fail(L, "invalid_label");
    const char *stop = interrupted(context(L));
    if (stop) return fail(L, stop);
    int id = qr_timer_set(luaL_checkinteger(L, 1), label);
    if (id < 0) return fail(L, "timer_failed");
    if (id) lua_pushinteger(L, id);
    else lua_pushnil(L);
    return 1;
}

static int timer_list(lua_State *L)
{
    qr_timer_info_t items[QR_TIMER_COUNT];
    int count = qr_timer_list(items);
    lua_createtable(L, count, 0);
    for (int i = 0; i < count; ++i) {
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, items[i].id);
        lua_setfield(L, -2, "id");
        lua_pushinteger(L, items[i].seconds);
        lua_setfield(L, -2, "seconds");
        lua_pushstring(L, items[i].label);
        lua_setfield(L, -2, "label");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int timer_cancel(lua_State *L)
{
    const char *stop = interrupted(context(L));
    if (stop) return fail(L, stop);
    lua_pushinteger(L, qr_timer_cancel(luaL_checkinteger(L, 1)));
    return 1;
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
#if QR_TRUSTED_SKILLS
        {ENGINE_VOICE, ENGINE_WEATHER, "device", "weather", weather, deny_weather},
        {ENGINE_VOICE, ENGINE_WAKE_GUARD, "device", "wake_guard", wake_guard, deny_wake_guard},
#endif
    };
    unsigned grants = ENGINE_DIAGNOSTICS | (r->allow_light ? ENGINE_LIGHT : 0);
#if QR_TRUSTED_SKILLS
    if (r->access && r->view->manifest->allow_weather) grants |= ENGINE_WEATHER;
    if (r->view && r->view->manifest->allow_wake_guard) grants |= ENGINE_WAKE_GUARD;
#endif
    engine_bind_caps(L, ENGINE_VOICE, grants, caps, sizeof(caps) / sizeof(caps[0]));
    if (r->access && r->view->manifest->allow_timer) {
        static const engine_capability_t timers[] = {
            {ENGINE_VOICE, ENGINE_PURE, "timer", "set", timer_set, NULL},
            {ENGINE_VOICE, ENGINE_PURE, "timer", "list", timer_list, NULL},
            {ENGINE_VOICE, ENGINE_PURE, "timer", "cancel", timer_cancel, NULL},
        };
        engine_bind_caps(L, ENGINE_VOICE, grants, timers, sizeof(timers) / sizeof(timers[0]));
    }
    if (r->view) {
        static const engine_capability_t loader = {
            ENGINE_VOICE, ENGINE_PURE, NULL, "require", require_library, NULL
        };
        engine_bind_caps(L, ENGINE_VOICE, grants, &loader, 1);
    }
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
    lua_sethook(L, budget, LUA_MASKCOUNT, HOOK_STEP);
    call_source(L, r->source, r->length, LUA_MULTRET);
    if (lua_gettop(L) != 1 || lua_type(L, 1) != LUA_TSTRING) return fail(L, "invalid_result");
    return 1;
}

// Strict UTF-8 scalar values, single line, no C0/C1 controls or blank replies.
static bool valid_text(const char *s, size_t n, size_t limit)
{
    if (n > limit) return false;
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
        size_t limit = MAX_TEXT;
#if QR_TRUSTED_SKILLS
        if (r->access) limit = sizeof(r->result.text) - 1;
#endif
        if (valid_text(s, n, limit)) memcpy(r->result.text, s, n);
        else r->error = "invalid_result";
    } else if (!r->error) {
        r->error = status == LUA_ERRMEM ? "memory" : "runtime";
    }
    lua_close(L);
}

static const char *prepare_bundle(run_t *r)
{
    const skill_view_t *v = r->view;
    const skill_manifest_t *m = v->manifest;
    if (!m || m->lib_count > SKILL_MAX_LIBS) return "invalid_source";
#if QR_TRUSTED_SKILLS
    if (m->allow_wake_guard && (m->lib_count || memcmp(m->name, "wake_guard", sizeof("wake_guard"))))
        return "wake_guard_denied";
#endif
    if (m->allow_light && (m->lib_count || memcmp(m->name, "light_scene", sizeof("light_scene")))) {
        return "light_denied";
    }
    size_t total = v->size;
    if (total > MAX_SOURCE) return "invalid_source";
    for (unsigned i = 0; i < m->lib_count; ++i) {
        const char *name = m->libs[i];
        if (!memchr(name, 0, sizeof(m->libs[i])) || *name < 'a' || *name > 'z' ||
            name[strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789_")]) return "invalid_source";
        for (unsigned j = 0; j < i; ++j) {
            if (!strcmp(name, m->libs[j])) return "invalid_source";
        }
        const size_t n = v->library_sizes[i];
        if (!v->libraries[i] || !n || n > MAX_SOURCE - total ||
            memchr(v->libraries[i], 0, n)) return "invalid_source";
        total += n;
    }
    r->source = v->source;
    r->length = v->size;
    r->allow_light = m->allow_light;
    return NULL;
}

static const char *run_skill(run_t *r, const qr_lua_arg_t *args, size_t count, qr_lua_result_t *out)
{
    if (!out) return "invalid_args";
    *out = (qr_lua_result_t){0};
    r->deadline = now_us() + TIME_US;
    r->remaining = INSTRUCTIONS;
    r->args = args;
    r->count = count;
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_TEST)
    // Never adopt a new epoch after a delayed voice job was killed.
    r->epoch = engine_voice_epoch();
#endif
    if (cancelled(r)) return "cancelled";
    if (r->view) {
        const char *error = prepare_bundle(r);
        if (error) return error;
    }
    if (!r->source || !r->length || r->length > MAX_SOURCE ||
        memchr(r->source, 0, r->length)) return "invalid_source";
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
    const char *error = interrupted(r);
    if (error) return error;
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_TEST)
    if (!engine_arena_open(&r->arena, HEAP_LIMIT)) return "memory";
#endif
    run_vm(r);
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_TEST)
    engine_arena_close(&r->arena);
#endif
    error = interrupted(r);
    if (!error) error = r->error;
    if (!error) *out = r->result;
    else out->peak_bytes = r->result.peak_bytes;
    return error;
}

const char *qr_lua_run(const char *source, size_t length, const qr_lua_arg_t *args,
                       size_t count, bool allow_light, qr_lua_result_t *out)
{
    run_t r = { .source = source, .length = length, .allow_light = allow_light };
    return run_skill(&r, args, count, out);
}

const char *qr_lua_run_bundle(const skill_view_t *view, const qr_lua_arg_t *args,
                              size_t count, qr_lua_result_t *out)
{
    run_t r = { .view = view };
    return run_skill(&r, args, count, out);
}
#if QR_TRUSTED_SKILLS
const char *qr_lua_run_trusted(const skill_view_t *view, const qr_lua_arg_t *args,
                               size_t count, const qr_skill_access_t *access, qr_lua_result_t *out)
{
    if (!access || !access->current || !view || !view->manifest ||
        view->manifest->lib_count) return "skill_denied";
    const skill_manifest_t *m = view->manifest;
    if (!(m->allow_weather && !strcmp(m->name, "local_weather")) &&
        !(m->allow_timer && !strcmp(m->name, "timer_alarm"))) return "skill_denied";
    run_t r = { .view = view, .access = access };
    return run_skill(&r, args, count, out);
}
#endif

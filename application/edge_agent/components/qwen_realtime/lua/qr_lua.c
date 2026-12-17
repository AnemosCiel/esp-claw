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
#ifdef ESP_PLATFORM
#include <stdatomic.h>
#include "esp_timer.h"
#include "qr_worker.h"
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

_Static_assert(sizeof(lua_Integer) == 4, "Lua ABI requires LUA_32BITS");
enum {
    MAX_SOURCE = 4096, MAX_ARGS = 4, MAX_NAME = 64, MAX_TEXT = 192,
    HEAP_LIMIT = 128 * 1024, HOOK_STEP = 100, INSTRUCTIONS = 50000, TIME_US = 100000
};

typedef struct {
    const char *source;
    size_t length, count;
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
#ifdef ESP_PLATFORM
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
        free(ptr);
        r->used = base;
        return NULL;
    }
    if (size > HEAP_LIMIT - base) return NULL;
#ifdef ESP_PLATFORM
    void *p = heap_caps_realloc(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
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

static void budget(lua_State *L, lua_Debug *ar)
{
    (void)ar;
    run_t *r = context(L);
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

static int execute(lua_State *L)
{
    run_t *r = context(L);
    static const luaL_Reg methods[] = {
        {"light", light}, {"uptime_s", uptime}, {"internal_free_kib", internal_free},
        {"psram_free_kib", psram_free}, {"local_time", local_time}, {NULL, NULL}
    };
    luaL_newlib(L, methods);
    lua_setglobal(L, "device");
    lua_register(L, "tostring", scalar_string);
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
    int status = luaL_loadbufferx(L, r->source, r->length, "=skill", "t");
    if (status != LUA_OK) return fail(L, status == LUA_ERRMEM ? "memory" : "syntax");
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
    if (now_us() >= r->deadline) r->error = "budget";
}

#ifdef ESP_PLATFORM
// Own every input until teardown. A late worker can only modify this job,
// never the RX stack. At most one parked task can await the next call.
typedef struct {
    run_t run;
    qr_lua_arg_t args[MAX_ARGS];
    char names[MAX_ARGS][MAX_NAME + 1], texts[MAX_ARGS][MAX_TEXT + 1];
    atomic_bool done;
    char source[];
} job_t;

static void worker(void *arg)
{
    job_t *job = arg;
    run_vm(&job->run);
    atomic_store(&job->done, true);
    for (;;) vTaskSuspend(NULL);
}

static bool parked(job_t *job, TaskHandle_t task)
{
    return atomic_load(&job->done) && eTaskGetState(task) == eSuspended;
}

static const char *dispatch(run_t *run)
{
    static job_t *job;
    static TaskHandle_t task;
    if (job) {
        if (!parked(job, task)) return "busy";
        qr_worker_delete(task);
        free(job);
    }
    job = heap_caps_calloc(1, sizeof(*job) + run->length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!job) return "memory";
    atomic_init(&job->done, false);
    job->run = *run;
    memcpy(job->source, run->source, run->length);
    job->run.source = job->source;
    job->run.args = job->args;
    for (size_t i = 0; i < run->count; ++i) {
        const qr_lua_arg_t *a = &run->args[i];
        job->args[i] = (qr_lua_arg_t){
            .name = strcpy(job->names[i], a->name), .type = a->type, .number = a->number
        };
        if (a->type == QR_LUA_STRING) job->args[i].text = strcpy(job->texts[i], a->text);
    }
    if (!qr_worker_start(worker, "qr_lua", 32768, job, 4, &task)) {
        free(job);
        job = NULL;
        return "memory";
    }
    // Bound caller latency even if the scheduler delays teardown. Never kill
    // a running VM or delete a WithCaps task still running on another core.
    while (!parked(job, task)) {
        if (now_us() >= run->deadline + 50000) return "budget";
        vTaskDelay(1);
    }
    run->result = job->run.result;
    const char *error = job->run.error;
    qr_worker_delete(task);
    free(job);
    job = NULL;
    return error;
}
#endif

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
#ifdef ESP_PLATFORM
    static atomic_flag busy = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&busy)) return "busy";
    const char *error = dispatch(&run);
    atomic_flag_clear(&busy);
#else
    run_vm(&run);
    const char *error = run.error;
#endif
    if (!error) *out = run.result;
    else out->peak_bytes = run.result.peak_bytes;
    return error;
}

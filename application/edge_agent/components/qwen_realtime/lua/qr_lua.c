// SPDX-License-Identifier: Apache-2.0
#include "qr_lua.h"

#include <stdlib.h>
#include <string.h>
#include "engine.h"
#include "engine_arena.h"
#include "esp_timer.h"
#include "lua.h"
#include "luac_store.h"
#include "lauxlib.h"

enum { HEAP = 128 * 1024, STEP = 100, INSTRUCTIONS = 50000,
       SCRIPT_US = 300000, STORAGE_US = 3000000, NET_US = 6500000 };

typedef struct {
    engine_arena_t arena;
    const qr_lua_input_t *input;
    qr_lua_result_t *result;
    claw_lua_context_t api;
    int64_t start;
    unsigned steps;
    size_t used;
    const char *error;
} run_t;

static void *allocate(void *ctx, void *ptr, size_t old, size_t size)
{
    run_t *run = ctx;
    size_t base = run->used - (ptr ? old : 0);
    if (!size) {
        engine_arena_free(&run->arena, ptr);
        run->used = base;
        return NULL;
    }
    if (size > HEAP - base) return NULL;
    void *p = engine_arena_resize(&run->arena, ptr, size);
    if (p) {
        run->used = base + size;
        if (run->used > run->result->peak_bytes) run->result->peak_bytes = run->used;
    }
    return p;
}

const qr_lua_input_t *qr_lua_input(lua_State *L)
{
    claw_lua_context_t *api = claw_lua_context(L);
    return api->mode == CLAW_VOICE ? ((run_t *)api->ctx)->input : NULL;
}

static const char *library(void *ctx, const char *name, size_t *length)
{
    return skill_snapshot_library(((run_t *)ctx)->input->snapshot, name, length);
}

static void capture(void *ctx, const char *line)
{
    qr_lua_result_t *out = ((run_t *)ctx)->result;
    if (out->log_count < sizeof(out->logs) / sizeof(out->logs[0]))
        strlcpy(out->logs[out->log_count++], line, sizeof(out->logs[0]));
}

static bool current(void *ctx)
{
    const qr_lua_input_t *in = ((run_t *)ctx)->input;
    return (!in->view || skill_view_live(in->view)) &&
           (!in->access || in->access->current(in->access->ctx));
}

static const char *interrupted(run_t *r)
{
    int64_t now = esp_timer_get_time();
    // Blocking I/O counts against the wall deadline, not the Lua CPU budget.
    if (r->steps >= INSTRUCTIONS || now >= r->api.deadline_us ||
        now - r->start - r->api.io_us >= SCRIPT_US) return "budget";
    return claw_lua_current(&r->api) ? NULL : "cancelled";
}

static void budget(lua_State *L, lua_Debug *ar)
{
    (void)ar;
    run_t *r = claw_lua_context(L)->ctx;
    r->steps += STEP;
    r->error = interrupted(r);
    // Suspend at the owner boundary. A nested pcall cannot consume a yield.
    if (r->error) {
        if (lua_isyieldable(L)) lua_yield(L, 0);
        else luaL_error(L, "%s", r->error);
    }
}

static int prepare(lua_State *L)
{
    void *ctx;
    lua_getallocf(L, &ctx);
    run_t *r = ctx;
    const qr_lua_input_t *in = r->input;
    claw_lua_bind(L, &r->api);
    if (in->args) claw_lua_push_json(L, in->args);
    else lua_newtable(L);
    lua_setglobal(L, "args");
    int status = luac_load_chunk(L, in->kind, in->name, in->source, in->size);
    if (status != LUA_OK) {
        r->error = status == LUA_ERRMEM ? "memory" : "syntax";
        return lua_error(L);
    }
    return 1;
}

const char *qr_lua_run(const qr_lua_input_t *in, qr_lua_result_t *out)
{
    memset(out, 0, sizeof(*out));
    run_t r = {.input = in, .result = out, .start = esp_timer_get_time()};
    r.api = (claw_lua_context_t){
        .mode = CLAW_VOICE, .lane = -1, .script = in->name, .epoch = in->epoch, .grants = in->grants,
        .ctx = &r, .current = current, .library = library, .log = capture,
        // cli.recv is available even without grants. CPU time is still capped by interrupted().
        .deadline_us = r.start + ((in->grants & CLAW_NET) ? NET_US : STORAGE_US),
    };
    if (!engine_arena_open(&r.arena, HEAP)) return "memory";
    lua_State *L = lua_newstate(allocate, &r);
    if (!L) {
        engine_arena_close(&r.arena);
        return "memory";
    }
    lua_pushcfunction(L, prepare);
    int status = lua_pcall(L, 0, 1, 0), nresults = 0;
    // VM setup and the initial luac partition read consume wall time only.
    r.start = esp_timer_get_time();
    if (status == LUA_OK && !(r.error = interrupted(&r))) {
        lua_sethook(L, budget, LUA_MASKCOUNT, STEP);
        status = lua_resume(L, NULL, 0, &nresults);
    }
    if (!r.error) r.error = interrupted(&r);
    if (!r.error && status != LUA_OK) {
        const char *reason = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "";
        r.error = status == LUA_ERRMEM ? "memory" : "runtime";
        if (strstr(reason, "pin_busy")) r.error = "pin_busy";
        if (strstr(reason, "pin_denied")) r.error = "pin_denied";
        if (strstr(reason, "library_cycle")) r.error = "library_cycle";
    }
    if (!r.error) {
        size_t n = 0;
        const char *text = nresults == 1 && lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &n) : NULL;
        if (!text || n >= sizeof(out->text) || !s31_utf8(text, n)) r.error = "invalid_result";
        else memcpy(out->text, text, n);
    }
    if (r.error && r.api.abort_pins) r.api.abort_pins(r.api.pin_run);
    lua_close(L);
    engine_arena_close(&r.arena);
    return r.error;
}

const char *qr_lua_trial(skill_kind_t kind, const char *name, const char *source, const cJSON *args,
                         qr_lua_result_t *result, size_t *bytes, bool *cached)
{
    char *buf = NULL;
    size_t size;
    if (source) {
        size = strlen(source);
    } else {
        buf = malloc(ENGINE_SOURCE_MAX + 1);
        if (!buf) return "memory";
        skill_entry_t file;
        const char *err = skill_registry_read(kind, name, 0, buf, ENGINE_SOURCE_MAX, &file);
        if (err) {
            free(buf);
            return err;
        }
        buf[file.size] = 0;
        source = buf;
        size = file.size;
    }
    *cached = luac_load(kind, name, luac_source_crc(source, size), NULL, 0, bytes);
    skill_header_t header = {0};
    const char *err = kind == SKILL_SCRIPT ? skill_header_parse(source, size, &header) : NULL;
    if (!err && !skill_args_valid(header.json, args)) err = "invalid_args";
    if (!err) {
        skill_snapshot_t *snapshot = skill_registry_acquire();
        qr_lua_input_t input = {
            .kind = kind, .name = name, .source = source, .size = size, .grants = header.grants,
            .args = args, .snapshot = snapshot, .epoch = engine_epoch(),
        };
        err = qr_lua_run(&input, result);
        skill_registry_release(snapshot);
    }
    cJSON_Delete(header.json);
    free(buf);
    return err;
}

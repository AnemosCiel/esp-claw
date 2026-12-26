// SPDX-License-Identifier: Apache-2.0
#include "claw_lua_api.h"

#include <string.h>
#include <stdlib.h>
#include "data_store.h"
#include "engine_internal.h"
#include "skill_header.h"
#include "lauxlib.h"
#include "lualib.h"

int claw_lua_open_json(lua_State *L);
int claw_lua_require(lua_State *L);

static const claw_lua_module_t *modules[24];
static size_t count;

bool claw_lua_register(const claw_lua_module_t *list, size_t n)
{
    if (!list || n > sizeof(modules) / sizeof(modules[0]) - count) return false;
    for (size_t i = 0; i < n; ++i) {
        if (!list[i].name || !list[i].open_fn || !(list[i].mode_mask & CLAW_BOTH)) return false;
        for (size_t j = 0; j < count + i; ++j)
            if (!strcmp(modules[j]->name, list[i].name) &&
                (modules[j]->mode_mask & list[i].mode_mask)) return false;
        modules[count + i] = list + i;
    }
    count += n;
    return true;
}

size_t engine_fleet_cap_count(void)
{
    size_t n = 0;
    for (size_t i = 0; i < count; i++) n += !!(modules[i]->mode_mask & CLAW_FLEET);
    return n;
}

bool engine_fleet_cap_at(size_t index, engine_cap_info_t *out)
{
    for (size_t i = 0; out && i < count; i++) {
        const claw_lua_module_t *m = modules[i];
        if ((m->mode_mask & CLAW_FLEET) && !index--) {
            *out = (engine_cap_info_t){.name = m->name, .requires_mask = m->cap_bit};
            return true;
        }
    }
    return false;
}

claw_lua_context_t *claw_lua_context(lua_State *L)
{
    return *(claw_lua_context_t **)lua_getextraspace(L);
}

bool claw_lua_current(const claw_lua_context_t *ctx)
{
    return engine_epoch_valid(ctx->epoch) && (!ctx->deadline_us || (int64_t)e_now_us() < ctx->deadline_us) &&
           (!ctx->current || ctx->current(ctx->ctx));
}

void claw_lua_bind(lua_State *L, claw_lua_context_t *ctx)
{
    *(claw_lua_context_t **)lua_getextraspace(L) = ctx;
    // Copy only explicitly allowed functions into a new global environment.
    static const char *const base[] = {"tostring", "tonumber", "type", "pairs", "ipairs",
                                       "next", "select", "pcall", "xpcall", "error", NULL};
    luaopen_base(L);
    lua_newtable(L);
    for (int i = 0; base[i]; i++) {
        lua_getfield(L, -2, base[i]);
        lua_setfield(L, -2, base[i]);
    }
    lua_rawseti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
    lua_pop(L, 1);
    lua_register(L, "require", claw_lua_require);
    for (size_t i = 0; i < count; i++) {
        const claw_lua_module_t *m = modules[i];
        if (!(m->mode_mask & ctx->mode) || (m->cap_bit & ctx->grants) != m->cap_bit) continue;
        luaL_requiref(L, m->name, m->open_fn, 1);
        lua_pop(L, 1);
    }
}

int claw_lua_sleep_ms(lua_State *L)
{
    lua_Integer ms = lua_tointeger(L, 1);
    if (lua_gettop(L) != 1 || !lua_isinteger(L, 1) || ms < 0 || ms > 86400000) {
        lua_pushnil(L);
        return lua_error(L);
    }
    e_current_lane(L)->wake_us = e_now_us() + (uint64_t)ms * 1000;
    return lua_yield(L, 0);
}

static bool key_valid(const char *key, size_t length)
{
    if (!length || length > ENGINE_KEY_MAX) return false;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)key[i];
        if (c != '_' && !(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
            !(c >= '0' && c <= '9')) return false;
    }
    return true;
}

static e_reply_t *pending_locked(uint64_t id, uint64_t now)
{
    if (!id) return NULL;
    for (unsigned i = 0; i < ENGINE_LANES; ++i) {
        e_lane_t *lane = &e_service.lanes[i];
        e_reply_t *r = &lane->reply;
        if (r->id == id && !r->done && e_active(lane) && !e_cancelled(lane) &&
            now < r->deadline) return r;
    }
    return NULL;
}

bool engine_kv_current(uint64_t id)
{
    uint64_t now = e_now_us();
    e_lock();
    bool current = pending_locked(id, now) != NULL;
    e_unlock();
    return current;
}

void engine_kv_complete(uint64_t id, bool ok, const char *value, size_t length)
{
    uint64_t now = e_now_us();
    e_lock();
    e_reply_t *r = pending_locked(id, now);
    if (r) {
        r->done = true;
        r->ok = ok && length <= ENGINE_VALUE_MAX && (!length || value);
        r->length = r->ok ? length : 0;
        if (r->length) memcpy(r->data, value, length);
    }
    e_unlock();
}

static int finish_kv(lua_State *L, int status, lua_KContext write)
{
    (void)status;
    e_lane_t *lane = e_current_lane(L);
    e_reply_t *r = &lane->reply;
    e_lock();
    bool ok = r->done && r->ok && !e_cancelled(lane);
    // Retire the token before calling Lua. Late completions now have no
    // access to data, which remains scheduler-owned until the next request.
    r->id = 0;
    e_unlock();
    if (write) lua_pushboolean(L, ok);
    else if (ok) lua_pushlstring(L, r->data, r->length);
    else lua_pushnil(L);
    return 1;
}

static int submit_kv(lua_State *L, bool write, bool deleting)
{
    claw_lua_context_t *ctx = claw_lua_context(L);
    size_t key_length, length = 0;
    const char *key = luaL_checklstring(L, 1, &key_length);
    const char *value = write && !deleting ? luaL_checklstring(L, 2, &length) : NULL;
    if (!key_valid(key, key_length) || length > ENGINE_VALUE_MAX || !claw_lua_current(ctx))
        goto reject;
    // The script stem is the namespace. A different Fleet lane or a Voice
    // invocation of the same file sees the same values.
    if (ctx->mode == CLAW_VOICE) {
        char buf[ENGINE_VALUE_MAX];
        uint64_t start = e_now_us();
        bool ok = write ? data_kv_set(0, ctx->script, key, value, length) == DATA_OK
                        : data_kv_get(0, ctx->script, key, buf, sizeof(buf), &length) == DATA_OK;
        ctx->io_us += e_now_us() - start;
        if (!ok) goto reject;
        if (write) lua_pushboolean(L, 1);
        else lua_pushlstring(L, buf, length);
        return 1;
    }
    if (!e_service.cfg.kv_submit) goto reject;
    e_lane_t *lane = e_current_lane(L);
    uint64_t deadline = e_now_us() + 2000000;
    e_lock();
    if (e_cancelled(lane) || e_service.next_request == UINT64_MAX) {
        e_unlock();
        goto reject;
    }
    uint64_t id = ++e_service.next_request;
    lane->reply = (e_reply_t){.id = id, .deadline = deadline};
    e_unlock();

    engine_kv_request_t req = {
        .id = id, .slot = 0, .script = lane->status.script,
        .key = key, .write = write, .value = value, .length = length,
    };
    if (!e_service.cfg.kv_submit(&req)) engine_kv_complete(id, false, NULL, 0);
    // No filesystem operation or synchronous store wait on a Lua stack.
    return lua_yieldk(L, 0, write, finish_kv);

reject:
    if (write) lua_pushboolean(L, 0);
    else lua_pushnil(L);
    return 1;
}

static int kv_get(lua_State *L) { return submit_kv(L, false, false); }
static int kv_set(lua_State *L) { return submit_kv(L, true, false); }
static int kv_del(lua_State *L) { return submit_kv(L, true, true); }

int claw_lua_open_kv(lua_State *L)
{
    static const luaL_Reg api[] = {{"get", kv_get}, {"set", kv_set}, {"del", kv_del}, {NULL, NULL}};
    luaL_newlib(L, api);
    return 1;
}

void claw_lua_register_core(void)
{
    static const claw_lua_module_t core[] = {
        {"math", 0, CLAW_BOTH, luaopen_math},
        {"string", 0, CLAW_BOTH, luaopen_string},
        {"table", 0, CLAW_BOTH, luaopen_table},
        {"json", 0, CLAW_BOTH, claw_lua_open_json},
        {"kv", CLAW_KV, CLAW_BOTH, claw_lua_open_kv},
    };
    if (!claw_lua_register(core, sizeof(core) / sizeof(*core))) abort();
}

static bool fleet_current(void *ctx) { return !e_cancelled((e_lane_t *)ctx); }

void e_caps_open(lua_State *L)
{
    e_lane_t *lane = e_current_lane(L);
    skill_header_t header;
    const char *err = skill_header_parse(lane->source, lane->length, &header);
    if (err) luaL_error(L, "%s", err);
    lane->api = (claw_lua_context_t){
        .mode = CLAW_FLEET, .lane = lane - e_service.lanes, .script = lane->status.script, .epoch = lane->epoch,
        .grants = header.grants, .ctx = lane, .current = fleet_current,
    };
    cJSON_Delete(header.json);
    claw_lua_bind(L, &lane->api);
    lua_newtable(L);
    lua_setglobal(L, "args");
}

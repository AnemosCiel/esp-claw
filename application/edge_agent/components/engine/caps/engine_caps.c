// SPDX-License-Identifier: Apache-2.0
#include "engine_internal.h"
#include "engine_caps.h"
#include <string.h>

// A narrowly scoped, yieldable pcall. Never give scripts the debug, package,
// file, coroutine or base libraries, nor expose raw VM error messages.
static int finish_call(lua_State *L, int status, lua_KContext ctx)
{
    (void)ctx;
    e_current_lane(L)->protected_depth--;
    if (status == LUA_OK || status == LUA_YIELD) return lua_gettop(L);
    lua_pushboolean(L, 0);
    return 1;
}

static int protected_call(lua_State *L)
{
    e_lane_t *lane = e_current_lane(L);
    if (lua_type(L, 1) != LUA_TFUNCTION || lane->protected_depth >= 4) {
        lua_pushboolean(L, 0);
        return 1;
    }
    ++lane->protected_depth;
    lua_pushboolean(L, 1);
    lua_insert(L, 1);
    int status = lua_pcallk(L, lua_gettop(L) - 2, LUA_MULTRET, 0, 0, finish_call);
    return finish_call(L, status, 0);
}

static int sleep_ms(lua_State *L)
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

static int submit_kv(lua_State *L, bool write)
{
    e_lane_t *lane = e_current_lane(L);
    if (lua_gettop(L) != (write ? 2 : 1) || lua_type(L, 1) != LUA_TSTRING ||
        (write && lua_type(L, 2) != LUA_TSTRING)) goto reject;
    size_t key_length, length = 0;
    const char *key = lua_tolstring(L, 1, &key_length);
    const char *value = write ? lua_tolstring(L, 2, &length) : NULL;
    if (!key_valid(key, key_length) || length > ENGINE_VALUE_MAX ||
        (length && memchr(value, 0, length)) || !e_service.cfg.kv_submit) goto reject;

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
        .id = id, .slot = lane->status.slot, .script = lane->status.script,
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

static int kv_get(lua_State *L) { return submit_kv(L, false); }
static int kv_set(lua_State *L) { return submit_kv(L, true); }

static const engine_capability_t caps[] = {
    {ENGINE_FLEET, ENGINE_PURE, NULL, "pcall", protected_call, NULL},
    {ENGINE_FLEET, ENGINE_TIMER, NULL, "sleep", sleep_ms, NULL},
    {ENGINE_FLEET, ENGINE_KV_READ, "kv", "get", kv_get, NULL},
    {ENGINE_FLEET, ENGINE_KV_WRITE, "kv", "set", kv_set, NULL},
};

size_t engine_fleet_cap_count(void)
{
    return sizeof(caps) / sizeof(caps[0]);
}

bool engine_fleet_cap_at(size_t index, engine_cap_info_t *out)
{
    if (!out || index >= engine_fleet_cap_count()) return false;
    *out = (engine_cap_info_t){
        .module = caps[index].module, .name = caps[index].name,
        .requires_mask = caps[index].requires_mask,
    };
    return true;
}

#if defined(S31_WAVE4) && S31_WAVE4 == 1
static int deny_weather(lua_State *L)
{
    lua_pushliteral(L, "weather_denied");
    return lua_error(L);
}

static int deny_wake_guard(lua_State *L)
{
    lua_pushliteral(L, "wake_guard_denied");
    return lua_error(L);
}
#endif

void e_caps_open(lua_State *L)
{
    unsigned grants = ENGINE_TIMER;
    if (e_service.cfg.kv_submit) grants |= ENGINE_KV_READ | ENGINE_KV_WRITE;
    engine_bind_caps(L, ENGINE_FLEET, grants, caps, engine_fleet_cap_count());
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    // No capability advertised to fleet. Only denial stubs, never the privileged functions.
    static const engine_capability_t denied[] = {
        {ENGINE_FLEET, ENGINE_WEATHER, "device", "weather", NULL, deny_weather},
        {ENGINE_FLEET, ENGINE_WAKE_GUARD, "device", "wake_guard", NULL, deny_wake_guard}
    };
    engine_bind_caps(L, ENGINE_FLEET, grants, denied, sizeof(denied) / sizeof(denied[0]));
#endif
}

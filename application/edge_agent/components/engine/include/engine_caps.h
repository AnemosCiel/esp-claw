// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include "lua.h"
#include "lauxlib.h"

// Only descriptors matching the owner and its grant mask are callable.
// A denial stub may retain a stable public error without exposing the target.
typedef enum { ENGINE_FLEET, ENGINE_VOICE } engine_mode_t;
enum {
    ENGINE_PURE = 0,
    ENGINE_TIMER = 1u << 0,
    ENGINE_KV_READ = 1u << 1,
    ENGINE_KV_WRITE = 1u << 2,
    ENGINE_DIAGNOSTICS = 1u << 3,
    ENGINE_LIGHT = 1u << 4,
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    ENGINE_WEATHER = 1u << 5,
    ENGINE_WAKE_GUARD = 1u << 6,
#endif
};

typedef struct {
    engine_mode_t mode;
    unsigned requires_mask;
    const char *module, *name;
    lua_CFunction call, denied;
} engine_capability_t;

// Called inside a protected setup frame, on a fresh state without libraries.
// Descriptors are the binding source, never a list maintained alongside it.
static inline void engine_bind_caps(lua_State *L, engine_mode_t mode, unsigned grants,
                                    const engine_capability_t *caps, size_t count)
{
    luaL_checkversion(L);
    for (size_t i = 0; i < count; ++i) {
        const engine_capability_t *cap = &caps[i];
        if (cap->mode != mode) continue;
        lua_CFunction fn = (cap->requires_mask & ~grants) ? cap->denied : cap->call;
        if (!fn) continue;
        if (!cap->module) {
            lua_register(L, cap->name, fn);
            continue;
        }
        if (lua_getglobal(L, cap->module) == LUA_TNIL) {
            lua_pop(L, 1);
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_setglobal(L, cap->module);
        }
        lua_pushcfunction(L, fn);
        lua_setfield(L, -2, cap->name);
        lua_pop(L, 1);
    }
}

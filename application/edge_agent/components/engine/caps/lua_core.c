// SPDX-License-Identifier: Apache-2.0
#include "claw_lua_api.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "data_catalog.h"
#include "skill_header.h"
#include "lua.h"
#include "lauxlib.h"
#include "luac_store.h"

static char libraries;

static int finish_require(lua_State *L, int status, lua_KContext unused)
{
    // Stack: name, per-run cache, result (or exception).
    const char *name = lua_tostring(L, 1);
    if (status != LUA_OK && status != LUA_YIELD) {
        lua_pushnil(L);
        lua_setfield(L, 2, name);
        return lua_error(L);
    }
    if (lua_isnil(L, 3)) lua_pushboolean(L, 1);
    lua_pushvalue(L, -1);
    lua_setfield(L, 2, name);
    return 1;
}

int claw_lua_require(lua_State *L)
{
    size_t n;
    const char *name = luaL_checklstring(L, 1, &n);
    if (strlen(name) != n || !skill_name_valid(name)) return luaL_error(L, "invalid_library");
    lua_settop(L, 1);
    if (lua_rawgetp(L, LUA_REGISTRYINDEX, &libraries) == LUA_TNIL) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, 2);
        lua_rawsetp(L, LUA_REGISTRYINDEX, &libraries);
    }
    int type = lua_getfield(L, 2, name);
    if (type == LUA_TLIGHTUSERDATA) return luaL_error(L, "library_cycle");
    if (type != LUA_TNIL) return 1;
    lua_pop(L, 1);

    const claw_lua_context_t *ctx = claw_lua_context(L);
    if (!claw_lua_current(ctx)) return luaL_error(L, "cancelled");
    int status;
    if (ctx->library) {
        const char *src = ctx->library(ctx->ctx, name, &n);
        if (!src) return luaL_error(L, "library_not_found");
        status = luac_load_chunk(L, SKILL_LIB, name, src, n);
    } else {
        char path[DATA_CATALOG_PATH];
        snprintf(path, sizeof(path), "Library/%s.lua", name);
        data_catalog_entry_t entry;
        if (data_catalog_read(path, 0, NULL, 0, &entry) != DATA_OK)
            return luaL_error(L, "library_not_found");
        status = luac_load_binary(L, SKILL_LIB, name, entry.crc32);
        if (status == LUAC_MISS) {
            char *buf = lua_newuserdatauv(L, entry.size, 0);
            if (data_catalog_read(path, entry.rev, buf, entry.size, &entry) != DATA_OK)
                return luaL_error(L, "library_read");
            size_t bom = skill_skip_bom(buf, entry.size);
            status = luaL_loadbufferx(L, buf + bom, entry.size - bom, name, "t");
            lua_remove(L, 3);
        }
    }
    if (status != LUA_OK) return lua_error(L);
    lua_pushlightuserdata(L, &libraries);
    lua_setfield(L, 2, name);
    status = lua_pcallk(L, 0, 1, 0, 0, finish_require);
    return finish_require(L, status, 0);
}

void claw_lua_push_json(lua_State *L, const cJSON *v)
{
    luaL_checkstack(L, 3, "json");
    if (cJSON_IsString(v)) lua_pushstring(L, v->valuestring);
    else if (cJSON_IsBool(v)) lua_pushboolean(L, cJSON_IsTrue(v));
    else if (cJSON_IsNumber(v)) {
        if (v->valuedouble == v->valueint) lua_pushinteger(L, v->valueint);
        else lua_pushnumber(L, v->valuedouble);
    } else if (cJSON_IsArray(v) || cJSON_IsObject(v)) {
        lua_newtable(L);
        int i = 0;
        cJSON *item;
        cJSON_ArrayForEach(item, v) {
            claw_lua_push_json(L, item);
            if (item->string) lua_setfield(L, -2, item->string);
            else lua_rawseti(L, -2, ++i);
        }
    } else lua_pushnil(L);
}

static int push_decoded(lua_State *L)
{
    claw_lua_push_json(L, lua_touserdata(L, 1));
    return 1;
}

static int decode(lua_State *L)
{
    size_t n;
    const char *text = luaL_checklstring(L, 1, &n);
    lua_pushcfunction(L, push_decoded);
    cJSON *root = s31_json_parse(text, n, DATA_CATALOG_SOURCE_MAX, 8, DATA_CATALOG_SOURCE_MAX / 2);
    if (!root) return luaL_error(L, "invalid_json");
    lua_pushlightuserdata(L, root);
    int rc = lua_pcall(L, 1, 1, 0);
    cJSON_Delete(root);
    return rc == LUA_OK ? 1 : lua_error(L);
}

static const char *string_arg(lua_State *L, int idx)
{
    size_t n;
    if (lua_type(L, idx) != LUA_TSTRING) return NULL;
    const char *s = lua_tolstring(L, idx, &n);
    return s31_utf8(s, n) ? s : NULL;
}

static cJSON *to_json(lua_State *L, int idx, unsigned depth, size_t *budget)
{
    if (!*budget) return NULL;
    --*budget;
    switch (lua_type(L, idx)) {
    case LUA_TNIL: return cJSON_CreateNull();
    case LUA_TBOOLEAN: return cJSON_CreateBool(lua_toboolean(L, idx));
    case LUA_TNUMBER:
        if (lua_isinteger(L, idx)) return cJSON_CreateNumber(lua_tointeger(L, idx));
        return isfinite(lua_tonumber(L, idx)) ? cJSON_CreateNumber(lua_tonumber(L, idx)) : NULL;
    case LUA_TSTRING: {
        const char *s = string_arg(L, idx);
        if (!s || strlen(s) > *budget) return NULL;
        *budget -= strlen(s);
        return cJSON_CreateString(s);
    }
    case LUA_TTABLE: break;
    default: return NULL;
    }
    if (depth >= 8) return NULL;
    size_t len = lua_rawlen(L, idx), count = 0;
    cJSON *root = len ? cJSON_CreateArray() : cJSON_CreateObject();
    if (!root) return NULL;
    int top = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        const char *key = string_arg(L, -2);
        if (len) {
            if (!lua_isinteger(L, -2) || lua_tointeger(L, -2) != (lua_Integer)++count) goto invalid;
        } else {
            if (!key || strlen(key) > *budget) goto invalid;
            *budget -= strlen(key);
        }
        cJSON *item = to_json(L, lua_gettop(L), depth + 1, budget);
        if (!item || !(len ? cJSON_AddItemToArray(root, item) : cJSON_AddItemToObject(root, key, item))) {
            cJSON_Delete(item);
            goto invalid;
        }
        lua_pop(L, 1);
    }
    if (!len || len == count) return root;
invalid:
    lua_settop(L, top);
    cJSON_Delete(root);
    return NULL;
}

static int push_encoded(lua_State *L)
{
    lua_pushstring(L, lua_touserdata(L, 1));
    return 1;
}

static int encode(lua_State *L)
{
    luaL_checkany(L, 1);
    luaL_checkstack(L, 24, "json");
    lua_pushcfunction(L, push_encoded);
    size_t budget = DATA_CATALOG_SOURCE_MAX;
    cJSON *root = to_json(L, 1, 0, &budget);
    char *text = root ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (!text) return luaL_error(L, "invalid_json");
    lua_pushlightuserdata(L, text);
    int rc = lua_pcall(L, 1, 1, 0);
    cJSON_free(text);
    return rc == LUA_OK ? 1 : lua_error(L);
}

int claw_lua_open_json(lua_State *L)
{
    static const luaL_Reg api[] = {{"encode", encode}, {"decode", decode}, {NULL, NULL}};
    luaL_newlib(L, api);
    return 1;
}

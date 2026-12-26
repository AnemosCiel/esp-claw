// SPDX-License-Identifier: Apache-2.0
#include "engine_internal.h"
#include "luac_store.h"
#include <stdlib.h>
#include <string.h>

// Keep the EdgeCraft model of one capped allocator and one resumable main
// thread per lane. No device recipe, action, persistent store or Lua libraries
// are linked here. lua_resume owns the error/yield boundary of each slice.
static void *allocate(void *ud, void *ptr, size_t old, size_t size)
{
    e_heap_t *heap = ud;
    // osize is a Lua type tag for a fresh allocation.
    size_t base = heap->used - (ptr ? old : 0);
    if (!size) {
        engine_arena_free(&heap->arena, ptr);
        if (heap->owner) e_pool_change(heap->used, base);
        heap->used = base;
        return NULL;
    }
    if (base > heap->limit || size > heap->limit - base) return NULL;
    void *next = engine_arena_resize(&heap->arena, ptr, size);
    if (next) {
        if (heap->owner) e_pool_change(heap->used, base + size);
        heap->used = base + size;
        if (heap->used > heap->peak) heap->peak = heap->used;
    }
    return next;
}

e_lane_t *e_current_lane(lua_State *L)
{
    void *ud;
    lua_getallocf(L, &ud);
    return ((e_heap_t *)ud)->owner;
}

typedef struct {
    const char *data;
    size_t remaining;
    uint64_t deadline;
    uint32_t epoch;
    e_lane_t *lane;
    const char *error;
} reader_t;

// Lua reads the next chunk only after consuming the previous one. Returning
// EOF can leave a syntactically complete prefix, so always check error even
// when lua_load succeeds.
static const char *read_chunk(lua_State *L, void *ud, size_t *length)
{
    (void)L;
    reader_t *r = ud;
    *length = 0;
    if (!r->lane) E_PROBE(E_COMPILE_CHUNK);
    if (!engine_epoch_valid(r->epoch) || (r->lane && e_cancelled(r->lane))) {
        r->error = "cancelled";
        return NULL;
    }
    if (e_now_us() >= r->deadline) {
        r->error = "compile_timeout";
        return NULL;
    }
    if (!r->remaining) return NULL;
    const char *start = r->data;
    *length = r->remaining < 256 ? r->remaining : 256;
    r->data += *length;
    r->remaining -= *length;
    return start;
}

static const char *load_source(lua_State *L, reader_t *reader)
{
    size_t bom = skill_skip_bom(reader->data, reader->remaining);
    reader->data += bom;
    reader->remaining -= bom;
    int status = lua_load(L, read_chunk, reader, "=script", "t");
    if (reader->error) return reader->error;
    if (status == LUA_ERRMEM) return "compile_memory";
    return status == LUA_OK ? NULL : "syntax";
}

static int dump_chunk(lua_State *L, const void *bytes, size_t size, void *ctx)
{
    (void)L;
    luac_chunk_t *chunk = ctx;
    if (size > LUAC_MAX_BYTES - chunk->size) return 1;
    if (size) memcpy(chunk->data + chunk->size, bytes, size);
    chunk->size += size;
    return 0;
}

const char *luac_prepare(uint32_t epoch, const char *src, size_t len, luac_chunk_t *chunk)
{
    *chunk = (luac_chunk_t){0};
    if (!engine_epoch_valid(epoch)) return "stopped";
    if (len > ENGINE_SOURCE_MAX) return "entry_too_large";
    if (!src || !len || memchr(src, 0, len)) return "invalid_source";
    e_lock();
    bool admit = engine_epoch_valid(epoch) && !e_service.compiling;
    if (admit) e_service.compiling = true;
    e_unlock();
    if (!admit) return engine_epoch_valid(epoch) ? "busy" : "cancelled";

    uint64_t start = e_now_us();
    e_heap_t heap = {.limit = ENGINE_COMPILE_BYTES};
    lua_State *L = engine_arena_open(&heap.arena, heap.limit) ?
                   lua_newstate(allocate, &heap) : NULL;
    const char *err = L ? NULL : "compile_memory";
    reader_t reader = {
        .data = src, .remaining = len, .deadline = start + ENGINE_COMPILE_US, .epoch = epoch,
    };
    if (!err) err = load_source(L, &reader);
    if (!err && luac_available()) {
        chunk->src_crc32 = luac_source_crc(src, len);
        chunk->data = heap_caps_malloc(LUAC_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!chunk->data) err = "compile_memory";
        else if (lua_dump(L, dump_chunk, chunk, 0)) err = "bytecode_too_large";
    }
    if (L) lua_close(L);
    engine_arena_close(&heap.arena);
    uint64_t elapsed = e_now_us() - start;
    e_lock();
    if (!engine_epoch_valid(epoch)) err = "cancelled";
    else if (elapsed >= ENGINE_COMPILE_US) err = "compile_timeout";
    e_service.compiling = false;
    e_unlock();
    if (err) {
        free(chunk->data);
        chunk->data = NULL;
    }
    return err;
}

static int setup(lua_State *L)
{
    e_caps_open(L);
    return 0;
}

static void slice(lua_State *L, lua_Debug *ar)
{
    (void)ar;
    E_PROBE(E_FLEET_SLICE);
    // A yield, not a catchable Lua error: after Kill-All the C owner will
    // close the suspended state instead of returning into any pcall frame.
    lua_yield(L, 0);
}

const char *e_vm_open(e_lane_t *lane)
{
    lane->heap.used = lane->heap.peak = lane->length;
    lane->vm = lua_newstate(allocate, &lane->heap);
    if (!lane->vm) return "memory";
    lua_pushcfunction(lane->vm, setup);
    int status = lua_pcall(lane->vm, 0, 0, 0);
    if (status != LUA_OK) return status == LUA_ERRMEM ? "memory" : "setup";
    if (e_cancelled(lane)) return "cancelled";
    status = luac_load_binary(lane->vm, SKILL_SCRIPT, lane->status.script,
                              luac_source_crc(lane->source, lane->length));
    if (status == LUAC_MISS) {
        reader_t reader = {
            .data = lane->source, .remaining = lane->length,
            .deadline = e_now_us() + ENGINE_COMPILE_US, .epoch = lane->epoch, .lane = lane,
        };
        const char *err = load_source(lane->vm, &reader);
        if (err) return err;
    } else if (status != LUA_OK) return status == LUA_ERRMEM ? "memory" : "syntax";
    if (e_cancelled(lane)) return "cancelled";
    engine_arena_free(&lane->heap.arena, lane->source);
    lane->source = NULL;
    e_pool_change(lane->length, 0);
    lane->heap.used -= lane->length;
    lane->length = 0;
    lua_sethook(lane->vm, slice, LUA_MASKCOUNT, 1000);
    return NULL;
}

void e_vm_close(e_lane_t *lane)
{
    if (lane->vm) lua_close(lane->vm);
    engine_arena_free(&lane->heap.arena, lane->source);
    e_lane_arena_close(lane);
    e_pool_change(lane->length, 0);
    lane->source = NULL;
    lane->vm = NULL;
    lane->heap.used = 0;
    lane->length = 0;
    lane->wake_us = 0;
}

// SPDX-License-Identifier: Apache-2.0
#include "engine_internal.h"
#include "skill_header.h"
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

const char *engine_compile(const engine_source_t *sources, size_t count,
                           engine_compile_stats_t *stats)
{
    return engine_compile_at(engine_epoch(), sources, count, stats);
}

const char *engine_compile_at(uint32_t epoch, const engine_source_t *sources, size_t count,
                              engine_compile_stats_t *stats)
{
    if (stats) *stats = (engine_compile_stats_t){0};
    if (!engine_epoch_valid(epoch)) return "stopped";
    if (!sources || !count || count > 5) return "invalid_source";
    size_t total = 0;
    for (size_t i = 0; i < count; ++i) {
        size_t n = sources[i].length;
        if (n > ENGINE_SOURCE_MAX - total) return "entry_too_large";
        if (!sources[i].data || !n || memchr(sources[i].data, 0, n)) return "invalid_source";
        total += n;
    }
    e_lock();
    bool admit = engine_epoch_valid(epoch) && !e_service.compiling;
    if (admit) e_service.compiling = true;
    e_unlock();
    if (!admit) return engine_epoch_valid(epoch) ? "busy" : "cancelled";

    uint64_t start = e_now_us();
    e_heap_t heap = {.limit = ENGINE_COMPILE_BYTES};
    lua_State *L = engine_arena_open(&heap.arena, heap.limit) ?
                   lua_newstate(allocate, &heap, (unsigned)start) : NULL;
    const char *err = L ? NULL : "compile_memory";
    // Keep every compiled closure live: count entry and libraries together.
    for (size_t i = 0; !err && i < count; ++i) {
        reader_t reader = {
            .data = sources[i].data, .remaining = sources[i].length,
            .deadline = start + ENGINE_COMPILE_US, .epoch = epoch,
        };
        err = load_source(L, &reader);
    }
    if (L) lua_close(L);
    engine_arena_close(&heap.arena);
    uint64_t elapsed = e_now_us() - start;
    if (stats) *stats = (engine_compile_stats_t){
        .peak_bytes = heap.peak, .elapsed_us = elapsed, .epoch = epoch
    };
    e_lock();
    if (!engine_epoch_valid(epoch)) err = "cancelled";
    else if (elapsed >= ENGINE_COMPILE_US) err = "compile_timeout";
    e_service.compiling = false;
    e_unlock();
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
    uint64_t start = e_now_us();
    lane->heap.used = lane->heap.peak = lane->length;
    lane->vm = lua_newstate(allocate, &lane->heap, (unsigned)start);
    if (!lane->vm) return "memory";
    lua_pushcfunction(lane->vm, setup);
    int status = lua_pcall(lane->vm, 0, 0, 0);
    if (status != LUA_OK) return status == LUA_ERRMEM ? "memory" : "setup";
    reader_t reader = {
        .data = lane->source, .remaining = lane->length,
        .deadline = start + ENGINE_COMPILE_US, .epoch = lane->epoch, .lane = lane,
    };
    const char *err = load_source(lane->vm, &reader);
    if (err) return err;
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

// SPDX-License-Identifier: Apache-2.0
#include "engine_internal.h"
#include <stdlib.h>
#include <string.h>

static void add_usage(atomic_uint *value, atomic_uint *maximum, size_t delta)
{
    unsigned used = atomic_fetch_add(value, (unsigned)delta) + (unsigned)delta;
    unsigned peak = atomic_load(maximum);
    while (peak < used && !atomic_compare_exchange_weak(maximum, &peak, used)) {}
}

void e_pool_change(size_t old, size_t next)
{
    if (old >= next) {
        atomic_fetch_sub(&e_service.pool_used, (unsigned)(old - next));
        return;
    }
    add_usage(&e_service.pool_used, &e_service.pool_peak, next - old);
}

static size_t region_size(const engine_arena_t *arena)
{
#ifdef ENGINE_HOST_MULTI_HEAP
    return arena->region ? arena->capacity : 0;
#elif defined(ESP_PLATFORM)
    return arena->region ? ENGINE_LANE_BYTES : 0;
#else
    (void)arena;
    return 0;
#endif
}

void e_lane_arena_close(e_lane_t *lane)
{
    size_t region = region_size(&lane->heap.arena);
    engine_arena_close(&lane->heap.arena);
    atomic_fetch_sub(&e_service.reserved, (unsigned)region);
}

void engine_pool_status(engine_pool_status_t *out)
{
    if (!out) return;
    size_t used = atomic_load(&e_service.pool_used);
    size_t peak = atomic_load(&e_service.pool_peak);
    *out = (engine_pool_status_t){
        .used_bytes = sizeof(e_service) + used,
        .peak_bytes = sizeof(e_service) + (peak > used ? peak : used),
        .metadata_bytes = sizeof(e_service),
    };
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_MULTI_HEAP)
    size_t reserved = atomic_load(&e_service.reserved);
    size_t maximum = atomic_load(&e_service.reserved_peak);
    out->reserved_bytes = sizeof(e_service) + reserved;
    out->peak_reserved_bytes = sizeof(e_service) + (maximum > reserved ? maximum : reserved);
#endif
}

static bool valid_name(const char *name)
{
    if (!name || !*name) return false;
    char lower[ENGINE_SCRIPT_MAX + 1];
    size_t n = 0;
    for (; name[n]; ++n) {
        if (n == ENGINE_SCRIPT_MAX) return false;
        char c = name[n];
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c != '_' && !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9')) return false;
        lower[n] = c;
    }
    lower[n] = 0;
    return strcmp(lower, "con") && strcmp(lower, "nul") && strcmp(lower, "prn") &&
           strcmp(lower, "aux") && !(n == 4 && lower[3] >= '0' && lower[3] <= '9' &&
           (!memcmp(lower, "com", 3) || !memcmp(lower, "lpt", 3)));
}

const char *engine_fleet_start(unsigned index, uint8_t slot, const char *script,
                               const char *source, size_t len)
{
    return engine_fleet_start_at(engine_epoch(), index, slot, script, source, len);
}

const char *engine_fleet_start_at(uint32_t epoch, unsigned index, uint8_t slot,
                                  const char *script, const char *source, size_t len)
{
    if (!engine_epoch_valid(epoch)) return "stopped";
    if (index >= ENGINE_LANES || slot > 3 || !valid_name(script)) return "invalid_args";
    if (!source || !len || len > ENGINE_SOURCE_MAX || memchr(source, 0, len)) return "invalid_source";
    e_lane_t *lane = &e_service.lanes[index];
    engine_lane_status_t status = {.state = ENGINE_QUEUED, .slot = slot};
    memcpy(status.script, script, strlen(script) + 1);
    e_lock();
    if (!engine_epoch_valid(epoch) || e_active(lane)) {
        e_unlock();
        return engine_epoch_valid(epoch) ? "busy" : "cancelled";
    }
    // A reservation precedes allocation, so concurrent producers cannot
    // allocate unbounded copies outside the fleet pool.
    lane->preparing = true;
    lane->status = status;
    lane->epoch = epoch;
    atomic_store(&lane->stop, false);
    e_unlock();

    lane->heap = (e_heap_t){.limit = ENGINE_LANE_BYTES, .owner = lane};
    bool ready = engine_arena_open(&lane->heap.arena, ENGINE_LANE_BYTES);
    if (ready) add_usage(&e_service.reserved, &e_service.reserved_peak, region_size(&lane->heap.arena));
    char *copy = ready ? engine_arena_resize(&lane->heap.arena, NULL, len) : NULL;
    if (copy) {
        e_pool_change(0, len);
        memcpy(copy, source, len);
    }
    e_lock();
    if (copy && !e_cancelled(lane)) {
        lane->source = copy;
        lane->length = len;
        lane->status.used_bytes = lane->status.peak_bytes = len;
        lane->preparing = false;
        e_unlock();
        return NULL;
    }
    e_unlock();
    if (copy) e_pool_change(len, 0);
    engine_arena_free(&lane->heap.arena, copy);
    e_lane_arena_close(lane);
    e_lock();
    bool stopped = e_cancelled(lane);
    const char *error = stopped ? "cancelled" : "memory";
    lane->status.state = stopped ? ENGINE_STOPPED : ENGINE_FAILED;
    lane->status.error = error;
    lane->preparing = false;
    e_unlock();
    return error;
}

bool engine_fleet_stop(unsigned index)
{
    if (index >= ENGINE_LANES) return false;
    e_lane_t *lane = &e_service.lanes[index];
    e_lock();
    bool active = e_active(lane);
    if (active) atomic_store(&lane->stop, true);
    e_unlock();
    return active;
}

bool engine_fleet_status(unsigned index, engine_lane_status_t *out)
{
    if (index >= ENGINE_LANES || !out) return false;
    e_lock();
    *out = e_service.lanes[index].status;
    e_unlock();
    return true;
}

static void retire(e_lane_t *lane, const char *error)
{
    e_lock();
    lane->reply.id = 0;
    e_unlock();
    // Clear all timers and close the VM before reporting a free lane.
    e_vm_close(lane);
    e_lock();
    bool stopped = e_cancelled(lane);
    lane->status.state = stopped ? ENGINE_STOPPED : error ? ENGINE_FAILED : ENGINE_DONE;
    lane->status.error = stopped ? "cancelled" : error;
    lane->status.used_bytes = 0;
    if (lane->heap.peak > lane->status.peak_bytes) lane->status.peak_bytes = lane->heap.peak;
    lane->heap.peak = 0;
    lane->reply = (e_reply_t){0};
    e_unlock();
}

static void service_lane(e_lane_t *lane)
{
    uint64_t now = e_now_us();
    e_lock();
    if (!e_active(lane) || lane->preparing) {
        e_unlock();
        return;
    }
    bool waiting = lane->wake_us > now || (lane->reply.id && !lane->reply.done &&
                                           lane->reply.deadline > now);
    bool start = lane->status.state == ENGINE_QUEUED;
    e_unlock();
    if (e_cancelled(lane)) {
        retire(lane, NULL);
        return;
    }
    if (waiting) return;
    lane->wake_us = 0;
    const char *error = start ? e_vm_open(lane) : NULL;
    if (error || e_cancelled(lane)) {
        retire(lane, error);
        return;
    }

    int results = 0;
    int rc = lua_resume(lane->vm, NULL, 0, &results);
    e_lock();
    ++lane->status.slices;
    bool done = rc != LUA_YIELD || e_cancelled(lane);
    if (!done) {
        lane->status.used_bytes = lane->heap.used;
        lane->status.peak_bytes = lane->heap.peak;
        lane->status.state = lane->reply.id ? ENGINE_WAIT_KV :
                             lane->wake_us ? ENGINE_SLEEPING : ENGINE_RUNNING;
    }
    e_unlock();
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    // Preserve only public denial identifiers. Do not publish raw Lua errors.
    if (rc == LUA_ERRRUN && lua_type(lane->vm, -1) == LUA_TSTRING) {
        const char *reason = lua_tostring(lane->vm, -1);
        if (!strcmp(reason, "weather_denied") || !strcmp(reason, "wake_guard_denied")) {
            retire(lane, !strcmp(reason, "weather_denied") ? "weather_denied" : "wake_guard_denied");
            return;
        }
    }
#endif
    if (done) retire(lane, rc == LUA_OK || rc == LUA_YIELD ? NULL :
                          rc == LUA_ERRMEM ? "memory" : "runtime");
}

bool e_fleet_round(void)
{
    // EdgeCraft's full-pass watchdog rule: yielding or returning from a single
    // script is never a heartbeat. Visit every slot, rotating first service.
    static unsigned first;
    uint32_t epoch = engine_epoch();
    for (unsigned i = 0; i < ENGINE_LANES; ++i) {
        service_lane(&e_service.lanes[(first + i) % ENGINE_LANES]);
    }
    first = (first + 1) % ENGINE_LANES;
    e_lock();
    // A stuck peripheral shutdown or another worker stuck in revocation is
    // not a healthy latched idle round, even if all four lanes have closed.
    bool complete = epoch == engine_epoch() && !e_service.watchdog_fault &&
                    (!(epoch & 1u) || e_quiet_locked());
    e_unlock();
    return complete;
}

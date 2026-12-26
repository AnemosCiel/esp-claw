// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdatomic.h>
#include "engine.h"
#include "claw_lua_api.h"
#include "engine_arena.h"
#include "lua.h"

_Static_assert(LUA_VERSION_RELEASE_NUM == 50501 && LUA_32BITS == 1 &&
               sizeof(lua_Integer) == 4 && sizeof(lua_Number) == 4,
               "engine requires Lua 5.5.1 with 32-bit integer and float");

typedef enum { E_SAFETY, E_VOICE, E_FLEET, E_WORKERS } e_worker_t;

// Metadata is published only while holding e_lock. Neither Lua, heap calls,
// I/O, user callbacks nor waits are allowed inside that critical section.
void e_lock(void);
void e_unlock(void);
void e_notify(e_worker_t worker);
bool e_workers_start(void);
bool e_voice_owner(void);
uint64_t e_now_us(void);

typedef struct {
    engine_arena_t arena;
    size_t used, peak, limit;
    void *owner;
} e_heap_t;

typedef struct {
    uint64_t id, deadline;
    bool done, ok;
    size_t length;
    char data[ENGINE_VALUE_MAX];
} e_reply_t;

typedef struct {
    engine_lane_status_t status;
    uint32_t epoch;
    bool preparing;
    atomic_bool stop;
    e_reply_t reply;

    // Everything below belongs exclusively to the scheduler once queued.
    lua_State *vm;
    e_heap_t heap;
    char *source;
    size_t length;
    uint64_t wake_us;
    claw_lua_context_t api;
} e_lane_t;

typedef struct {
    engine_config_t cfg;
    atomic_uint phase; // zero: not initialized. Odd: latched. Even: armed.
    atomic_uint pool_used, pool_peak, reserved, reserved_peak;
    uint32_t safe_phase;
    bool output_active, compiling, watchdog_fault;
    engine_voice_job_t voice_job;
    void *voice_ctx;
    uint32_t voice_epoch;
    uint64_t next_request;
    e_lane_t lanes[ENGINE_LANES];
} e_service_t;
extern e_service_t e_service;

// Slots debit their queued source against the same 64 KiB Lua allocation
// budget. Account for control, status and KV mailboxes as well as all VMs.
_Static_assert(sizeof(e_service_t) + ENGINE_LANES * ENGINE_LANE_BYTES <= ENGINE_POOL_BYTES,
               "fleet pool exceeded");

static inline bool e_active(const e_lane_t *lane)
{
    return lane->status.state >= ENGINE_QUEUED && lane->status.state <= ENGINE_WAIT_KV;
}

static inline bool e_cancelled(const e_lane_t *lane)
{
    return atomic_load(&lane->stop) || !engine_epoch_valid(lane->epoch);
}

bool e_safety_step(void);
bool e_quiet_locked(void);
void e_voice_step(void);
bool e_fleet_round(void);
void e_pool_change(size_t old, size_t next);
void e_lane_arena_close(e_lane_t *lane);
void e_watchdog_fault(void);
void e_caps_open(lua_State *L);
e_lane_t *e_current_lane(lua_State *L);
const char *e_vm_open(e_lane_t *lane);
void e_vm_close(e_lane_t *lane);

#ifdef ENGINE_HOST_TEST
// Deterministic rendezvous for the Host adversarial tests, absent from IDF.
typedef enum { E_COMPILE_CHUNK, E_FLEET_SLICE, E_FEED, E_VOICE_CHUNK, E_VOICE_HOOK } e_probe_t;
extern void (*engine_host_probe)(e_probe_t point);
extern atomic_bool engine_host_twdt_error;
void engine_host_shutdown(void);
#define E_PROBE(point) do { if (engine_host_probe) engine_host_probe(point); } while (0)
#else
#define E_PROBE(point) ((void)0)
#endif

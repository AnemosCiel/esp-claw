// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    ENGINE_LANES = 4, ENGINE_SCRIPT_MAX = 32, ENGINE_KEY_MAX = 32,
    ENGINE_VALUE_MAX = 1024, ENGINE_SOURCE_MAX = 12 * 1024,
    ENGINE_LANE_BYTES = 64 * 1024, ENGINE_POOL_BYTES = 288 * 1024,
    ENGINE_COMPILE_BYTES = 96 * 1024, ENGINE_COMPILE_US = 25000,
};

// The submit callback must copy the borrowed request and return without waiting
// for I/O. The store owner rechecks engine_kv_current before committing.
typedef struct {
    uint64_t id;
    uint8_t slot;
    const char *script;
    const char *key;
    bool write;
    const char *value;
    size_t length;
} engine_kv_request_t;

typedef struct {
    // Idempotent, bounded, called on safety after any admitted output retires.
    // A failed shutdown keeps the latch set and is retried.
    bool (*safe_outputs)(void);
    bool (*kv_submit)(const engine_kv_request_t *req);
} engine_config_t;

typedef enum {
    ENGINE_IDLE, ENGINE_QUEUED, ENGINE_RUNNING, ENGINE_SLEEPING, ENGINE_WAIT_KV,
    ENGINE_DONE, ENGINE_STOPPED, ENGINE_FAILED
} engine_lane_state_t;

typedef struct {
    engine_lane_state_t state;
    uint8_t slot;
    char script[ENGINE_SCRIPT_MAX + 1];
    uint64_t slices;
    size_t peak_bytes, used_bytes;
    const char *error; // Stable code, never Lua exception text.
} engine_lane_status_t;

typedef struct {
    const char *data;
    size_t length;
} engine_source_t;

typedef struct {
    size_t peak_bytes;
    uint64_t elapsed_us;
    uint32_t epoch;
} engine_compile_stats_t;

typedef struct {
    // Requested bytes for four VM heaps, pending source copies and shared
    // metadata. Excludes the OS task stacks and malloc's private block headers.
    size_t used_bytes, peak_bytes, metadata_bytes;
    // Entire allocated regions including TLSF overhead, plus metadata.
    // Zero on the optional libc-only Host build without contiguous arenas.
    size_t reserved_bytes, peak_reserved_bytes;
} engine_pool_status_t;

// Call once from startup. All calls are task-context only. No task other than
// the owning worker may touch a VM. The four lane numbers are zero-based.
bool engine_init(const engine_config_t *cfg);
void engine_pool_status(engine_pool_status_t *out);
// Use the _at variants whenever loading input or queuing work can span a
// Kill-All/arm cycle. Capture the epoch before beginning the original request.
const char *engine_fleet_start_at(uint32_t epoch, unsigned lane, uint8_t slot,
                                  const char *script, const char *source, size_t len);
const char *engine_fleet_start(unsigned lane, uint8_t slot, const char *script,
                               const char *source, size_t len);
bool engine_fleet_stop(unsigned lane);
bool engine_fleet_status(unsigned lane, engine_lane_status_t *out);
// Read-only view of the Fleet binding table. No callable pointers escape.
typedef struct {
    const char *module, *name;
    unsigned requires_mask;
} engine_cap_info_t;
size_t engine_fleet_cap_count(void);
bool engine_fleet_cap_at(size_t index, engine_cap_info_t *out);
bool engine_kv_current(uint64_t id);
void engine_kv_complete(uint64_t id, bool ok, const char *value, size_t length);

// One nonblocking admission, no second queue. On true, job owns ctx and will
// run exactly once, even if cancelled. Check epoch before work/publication,
// release ctx on all paths, and never wait on WS, disk or another engine job.
typedef void (*engine_voice_job_t)(void *ctx, uint32_t epoch);
bool engine_voice_submit_at(uint32_t epoch, engine_voice_job_t job, void *ctx);
bool engine_voice_submit(engine_voice_job_t job, void *ctx);
uint32_t engine_voice_epoch(void); // zero outside the voice worker

// One temporary VM on the caller's worker stack. Compile only, never execute.
// Sources (entry, then <=4 libraries) are borrowed until return. NULL = success.
const char *engine_compile(const engine_source_t *sources, size_t count,
                           engine_compile_stats_t *stats);
const char *engine_compile_at(uint32_t epoch, const engine_source_t *sources, size_t count,
                              engine_compile_stats_t *stats);

// Kill latches immediately and does not wait for any worker. Only acknowledge
// physical completion when quiescent. No re-arm while work or shutdown remains.
uint32_t engine_kill_all(void);
bool engine_quiescent(void);
bool engine_arm(void);
bool engine_arm_at(uint32_t epoch);
bool engine_latched(void);
uint32_t engine_epoch(void);
bool engine_epoch_valid(uint32_t epoch);

// A successful begin MUST be paired with end. One bounded peripheral write
// only. No lock is held across the write. Shutdown is ordered after its end.
bool engine_output_begin(uint32_t epoch);
void engine_output_end(void);

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DATA_OK, DATA_NOT_FOUND, DATA_EXISTS, DATA_INVALID, DATA_BUSY, DATA_IO, DATA_FULL,
    DATA_READ_ONLY, DATA_LIMIT, DATA_RATE, DATA_CANCELLED, DATA_CONFLICT
} data_status_t;

typedef enum { DATA_SEED_DONE, DATA_QRP1_DONE } data_marker_t;

enum {
    DATA_FILE_MAX = 32768, DATA_KV_KEYS = 16, DATA_KV_VALUE_MAX = 1024,
    DATA_KV_TOTAL_MAX = 4096, DATA_KV_KEY_MAX = 32, DATA_SCRIPT_MAX = 32
};

// Start once at boot. Mount, recovery and mutations all run on the same
// internal-RAM task. A failed recovery leaves the service unavailable.
data_status_t data_store_start(void);
bool data_store_ready(void);
// True once this boot mounted DATA, even if journal recovery or later I/O
// failed. This distinguishes a known volume from no successful mount.
// It does not authorize reads or writes. Use data_store_ready() for that.
bool data_store_volume_ready(void);
const char *data_store_reason(void);
const char *data_status_name(data_status_t status);

// Task context only, never safety, WS callbacks or ISR. Relative paths are
// validated against script, library, skill and profile namespaces. A read is
// binary, does not append NUL and never returns a partial value. Revision
// is opaque owner metadata for the journal, not a compare-and-swap token.
// A create-only write returns DATA_EXISTS for live files and deletion
// tombstones alike. Only an explicit replacement can revive a deleted file.
data_status_t data_read(const char *rel, void *buf, size_t cap, size_t *len);
data_status_t data_write(const char *rel, const void *buf, size_t len,
                         uint64_t revision, bool create_only);
#if defined(S31_WAVE4) && S31_WAVE4 == 1
// Synchronous. The DATA owner checks current(ctx) before PREPARE. This
// callback must not wait or submit store work. Neither callback nor ctx is
// retained after return. Cancellation cannot undo an issued PREPARE.
data_status_t data_write_guarded(const char *rel, const void *buf, size_t len,
                                 uint64_t revision, bool create_only,
                                 bool (*current)(void *), void *ctx);
#endif
data_status_t data_delete(const char *rel, uint64_t revision);

// Independent, monotonic. Only late, explicit data_mark() ends a first-run
// sequence. The absence of a default file is never a request to reseed.
data_status_t data_marked(data_marker_t marker, bool *done);
data_status_t data_mark(data_marker_t marker);

data_status_t data_kv_get(uint8_t slot, const char *script, const char *key,
                          void *buf, size_t cap, size_t *len);
data_status_t data_kv_set(uint8_t slot, const char *script, const char *key,
                          const void *buf, size_t len);

// Queue-owned snapshots, no VM or caller buffers retained. Guard and done
// run on the owner and must not wait for the engine, call Lua or submit
// synchronous store work. On true, done is called exactly once, including
// stale/error results. Its value is borrowed only until the callback returns.
// A cancelled call can no longer roll back after PREPARE becomes durable.
typedef bool (*data_kv_guard_t)(uint64_t id);
typedef void (*data_kv_done_t)(uint64_t id, bool ok, const char *value, size_t length);
void data_kv_set_guard(data_kv_guard_t is_current);
bool data_kv_submit(uint64_t id, uint8_t slot, const char *script, const char *key,
                    bool write, const char *value, size_t length, data_kv_done_t done);

#ifdef __cplusplus
}
#endif

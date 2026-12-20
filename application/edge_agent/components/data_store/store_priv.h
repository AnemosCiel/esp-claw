// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "data_store.h"

enum { DS_NAME_CAP = 96, DS_JOURNAL_SIZE = 4096, DS_RATE_MS = 250 };

typedef struct {
    data_kv_guard_t current;
    uint64_t id;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    bool (*file_current)(void *);
    void *ctx;
#endif
} ds_guard_t;

static inline bool ds_active(ds_guard_t guard)
{
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    if (guard.file_current) return guard.file_current(guard.ctx);
#endif
    return !guard.current || guard.current(guard.id);
}

typedef struct {
    uint8_t slot;
    char script[DATA_SCRIPT_MAX + 1];
    char key[DATA_KV_KEY_MAX + 1];
} ds_domain_t;

#ifdef DATA_STORE_TEST
// Tests may stop immediately after a persisted step, leaving the same
// on-disk bytes for recovery. No test entry points are built into firmware.
data_status_t data_test_cut(const char *stage);
data_status_t data_test_reboot(void);
#define DS_CUT(name) data_test_cut(name)
#else
#define DS_CUT(name) DATA_OK
#endif

#define DS_TRY(expr) do { data_status_t ds_result_ = (expr); \
        if (ds_result_ != DATA_OK) return ds_result_; } while (0)

void *ds_alloc(size_t n);
void ds_free(void *memory, size_t n);
data_status_t ds_fault(const char *reason);
uint32_t ds_crc32(const void *data, size_t len);
bool ds_public_path(const char *rel);
bool ds_stem_valid(const char *name, size_t length);
data_status_t ds_recover(void);
data_status_t ds_read(const char *rel, void *buf, size_t cap, size_t *len);
data_status_t ds_update(const char *rel, const void *buf, size_t len, uint64_t revision,
                        bool create_only, bool deleting, ds_guard_t guard);
data_status_t ds_marker(data_marker_t marker, bool set, bool *done);
bool ds_domain_valid(uint8_t slot, const char *script, const char *key);
void ds_kv_reset(void);
data_status_t ds_kv(const ds_domain_t *domain, bool write, void *data, size_t *len,
                    ds_guard_t guard);

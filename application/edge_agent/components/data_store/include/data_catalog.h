// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "data_store.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    DATA_CATALOG_MAX = 72,
    DATA_CATALOG_PATH = 64,
    DATA_CATALOG_SOURCE_MAX = 12288
};

typedef struct {
    char rel[DATA_CATALOG_PATH];
    uint64_t rev;
    size_t size;
    uint32_t crc32;
} data_catalog_entry_t;

typedef struct {
    const char *rel;
    const void *data;
    size_t size;
    uint64_t expected_rev;
    bool deleting;
} data_catalog_edit_t;

// Called on the store owner, must not block or submit store work. Context
// must remain valid through the synchronous return of data_catalog_apply.
typedef bool (*data_catalog_guard_t)(void *ctx);

// One consistent live snapshot, sorted by canonical relative path.
// Allocate entries off-stack. DATA_LIMIT if the array cannot hold the list.
data_status_t data_catalog_list(data_catalog_entry_t *entries, size_t cap,
                                size_t *count, uint64_t *rev);

// expected_rev == 0 reads the latest version. NULL buf with cap == 0 is a
// metadata query. Reads are binary and never return a partial file.
data_status_t data_catalog_read(const char *rel, uint64_t expected_rev,
                                void *buf, size_t cap, data_catalog_entry_t *info);

// expected_rev == 0 explicitly creates an absent file, even after deletion.
// Replacements and deletions require a live file and its exact nonzero rev.
// A delete has NULL data and size 0. Conflict returns DATA_CONFLICT.
// The guard is rechecked before PREPARE. A durable PREPARE is irrevocable.
// new_rev receives the new revision on success.
data_status_t data_catalog_apply(const data_catalog_edit_t *edit,
                                data_catalog_guard_t guard, void *ctx, uint64_t *new_rev);

#ifdef __cplusplus
}
#endif

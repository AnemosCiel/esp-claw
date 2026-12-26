// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "data_catalog.h"
#include "io.h"

// Fixed-width on-disk entries. Unmodified factory/legacy files implicitly
// have revision 1. Tombstones are files, so a delete releases its row.
typedef struct {
    uint64_t rev;
    uint32_t crc;
    uint16_t size;
    uint8_t kind;
    char stem[DATA_SCRIPT_MAX + 1];
} ds_catalog_row_t;

typedef struct {
    uint64_t rev;
    uint32_t count, format;
    ds_catalog_row_t rows[DATA_CATALOG_MAX];
} ds_catalog_index_t;

typedef enum { CAT_LIST, CAT_READ, CAT_APPLY } ds_catalog_op_t;
typedef struct {
    ds_catalog_op_t op;
    size_t count;
    uint64_t rev;
    data_catalog_guard_t guard;
    void *ctx;
    data_catalog_edit_t edit;
    data_catalog_entry_t file;
} ds_catalog_query_t;

bool ds_catalog_path(const char *rel);
void ds_catalog_compact(ds_catalog_index_t *index);
bool ds_catalog_valid(const ds_catalog_index_t *index);
data_status_t ds_catalog_check(const char *rel, bool writing);
data_status_t ds_catalog_change(ds_catalog_index_t *index, const char *rel,
                                ds_sum_t sum, bool deleting, uint64_t revision);
data_status_t ds_catalog_run(ds_catalog_query_t *query, void *bytes, size_t cap);
data_status_t ds_catalog_publish(ds_catalog_query_t *query);
const ds_catalog_index_t *ds_catalog_current(void);

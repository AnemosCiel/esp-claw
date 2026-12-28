// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "store_priv.h"

#define DS_TOMBSTONE "DELETED1\n"

// The platform root has 31 usable bytes. Transaction suffixes stay within
// one FAT long name. No internal helper accepts a caller-provided root.
enum { DS_PATH_CAP = 32 + DS_NAME_CAP + 8 };
typedef struct { uint32_t size, crc; } ds_sum_t;
typedef enum { DS_ABSENT, DS_REGULAR, DS_DIRECTORY, DS_BAD } ds_type_t;

ds_type_t ds_type(const char *path);
typedef data_status_t (*ds_visitor_t)(const char *name, void *ctx);
data_status_t ds_visit(const char *rel, ds_visitor_t visitor, void *ctx);
data_status_t ds_path(const char *rel, char *path, bool create);
data_status_t ds_slot_resume(bool *mirror, unsigned *torn);
data_status_t ds_slot_provision(const char *const *legacy, const char *const *slots, unsigned missing);
data_status_t ds_file_read(const char *path, void *buf, size_t cap, size_t *len);
data_status_t ds_file_sum(const char *path, ds_sum_t *sum, bool *exists);
data_status_t ds_file_write(const char *path, const void *buf, size_t n, bool exclusive);
data_status_t ds_move(const char *from, const char *to);
data_status_t ds_unlink(const char *path);

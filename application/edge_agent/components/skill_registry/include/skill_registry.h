// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "skill_header.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { SKILL_NAME_MAX = 32, SKILL_REGISTRY_MAX = 16 };

typedef struct {
    char name[33];
    uint64_t rev;
    size_t size;
    uint32_t crc32;
} skill_entry_t;

typedef struct {
    skill_kind_t kind;
    const char *name;
    const void *data;
    size_t size;
    uint64_t expected_rev;
    bool deleting;
} skill_edit_t;

// Immutable, NUL-terminated firmware copies. These strings must outlive the service.
typedef struct {
    const char *name;
    const char *source;
} skill_builtin_t;

// Run once after engine and DATA/seed initialization, before opening USB.
const char *skill_registry_init(const skill_builtin_t *builtins, size_t count);
bool skill_registry_builtin(const char *name);

// USB and HTTPS management. Return NULL for success or a stable error identifier.
// cursor=0 starts a page sequence. next=0 ends it. Subsequent pages must
// echo the initial catalog revision. Entries have per-file revisions.
const char *skill_registry_list(skill_kind_t kind, size_t cursor, uint64_t expected_rev,
                                skill_entry_t *entries, size_t cap, size_t *count,
                                size_t *next, uint64_t *rev);
// Full-file binary read. NULL/0 for metadata only. expected_rev=0 selects latest.
const char *skill_registry_read(skill_kind_t kind, const char *name, uint64_t expected_rev,
                                void *buf, size_t cap, skill_entry_t *info);
// expected_rev is zero for creates and the exact file revision for replacements/deletes.
const char *skill_registry_apply(const skill_edit_t *edit, uint32_t epoch, uint64_t *new_rev);

// Rebuild a stored revision and refresh its view without writing DATA again.
const char *skill_registry_compile(skill_kind_t kind, const char *name, uint64_t rev, uint32_t epoch);

typedef struct skill_snapshot skill_snapshot_t;

typedef struct {
    char name[SKILL_NAME_MAX + 1];
    skill_header_t header;
    const char *source;
    size_t size;
    char *tool;
} skill_view_t;

const char *skill_snapshot_library(const skill_snapshot_t *snapshot, const char *name, size_t *size);

// Acquire once per wake. No storage access or compilation on this path.
// Hold a reference for the entire use of the view, including async jobs.
// Updates appear only on the next acquire. A deletion also revokes all old
// views of that name. Recheck live immediately before use and each output.
skill_snapshot_t *skill_registry_acquire(void);
void skill_registry_retain(skill_snapshot_t *snapshot);
void skill_registry_release(skill_snapshot_t *snapshot);
size_t skill_snapshot_count(const skill_snapshot_t *snapshot);
const skill_view_t *skill_snapshot_at(const skill_snapshot_t *snapshot, size_t index);
bool skill_view_live(const skill_view_t *view);

#ifdef __cplusplus
}
#endif

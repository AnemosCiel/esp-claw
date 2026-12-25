// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "skill_manifest.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    SKILL_BUILTIN_MAX = 8,
#else
    SKILL_BUILTIN_MAX = 6,
#endif
    SKILL_USER_MAX = 5, SKILL_REGISTRY_MAX = SKILL_BUILTIN_MAX + SKILL_USER_MAX,
};

typedef enum { SKILL_SCRIPT, SKILL_LIB, SKILL_MANIFEST } skill_kind_t;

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
    const char *manifest;
} skill_builtin_t;

// Run once after engine and DATA/seed initialization, before opening USB.
// Only a missing volume enables the firmware fallback. A mounted volume is
// authoritative, including missing, invalid and tombstoned pairs.
const char *skill_registry_init(const skill_builtin_t *builtins, size_t count);

// Control worker only. Return NULL for success or a stable error identifier.
// cursor=0 starts a page sequence. next=0 ends it. Subsequent pages must
// echo the initial catalog revision. Entries have per-file revisions.
const char *skill_registry_list(skill_kind_t kind, size_t cursor, uint64_t expected_rev,
                                skill_entry_t *entries, size_t cap, size_t *count,
                                size_t *next, uint64_t *rev);
// Full-file binary read. NULL/0 for metadata only. expected_rev=0 selects latest.
const char *skill_registry_read(skill_kind_t kind, const char *name, uint64_t expected_rev,
                                void *buf, size_t cap, skill_entry_t *info);
// A create must pass expected_rev=0. Overwrites and deletes require the exact
// current file revision. Supply one edit or a same-name script+manifest pair.
// Deleting a paired script requires both delete edits with their revisions.
// Capture epoch at upload begin.
const char *skill_registry_apply(const skill_edit_t *edits, size_t count,
                                 uint32_t epoch, uint64_t *new_rev);

typedef struct skill_snapshot skill_snapshot_t;

typedef struct {
    const skill_manifest_t *manifest;
    const char *source;
    size_t size;
    // Indices correspond to the deduplicated libraries in the manifest.
    const char *libraries[4];
    size_t library_sizes[4];
} skill_view_t;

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

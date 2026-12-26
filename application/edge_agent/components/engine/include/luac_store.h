// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "engine.h"
#include "skill_header.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { LUAC_MAX_BYTES = 16 * 1024, LUAC_SLOTS = 80 };
typedef struct {
    char name[ENGINE_SCRIPT_MAX + 1];
    uint8_t kind;
    uint16_t bc_len;
    uint32_t src_crc32, bc_crc32;
} luac_info_t;

typedef struct {
    size_t entries, used_bytes, total_bytes;
} luac_stats_t;

// Initialize once before publishing the first skill snapshot. DATA is authoritative.
bool luac_store_init(void);
bool luac_available(void);
const char *luac_compile_and_store(skill_kind_t kind, const char *name, const char *src,
                                   size_t src_len, size_t *out_bc_bytes);
// NULL/0 is a metadata lookup against the CRC-checked index.
bool luac_load(skill_kind_t kind, const char *name, uint32_t expected_src_crc32,
               void *out_buf, size_t cap, size_t *out_len);
bool luac_delete(skill_kind_t kind, const char *name);
luac_stats_t luac_stats(void);
size_t luac_list(luac_info_t *items, size_t cap);

// Prepare before DATA commit, publish only after success. Caller frees data.
typedef struct {
    uint8_t *data;
    size_t size;
    uint32_t src_crc32;
} luac_chunk_t;
const char *luac_prepare(uint32_t epoch, const char *src, size_t len, luac_chunk_t *chunk);
const char *luac_store(skill_kind_t kind, const char *name, const luac_chunk_t *chunk);
uint32_t luac_source_crc(const char *src, size_t len);
// A miss leaves the Lua stack unchanged. Otherwise return the Lua load status.
enum { LUAC_MISS = -1 };
int luac_load_binary(lua_State *L, skill_kind_t kind, const char *name, uint32_t sum);
int luac_load_chunk(lua_State *L, skill_kind_t kind, const char *name, const char *src, size_t len);

#ifdef __cplusplus
}
#endif

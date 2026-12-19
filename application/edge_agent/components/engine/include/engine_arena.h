// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_MULTI_HEAP)
#include "multi_heap.h"
#endif
#ifdef ENGINE_HOST_MULTI_HEAP
void engine_host_arena_cleanup(multi_heap_handle_t heap, size_t capacity);
#endif

// Private allocator shared by the three VM owners. On IDF one contiguous
// region includes TLSF metadata, fragmentation and any realloc scratch space.
// No heap lock is needed: the owner hands off a lane only after preparation.
// The Host engine test can use IDF's real multi_heap and TLSF on libc memory.
typedef struct {
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_MULTI_HEAP)
    multi_heap_handle_t heap;
    void *region;
#ifdef ENGINE_HOST_MULTI_HEAP
    size_t capacity;
#endif
#else
    unsigned char unused;
#endif
} engine_arena_t;

static inline bool engine_arena_open(engine_arena_t *arena, size_t bytes)
{
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_MULTI_HEAP)
#ifdef ESP_PLATFORM
    arena->region = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    // IDF 6.1 TLSF computes control->size for 4-byte pointers. With an odd
    // first-level bitmap count the 64-bit block table would overlap the pool
    // by 4 bytes. Include the multi_heap prefix in the Host backing store
    // for 64 KiB only. The extra TLSF bucket costs more than this prefix.
    // The logical VM quota remains unchanged. ESP uses no Host adjustment.
    if (sizeof(void *) == 8 && bytes == 64 * 1024) bytes += 5 * sizeof(void *);
    arena->capacity = bytes;
    arena->region = malloc(bytes);
#endif
    if (!arena->region) return false;
    arena->heap = multi_heap_register(arena->region, bytes);
    if (!arena->heap) {
        free(arena->region);
        arena->region = NULL;
        return false;
    }
#else
    (void)arena;
    (void)bytes;
#endif
    return true;
}

static inline void *engine_arena_resize(engine_arena_t *arena, void *ptr, size_t bytes)
{
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_MULTI_HEAP)
#ifdef ENGINE_HOST_MULTI_HEAP
    // IDF TLSF aligns to 4 bytes. Round Host objects up for 64-bit pointers.
    bytes = (bytes + sizeof(void *) - 1) & ~(sizeof(void *) - 1);
#endif
    return multi_heap_realloc(arena->heap, ptr, bytes);
#else
    (void)arena;
    return realloc(ptr, bytes);
#endif
}

static inline void engine_arena_free(engine_arena_t *arena, void *ptr)
{
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_MULTI_HEAP)
    if (ptr) multi_heap_free(arena->heap, ptr);
#else
    (void)arena;
    free(ptr);
#endif
}

static inline void engine_arena_close(engine_arena_t *arena)
{
#if defined(ESP_PLATFORM) || defined(ENGINE_HOST_MULTI_HEAP)
#ifdef ENGINE_HOST_MULTI_HEAP
    if (arena->heap) engine_host_arena_cleanup(arena->heap, arena->capacity);
#endif
    free(arena->region);
    *arena = (engine_arena_t){0};
#else
    (void)arena;
#endif
}

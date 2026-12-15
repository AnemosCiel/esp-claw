/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { MALLOC_CAP_8BIT = 1, MALLOC_CAP_INTERNAL = 2, MALLOC_CAP_SPIRAM = 4 };
typedef struct {
    size_t total_free_bytes;
    size_t minimum_free_bytes;
    size_t largest_free_block;
} multi_heap_info_t;

void heap_caps_get_info(multi_heap_info_t *stats, uint32_t caps);
size_t heap_caps_get_total_size(uint32_t caps);

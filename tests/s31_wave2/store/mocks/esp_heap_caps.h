// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdlib.h>
enum { MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2, MALLOC_CAP_SPIRAM = 4 };
void *heap_caps_calloc(size_t count, size_t size, unsigned flags);
#define heap_caps_free free

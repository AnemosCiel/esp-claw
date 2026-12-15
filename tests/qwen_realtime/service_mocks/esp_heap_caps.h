/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stddef.h>

enum { MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2, MALLOC_CAP_SPIRAM = 4 };
static inline size_t heap_caps_get_free_size(unsigned caps)
{
    (void)caps;
    return 0;
}

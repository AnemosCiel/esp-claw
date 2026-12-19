// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <assert.h>
typedef int StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *s) { return s; }
static inline int xSemaphoreTake(SemaphoreHandle_t s, int ticks)
{
    assert(!*s && ticks > 0);
    return *s = 1;
}
static inline void xSemaphoreGive(SemaphoreHandle_t s) { assert(*s); *s = 0; }

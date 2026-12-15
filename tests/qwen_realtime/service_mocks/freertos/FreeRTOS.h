/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stddef.h>

typedef unsigned portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
void portENTER_CRITICAL(portMUX_TYPE *lock);
void portEXIT_CRITICAL(portMUX_TYPE *lock);

// The IDF libc supplies strlcpy. Use a separate name on hosts that supply it too.
#define strlcpy test_strlcpy
size_t test_strlcpy(char *dest, const char *src, size_t size);

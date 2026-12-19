// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>

// Once after NVS and Board Manager, before network or console consumers.
void s31_runtime_init(void);

// For the authorized physical adapter only. Returns false for file commands.
// Called on the command worker with space for at least 192 bytes of JSON.
bool s31_runtime_command(const char *line, char *out, size_t cap);

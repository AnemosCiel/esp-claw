// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>

enum {
    CTRL_LINE_MAX = 4096, CTRL_BODY_MAX = 8192, CTRL_ID_MAX = 48, CTRL_COMMAND_MAX = 2176
};

typedef struct {
    char id[CTRL_ID_MAX + 1];
    char command[CTRL_COMMAND_MAX + 1]; // Empty only for device.info.
} ctrl_request_t;

// No dynamic allocation, locks or recursion on the high-priority RX path.
const char *ctrl_wire_decode(const char *line, size_t len, ctrl_request_t *req);

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>
#include "qr_script_store.h"

// One zero-initialized instance per connection. Clear on disconnect or timeout.
typedef struct {
    size_t length, used;
    uint32_t crc;
    bool library;
    char name[QR_SCRIPT_NAME_MAX + 1];
    char source[QR_SCRIPT_MAX];
    uint32_t epoch;
    uint64_t expected_rev;
} lua_upload_t;

// Consumes a mutable command without line endings. NULL means result contains JSON.
const char *lua_command(lua_upload_t *upload, char *line, const char *(*workspace)(const char **root),
                        char *result, size_t cap);

// Control worker only. Capture epoch at request admission. Wave 3 ignores workspace.
const char *lua_command_at(uint32_t epoch, lua_upload_t *upload, char *line,
                           const char *(*workspace)(const char **root), char *result, size_t cap);

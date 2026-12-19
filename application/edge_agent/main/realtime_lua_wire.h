// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_script_store.h"

enum { LUA_WIRE_LINE = 128 };

// Owned by the USB task. BEGIN only stages data, END validates before saving.
typedef struct {
    char token[9], stem[QR_SCRIPT_NAME_MAX + 1];
    bool library;
    size_t used;
    char source[QR_SCRIPT_MAX];
} lua_wire_t;

// Zero initialize w. Input and output are single lines without line endings.
void lua_wire_line(lua_wire_t *w, char *line, const char *(*workspace)(const char **root),
                   bool (*send)(const char *line));

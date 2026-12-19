// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *name;
    enum { QR_LUA_INT, QR_LUA_STRING, QR_LUA_BOOL } type;
    int32_t number;
    const char *text;
} qr_lua_arg_t;

typedef struct {
    char text[193];
    bool set_light;
    uint8_t red, green, blue;
    size_t peak_bytes;
} qr_lua_result_t;

// Called on the serial voice worker with up to four validated scalar arguments.
// NULL means success. Commit a staged light change only under the engine
// output barrier for the job's original epoch.
const char *qr_lua_run(const char *source, size_t length, const qr_lua_arg_t *args,
                       size_t count, bool allow_light, qr_lua_result_t *out);

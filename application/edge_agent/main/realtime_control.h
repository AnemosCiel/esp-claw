// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "realtime_lua_commands.h"

typedef enum {
    CONTROL_USB, CONTROL_UART, CONTROL_BLE, CONTROL_ETHERNET, CONTROL_WIFI
} control_transport_t;

typedef bool (*control_send_t)(void *ctx, const char *data, size_t len);

typedef struct {
    const char *device_code;
    const char *(*workspace)(const char **root);
    control_send_t send;
    void *ctx;
    // Optional pair for adapters that share storage across concurrent sessions.
    bool (*lock)(void);
    void (*unlock)(void);
    // Installed by the physical USB adapter. Called before the file backend.
    // A handled command supplies a complete result object, including on error.
    bool (*runtime)(const char *command, char *result, size_t cap);
} control_ops_t;

enum { CONTROL_REQUEST_MAX = 4096, CONTROL_RESPONSE_MAX = 8192,
       CONTROL_COMMAND_MAX = 2176, CONTROL_TIMEOUT_MS = 10000 };

// One owner per connection. Without lock hooks the owner serializes shared
// workspace access. The device code and callback context must outlive the session.
typedef struct {
    control_ops_t ops;
    control_transport_t transport;
    uint32_t last_ms;
    size_t used;
    const char *discard;
    lua_upload_t upload;
    char input[CONTROL_REQUEST_MAX + 1];
    char output[CONTROL_RESPONSE_MAX + 2];
} control_session_t;

// Authorization is supplied by the trusted adapter, never by wire data.
bool control_open(control_session_t *s, control_transport_t transport, bool authorized,
                  const control_ops_t *ops);
// Feed arbitrary chunks, or NULL/0 for an idle tick. False means link failure
// or misuse. A protocol error is reported in-band. send consumes a full line.
bool control_feed(control_session_t *s, const void *data, size_t len, uint32_t now_ms);
void control_close(control_session_t *s);

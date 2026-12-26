// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Low four bits identify the adapter, upper bits a particular connection.
enum { CLI_ALL, CLI_UART, CLI_USB, CLI_TCP, CLI_WS, CLI_WEB, CLI_SERVER, CLI_LINE_MAX = 4096 };
typedef void (*claw_cli_send_fn)(uint32_t source, const char *json);
static inline unsigned claw_cli_kind(uint32_t source) { return source & 15u; }
static inline uint32_t claw_cli_route(unsigned kind, unsigned session) { return (session << 4) | kind; }

void claw_cli_init(esp_err_t (*restart)(void));
void claw_cli_start(void);
void claw_cli_bind(unsigned kind, claw_cli_send_fn send);
uint32_t claw_cli_connect(unsigned kind);
void claw_cli_disconnect(uint32_t source);
bool claw_cli_recognizes(const char *line);
// Async adapters copy a complete line. The HTTPS adapter owns its synchronous reply.
bool claw_cli_submit(uint32_t source, const char *line, size_t len);
cJSON *claw_cli_dispatch(uint32_t source, char *line, claw_cli_send_fn reply_cb);
cJSON *claw_cli_events(uint64_t since);
cJSON *claw_cli_pins(void);
cJSON *claw_cli_pin_reset(void);
cJSON *claw_cli_bytecode(void);
cJSON *claw_cli_server(const cJSON *update);

#ifdef __cplusplus
}
#endif

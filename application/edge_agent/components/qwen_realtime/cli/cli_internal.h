// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "claw_cli.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

cJSON *cli_error(const char *error);
cJSON *cli_ok(void);
cJSON *cli_enqueue(uint32_t source, const char *topic, const char *payload);
void cli_msgq_init(void);
bool cli_event(uint32_t source, const char *json);
char *cli_word(char **input);
bool cli_number(const char *value, unsigned *out);
cJSON *cli_output(const char *text);
cJSON *cli_json(cJSON *value);
cJSON *cli_files(uint32_t source, const char *cmd, char *args);
void cli_eth_start(void);
cJSON *cli_eth_info(void);
bool cli_has_ip(void);
void cli_server_init(void);
void cli_transport_init(void);
void cli_server_task(void *arg);

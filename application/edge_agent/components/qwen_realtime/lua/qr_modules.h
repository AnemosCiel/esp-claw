// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "claw_lua_api.h"

void qr_modules_register(void);
int qr_open_net(lua_State *L);
int qr_open_fs(lua_State *L);
int qr_open_gpio(lua_State *L);
int qr_open_pwm(lua_State *L);
void qr_gpio_safe_off(void);

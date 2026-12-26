// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "claw_lua_api.h"

void qr_modules_register(void);
int qr_open_cli(lua_State *L);
int qr_open_net(lua_State *L);
int qr_open_fs(lua_State *L);
int qr_open_pin(lua_State *L);
int qr_open_gpio(lua_State *L);
int qr_open_pwm(lua_State *L);
int qr_open_adc(lua_State *L);
int qr_open_i2c(lua_State *L);
int qr_open_spi(lua_State *L);
int qr_open_uart(lua_State *L);
int qr_open_rmt(lua_State *L);
int qr_open_pcnt(lua_State *L);
int qr_open_can(lua_State *L);
void qr_pins_init(void);
bool qr_gpio_safe_off(void);

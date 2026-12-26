// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <limits.h>
#include "esp_err.h"
#include "qr_modules.h"
#include "board_profile.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lua.h"
#include "lauxlib.h"

typedef enum {
    HW_NONE, HW_GPIO, HW_PWM, HW_ADC, HW_I2C, HW_SPI, HW_UART, HW_RMT, HW_PCNT, HW_CAN
} hw_owner_t;

typedef struct {
    int pin;
    const char *mode;
} hw_pad_t;

typedef struct hw_device {
    hw_owner_t owner;
    int id, lane;
    uint32_t run;
    char script[33];
    esp_err_t (*close)(struct hw_device *);
} hw_device_t;

// Each driver embeds hw_device_t first. A bus owns all its pads as one unit.
hw_device_t *hw_claim(lua_State *L, hw_owner_t owner, int id, const hw_pad_t *pads,
                      size_t count, size_t bytes, esp_err_t (*close)(hw_device_t *));
hw_device_t *hw_at(int pin);
hw_device_t *hw_get(lua_State *L, hw_owner_t owner, int id);
int hw_free_id(lua_State *L, hw_owner_t owner, int count);
int hw_ready(lua_State *L, hw_device_t *dev, esp_err_t result);
int hw_result(lua_State *L, esp_err_t result);
int hw_module(lua_State *L, hw_owner_t owner, const luaL_Reg *methods);
int hw_poll_method(lua_State *L, const char *name, lua_CFunction fn, int timeout_arg);
int hw_pin(lua_State *L, int index);
int hw_number(lua_State *L, int index, int min, int max);
int hw_option(lua_State *L, int index, int def, int min, int max);
int hw_field(lua_State *L, const char *key, int def, int min, int max);
int hw_pin_field(lua_State *L, const char *key, bool optional);
int64_t hw_until(lua_State *L, int index);
TickType_t hw_ticks(int64_t until);
bool hw_receive(lua_State *L, QueueHandle_t queue, void *item, int64_t until);

static inline void hw_account(lua_State *L, int64_t start)
{
    claw_lua_context(L)->io_us += esp_timer_get_time() - start;
}

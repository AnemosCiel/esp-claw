// SPDX-License-Identifier: Apache-2.0
#include "claw_pin_mgr.h"
#include "qr_hw.h"

#include <string.h>
#include <stdlib.h>
#include "driver/gpio.h"
#include "engine.h"
#include "freertos/semphr.h"

static const char *const owners[] = {
    "NONE", "GPIO", "PWM", "ADC", "I2C", "SPI", "UART", "RMT", "PCNT", "CAN"
};
static struct {
    hw_device_t *device;
    const char *mode;
} pads[SOC_GPIO_PIN_COUNT];
static SemaphoreHandle_t lock;

_Static_assert(__builtin_popcountll(BOARD_GPIO_USER_MASK) + 1 == CLAW_PIN_COUNT, "J2 + BOOT");
_Static_assert(sizeof(((hw_device_t *)0)->script) == ENGINE_SCRIPT_MAX + 1, "script name");

void qr_pins_init(void)
{
    lock = xSemaphoreCreateMutex();
    if (!lock) abort();
}

int hw_number(lua_State *L, int index, int min, int max)
{
    lua_Integer v = luaL_checkinteger(L, index);
    luaL_argcheck(L, v >= min && v <= max, index, "out of range");
    return (int)v;
}

int hw_option(lua_State *L, int index, int def, int min, int max)
{
    return lua_isnoneornil(L, index) ? def : hw_number(L, index, min, max);
}

int hw_field(lua_State *L, const char *key, int def, int min, int max)
{
    lua_getfield(L, 2, key);
    int value = hw_option(L, -1, def, min, max);
    lua_pop(L, 1);
    return value;
}

static bool exposed(int pin)
{
    return board_gpio_user_allowed(pin) || pin == BOARD_GPIO_BOOT;
}

int hw_pin(lua_State *L, int index)
{
    lua_Integer pin = luaL_checkinteger(L, index);
    if (pin < 0 || pin >= SOC_GPIO_PIN_COUNT || !exposed(pin)) luaL_error(L, "pin_denied");
    return (int)pin;
}

int hw_pin_field(lua_State *L, const char *key, bool optional)
{
    lua_getfield(L, 2, key);
    int pin = optional && lua_isnil(L, -1) ? -1 : hw_pin(L, -1);
    lua_pop(L, 1);
    return pin;
}

static bool by_bus(hw_owner_t owner)
{
    return owner == HW_I2C || owner == HW_SPI || owner == HW_UART ||
           owner == HW_PCNT || owner == HW_CAN;
}

hw_device_t *hw_at(int pin)
{
    return pads[pin].device;
}

static hw_device_t *hw_find(hw_owner_t owner, int id)
{
    for (int i = 0; i < SOC_GPIO_PIN_COUNT; ++i) {
        hw_device_t *d = pads[i].device;
        if (d && d->owner == owner && d->id == id) return d;
    }
    return NULL;
}

int hw_free_id(lua_State *L, hw_owner_t owner, int count)
{
    for (int id = 0; id < count; ++id)
        if (!hw_find(owner, id)) return id;
    return luaL_error(L, "pin_busy");
}

hw_device_t *hw_get(lua_State *L, hw_owner_t owner, int id)
{
    if (!by_bus(owner) && owner != HW_GPIO && id == BOARD_GPIO_BOOT) luaL_error(L, "pin_denied");
    hw_device_t *d = by_bus(owner) ? hw_find(owner, id) : hw_at(id);
    if (!d) luaL_error(L, "not_initialized");
    if (d->owner != owner) luaL_error(L, "pin_busy");
    return d;
}

static void abort_pins(uint32_t run);

hw_device_t *hw_claim(lua_State *L, hw_owner_t owner, int id, const hw_pad_t *pins,
                      size_t count, size_t bytes, esp_err_t (*close)(hw_device_t *))
{
    for (size_t i = 0; i < count; ++i) {
        int pin = pins[i].pin;
        if (pin == -1) continue; // Omitted optional SPI/PCNT line.
        if (!board_gpio_user_allowed(pin) &&
            !(owner == HW_GPIO && pin == BOARD_GPIO_BOOT && !strcmp(pins[i].mode, "in")))
            luaL_error(L, "pin_denied");
        if (pads[pin].device) luaL_error(L, "pin_busy");
        for (size_t j = 0; j < i; ++j)
            if (pins[j].pin == pin) luaL_error(L, "pin_busy");
    }
    if (hw_find(owner, id)) luaL_error(L, "pin_busy");
    hw_device_t *d = calloc(1, bytes);
    if (!d) luaL_error(L, "memory");
    claw_lua_context_t *ctx = claw_lua_context(L);
    if (!ctx->abort_pins) {
        static uint32_t next_run; // Serialized by the hardware mutex.
        ctx->pin_run = ++next_run;
        ctx->abort_pins = abort_pins;
    }
    *d = (hw_device_t){.owner = owner, .id = id, .lane = ctx->lane, .run = ctx->pin_run, .close = close};
    strlcpy(d->script, ctx->script, sizeof(d->script));
    for (size_t i = 0; i < count; ++i) {
        int pin = pins[i].pin;
        if (pin < 0) continue;
        pads[pin].device = d;
        pads[pin].mode = pins[i].mode;
    }
    return d;
}

static esp_err_t release(hw_device_t *d)
{
    if (!d) return ESP_OK;
    esp_err_t err = d->close(d);
    if (err != ESP_OK) return err;
    for (int pin = 0; pin < SOC_GPIO_PIN_COUNT; ++pin) {
        if (pads[pin].device != d) continue;
        gpio_reset_pin(pin);
        // IDF reset enables a pull-up. Leave J2 floating and BOOT at its default pull-up.
        if (pin != BOARD_GPIO_BOOT) gpio_set_pull_mode(pin, GPIO_FLOATING);
        pads[pin].device = NULL;
        pads[pin].mode = NULL;
    }
    free(d);
    return ESP_OK;
}

// Successful one-shot scripts intentionally leave their outputs configured.
static void abort_pins(uint32_t run)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < SOC_GPIO_PIN_COUNT; ++i) {
        hw_device_t *d = pads[i].device;
        if (d && d->run == run) release(d);
    }
    xSemaphoreGive(lock);
}

static bool reset_all(void)
{
    bool ok = true;
    for (int i = 0; i < SOC_GPIO_PIN_COUNT; ++i)
        if (pads[i].device && release(pads[i].device) != ESP_OK) ok = false;
    return ok;
}

bool qr_gpio_safe_off(void)
{
    if (!lock) return true;
    // The safety worker retries after an in-flight call sees its epoch cancelled.
    if (xSemaphoreTake(lock, 0) != pdTRUE) return false;
    bool safe = reset_all();
    xSemaphoreGive(lock);
    return safe;
}

static claw_pin_info_t describe(int pin)
{
    hw_device_t *d = pads[pin].device;
    claw_pin_info_t info = {
        .pin = pin, .id = d ? d->id : -1, .lane = d ? d->lane : -1,
        .owner = owners[d ? d->owner : HW_NONE], .mode = d ? pads[pin].mode : "none",
        .adc_ch = pin >= 42 && pin <= 49 ? pin - 42 : -1,
    };
    if (d) strlcpy(info.script, d->script, sizeof(info.script));
    return info;
}

size_t claw_pin_mgr_snapshot(claw_pin_info_t *out, size_t capacity)
{
    if (!out || !lock) return 0;
    size_t n = 0;
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < SOC_GPIO_PIN_COUNT && n < capacity; ++i)
        if (exposed(i)) out[n++] = describe(i);
    xSemaphoreGive(lock);
    return n;
}

static int list(lua_State *L)
{
    int n = 0;
    lua_createtable(L, CLAW_PIN_COUNT, 0);
    for (int i = 0; i < SOC_GPIO_PIN_COUNT; ++i) {
        if (!exposed(i)) continue;
        claw_pin_info_t p = describe(i);
        lua_createtable(L, 0, 7);
        lua_pushinteger(L, i); lua_setfield(L, -2, "pin");
        lua_pushstring(L, p.owner); lua_setfield(L, -2, "owner");
        lua_pushstring(L, p.mode); lua_setfield(L, -2, "mode");
        if (p.adc_ch >= 0) {
            lua_pushinteger(L, p.adc_ch); lua_setfield(L, -2, "adc_ch");
        }
        if (p.id >= 0) {
            lua_pushinteger(L, p.id); lua_setfield(L, -2, "id");
            lua_pushinteger(L, p.lane); lua_setfield(L, -2, "lane");
            lua_pushstring(L, p.script); lua_setfield(L, -2, "script");
        }
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

int hw_result(lua_State *L, esp_err_t err)
{
    if (err == ESP_OK) {
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushnil(L);
    lua_pushstring(L, esp_err_to_name(err));
    return 2;
}

int hw_ready(lua_State *L, hw_device_t *dev, esp_err_t err)
{
    if (err != ESP_OK) release(dev);
    return hw_result(L, err);
}

static int deinit(lua_State *L)
{
    hw_owner_t owner = lua_tointeger(L, lua_upvalueindex(1));
    hw_device_t *d;
    if (by_bus(owner)) {
        int id = hw_number(L, 1, 0, INT_MAX);
        if (!id && (owner == HW_I2C || owner == HW_UART)) return luaL_error(L, "pin_denied");
        d = hw_find(owner, id);
        if (!d) return luaL_error(L, "not_initialized");
    } else {
        d = pads[hw_pin(L, 1)].device;
        if (d && owner != HW_NONE && d->owner != owner) return luaL_error(L, "pin_busy");
    }
    int64_t start = esp_timer_get_time();
    esp_err_t err = release(d);
    hw_account(L, start);
    return hw_result(L, err);
}

static int reset(lua_State *L)
{
    return hw_result(L, reset_all() ? ESP_OK : ESP_FAIL);
}

int64_t hw_until(lua_State *L, int index)
{
    int ms = hw_option(L, index, 0, 0, INT_MAX);
    int64_t until = esp_timer_get_time() + 1000LL * ms;
    int64_t deadline = claw_lua_context(L)->deadline_us;
    return deadline && deadline < until ? deadline : until;
}

TickType_t hw_ticks(int64_t until)
{
    int64_t left = until - esp_timer_get_time();
    if (left <= 0) return 0;
    // Keep explicit long polls cancellable on Kill-All.
    return pdMS_TO_TICKS(left < 20000 ? left / 1000 : 20) + 1;
}

bool hw_receive(lua_State *L, QueueHandle_t queue, void *item, int64_t until)
{
    int64_t start = esp_timer_get_time();
    bool got;
    do {
        got = xQueueReceive(queue, item, hw_ticks(until)) == pdTRUE;
    } while (!got && esp_timer_get_time() < until && claw_lua_current(claw_lua_context(L)));
    hw_account(L, start);
    return got;
}

// One protected call per hardware operation. Keep the arguments on the Lua
// stack so Fleet can yield between nonblocking polls without retaining a driver
// pointer or mutex while another script (or Kill-All) can release the pins.
static int invoke_step(lua_State *L, int status, lua_KContext poll)
{
    claw_lua_context_t *ctx = claw_lua_context(L);
    int base = lua_gettop(L), nargs = base - (poll != 0);
    luaL_checkstack(L, nargs + 1, NULL);
    int64_t start = esp_timer_get_time();
    TickType_t wait = ctx->mode == CLAW_FLEET ? 0 : pdMS_TO_TICKS(20) + 1;
    while (xSemaphoreTake(lock, wait) != pdTRUE) {
        if (!claw_lua_current(ctx)) return luaL_error(L, "cancelled");
        if (!wait) return lua_yieldk(L, 0, poll, invoke_step);
    }
    hw_account(L, start);
    if (!claw_lua_current(ctx)) {
        xSemaphoreGive(lock);
        return luaL_error(L, "cancelled");
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    for (int i = 1; i <= nargs; ++i) lua_pushvalue(L, i);
    int rc = lua_pcall(L, nargs, LUA_MULTRET, 0);
    xSemaphoreGive(lock);
    if (rc != LUA_OK) return lua_error(L);
    int results = lua_gettop(L) - base;
    if (poll && results == 1 && (lua_isnil(L, -1) ||
        (lua_type(L, -1) == LUA_TSTRING && !lua_rawlen(L, -1))) &&
        esp_timer_get_time() < *(int64_t *)lua_touserdata(L, base)) {
        lua_pop(L, 1);
        return lua_yieldk(L, 0, poll, invoke_step);
    }
    return results;
}

static int invoke(lua_State *L)
{
    return invoke_step(L, 0, 0);
}

static int fleet_poll(lua_State *L)
{
    int index = lua_tointeger(L, lua_upvalueindex(2));
    int64_t until = hw_until(L, index);
    lua_settop(L, index - 1);
    // Lua integers are 32-bit on S31. Keep the full monotonic deadline across yields.
    *(int64_t *)lua_newuserdatauv(L, sizeof(int64_t), 0) = until;
    return invoke_step(L, 0, 1);
}

int hw_poll_method(lua_State *L, const char *name, lua_CFunction fn, int timeout_arg)
{
    lua_pushcfunction(L, fn);
    if (claw_lua_context(L)->mode == CLAW_FLEET) {
        lua_pushinteger(L, timeout_arg);
        lua_pushcclosure(L, fleet_poll, 2);
    } else {
        lua_pushcclosure(L, invoke, 1);
    }
    lua_setfield(L, -2, name);
    return 1;
}

int hw_module(lua_State *L, hw_owner_t owner, const luaL_Reg *methods)
{
    lua_newtable(L);
    for (; methods->name; ++methods) {
        lua_pushcfunction(L, methods->func);
        lua_pushcclosure(L, invoke, 1);
        lua_setfield(L, -2, methods->name);
    }
    lua_pushinteger(L, owner);
    lua_pushcclosure(L, deinit, 1);
    lua_pushcclosure(L, invoke, 1);
    lua_setfield(L, -2, "deinit");
    return 1;
}

int qr_open_pin(lua_State *L)
{
    static const luaL_Reg methods[] = {{"list", list}, {"reset_all", reset}, {NULL, NULL}};
    return hw_module(L, HW_NONE, methods);
}

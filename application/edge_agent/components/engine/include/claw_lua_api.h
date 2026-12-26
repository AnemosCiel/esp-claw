// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct lua_State lua_State;
struct cJSON;
enum {
    CLAW_VOICE = 1, CLAW_FLEET = 2, CLAW_BOTH = CLAW_VOICE | CLAW_FLEET,
    CLAW_LED = 1u, CLAW_AUDIO = 2u, CLAW_TIMER = 4u, CLAW_KV = 8u,
    CLAW_NET = 16u, CLAW_FS = 32u, CLAW_GPIO = 64u, CLAW_PWM = 128u,
    CLAW_ADC = 256u, CLAW_I2C = 512u, CLAW_SPI = 1024u, CLAW_UART = 2048u,
    CLAW_RMT = 4096u, CLAW_PCNT = 8192u, CLAW_CAN = 16384u, CLAW_CAP_COUNT = 15,
    CLAW_HARDWARE = CLAW_GPIO | CLAW_PWM | CLAW_ADC | CLAW_I2C | CLAW_SPI |
                    CLAW_UART | CLAW_RMT | CLAW_PCNT | CLAW_CAN
};
extern const char *const claw_cap_names[CLAW_CAP_COUNT];

typedef struct {
    const char *name;
    unsigned cap_bit, mode_mask;
    int (*open_fn)(lua_State *L);  // Lua opener returning a module on the stack.
} claw_lua_module_t;

// Register once at boot, before starting any Lua VM. Names have static lifetime.
bool claw_lua_register(const claw_lua_module_t *modules, size_t count);

typedef struct {
    const char *script;
    uint32_t epoch;
    unsigned mode, grants;
    int lane; // Fleet lane, -1 for Voice.
    uint32_t pin_run; // Set on first claim. A lane or script name can be reused.
    void (*abort_pins)(uint32_t run);
    bool (*current)(void *ctx);
    void *ctx;
    int64_t deadline_us;
    int64_t io_us;
    const char *(*library)(void *ctx, const char *name, size_t *len);
    void (*log)(void *ctx, const char *line);
} claw_lua_context_t;

void claw_lua_bind(lua_State *L, claw_lua_context_t *ctx);
claw_lua_context_t *claw_lua_context(lua_State *L);
bool claw_lua_current(const claw_lua_context_t *ctx);
int claw_lua_sleep_ms(lua_State *L);
void claw_lua_register_core(void);
void claw_lua_push_json(lua_State *L, const struct cJSON *value);

#ifdef __cplusplus
}
#endif

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_bit_defs.h"
#include "soc/soc_caps.h"

// ESP32-S31-Function-CoreBoard-1 v1.0. Pure declarations, no driver setup.
#define BOARD_PROFILE_ID "esp32_s31_coreboard1"
#define BOARD_I2C_PORT 0
#define BOARD_I2C_SDA 51
#define BOARD_I2C_SCL 50
#define BOARD_ES8311_ADDR 0x18  // 7-bit, codec is an I2S slave.
#define BOARD_I2S_PORT 0
#define BOARD_I2S_MCLK 52
#define BOARD_I2S_BCLK 53
#define BOARD_I2S_WS 55
#define BOARD_I2S_DOUT 56
#define BOARD_I2S_DIN 54
#define BOARD_PA_GPIO 57       // NS4150B, active high.
#define BOARD_RGB_PERIPH "rmt_tx"
#define BOARD_RGB_GPIO 60
#define BOARD_RGB_RESOLUTION_HZ 10000000

// CoreBoard-1 J2. BOOT is separately admitted for plain input only.
#define BOARD_GPIO_BOOT 61
#define BOARD_GPIO_USER_MASK (0x1FULL | (0x3FULL << 20) | (0x3FULL << 35) | (0xFFULL << 42))
// RGMII 5..19, memory/USB 26..34 and 41, audio 50..57, UART0 58/59, RGB 60.
#define BOARD_GPIO_RESERVED_MASK ((0x7FFFULL << 5) | (0x1FFULL << 26) | (1ULL << 41) | (0x7FFULL << 50))
#define BOARD_GPIO_OWNED_MASK ((1ULL << BOARD_I2C_SDA) | (1ULL << BOARD_I2C_SCL) | \
    (1ULL << BOARD_I2S_MCLK) | (1ULL << BOARD_I2S_BCLK) | (1ULL << BOARD_I2S_WS) | \
    (1ULL << BOARD_I2S_DOUT) | (1ULL << BOARD_I2S_DIN) | (1ULL << BOARD_PA_GPIO) | (1ULL << BOARD_RGB_GPIO))
#define BOARD_GPIO_LOCKED_MASK (BOARD_GPIO_RESERVED_MASK | BOARD_GPIO_OWNED_MASK | (1ULL << BOARD_GPIO_BOOT))
#ifdef __cplusplus
static_assert((BOARD_GPIO_USER_MASK & (BOARD_GPIO_LOCKED_MASK | ~SOC_GPIO_VALID_OUTPUT_GPIO_MASK)) == 0,
              "reserved GPIO in J2 set");
#else
_Static_assert((BOARD_GPIO_USER_MASK & (BOARD_GPIO_LOCKED_MASK | ~SOC_GPIO_VALID_OUTPUT_GPIO_MASK)) == 0,
               "reserved GPIO in J2 set");
#endif

static inline bool board_gpio_user_allowed(int pin)
{
    return pin >= 0 && pin < SOC_GPIO_PIN_COUNT &&
           (BOARD_GPIO_USER_MASK & ~BOARD_GPIO_LOCKED_MASK & (1ULL << pin));
}

typedef enum {
    BOARD_OWNER_NONE,
    BOARD_OWNER_QWEN_AUDIO,
    BOARD_OWNER_QWEN_LIGHT,
} board_owner_t;

typedef enum {
    BOARD_RESOURCE_I2C0,
    BOARD_RESOURCE_I2S0,
    BOARD_RESOURCE_ES8311,
    BOARD_RESOURCE_PA,
    BOARD_RESOURCE_RMT_TX,
} board_resource_t;

static inline board_owner_t board_resource_owner(board_resource_t resource)
{
    switch (resource) {
    case BOARD_RESOURCE_I2C0:
    case BOARD_RESOURCE_I2S0:
    case BOARD_RESOURCE_ES8311:
    case BOARD_RESOURCE_PA:
        return BOARD_OWNER_QWEN_AUDIO;
    case BOARD_RESOURCE_RMT_TX:
        return BOARD_OWNER_QWEN_LIGHT;
    default:
        return BOARD_OWNER_NONE;
    }
}

// Duplicate pin assignments are compile errors. NONE only means this
// profile has no claim. Other board reservations still apply.
static inline board_owner_t board_gpio_owner(int gpio)
{
    switch (gpio) {
    case BOARD_I2C_SDA:
    case BOARD_I2C_SCL:
        return board_resource_owner(BOARD_RESOURCE_I2C0);
    case BOARD_I2S_MCLK:
    case BOARD_I2S_BCLK:
    case BOARD_I2S_WS:
    case BOARD_I2S_DOUT:
    case BOARD_I2S_DIN:
        return board_resource_owner(BOARD_RESOURCE_I2S0);
    case BOARD_PA_GPIO:
        return board_resource_owner(BOARD_RESOURCE_PA);
    case BOARD_RGB_GPIO:
        return board_resource_owner(BOARD_RESOURCE_RMT_TX);
    default:
        return BOARD_OWNER_NONE;
    }
}

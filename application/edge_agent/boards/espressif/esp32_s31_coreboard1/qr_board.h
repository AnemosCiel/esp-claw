/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

/* ESP32-S31-Function-CoreBoard-1 v1.0. Codec is an I2S slave.
 * NS4150B CTRL is active high. Keep it low until real PCM is ready. */
#define QR_BOARD_I2C_SDA      51
#define QR_BOARD_I2C_SCL      50
#define QR_BOARD_ES8311_ADDR  0x18  /* 7-bit */
#define QR_BOARD_I2S_MCLK     52
#define QR_BOARD_I2S_BCLK     53
#define QR_BOARD_I2S_WS       55
#define QR_BOARD_I2S_DOUT     56
#define QR_BOARD_I2S_DIN      54
#define QR_BOARD_PA_GPIO      57

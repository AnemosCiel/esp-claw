/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Task context only. True means the board transmitted the complete frame.
 * The WS2812 has no readback. RGB (0,0,0) switches the pixel off. */
bool qr_light_set(uint8_t red, uint8_t green, uint8_t blue);

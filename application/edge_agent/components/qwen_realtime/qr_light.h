/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Task context only. Dispatch voice actions on their original engine worker,
 * never on a deferred callback that has lost the voice epoch. This function
 * owns engine_output_begin/end. Callers must not nest an output admission.
 * True means the board transmitted the complete frame.
 * The WS2812 has no readback. RGB (0,0,0) switches the pixel off. */
bool qr_light_set(uint8_t red, uint8_t green, uint8_t blue);

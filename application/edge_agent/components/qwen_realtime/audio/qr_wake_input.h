// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>

// Uplink only. Immutable 16 kHz mono PCM16 in flash, valid for the device lifetime.
const int16_t *qr_wake_input(size_t *samples);

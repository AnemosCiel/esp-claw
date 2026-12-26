// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { CLAW_PIN_COUNT = 26 }; // J2 plus the input-only BOOT button.
typedef struct {
    int pin, id, adc_ch, lane; // -1 if unused; lane -1 also denotes Voice.
    const char *owner, *mode; // Static strings, independent of the driver's lifetime.
    char script[33];
} claw_pin_info_t;

// Consistent snapshot in pin order. Returns the number of entries copied.
size_t claw_pin_mgr_snapshot(claw_pin_info_t *out, size_t capacity);

#ifdef __cplusplus
}
#endif

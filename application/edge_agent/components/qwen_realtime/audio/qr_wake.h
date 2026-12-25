// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    QR_MN_LISTENING, QR_MN_TIMEOUT, QR_MN_EMPTY, QR_MN_OTHER, QR_MN_MATCH,
} qr_mn_result_t;

typedef struct qr_wake *qr_wake_handle_t;

// One boot-lifetime ESP-SR model registry. Only the wake worker runs inference.
esp_err_t qr_wake_open(qr_wake_handle_t *out, size_t *chunk);
qr_mn_result_t qr_wake_detect(qr_wake_handle_t wake, int16_t *mono, bool reset, bool interrupt, bool alarm);
bool qr_wake_guard_active(void);
void qr_wake_close(qr_wake_handle_t wake);

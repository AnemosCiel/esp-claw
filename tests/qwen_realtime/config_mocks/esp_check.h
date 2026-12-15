/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#define ESP_RETURN_ON_ERROR(call, tag, ...) do { \
    esp_err_t mock_err = (call); \
    (void)(tag); \
    if (mock_err != ESP_OK) return mock_err; \
} while (0)

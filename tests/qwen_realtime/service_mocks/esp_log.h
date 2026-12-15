/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

void test_log_info(const char *tag, const char *format, ...);
#define ESP_LOGI test_log_info

// SPDX-License-Identifier: Apache-2.0
#pragma once
void runtime_log(const char *tag, const char *fmt, ...);
#define ESP_LOGE runtime_log
#define ESP_LOGW runtime_log
#define ESP_LOGI runtime_log

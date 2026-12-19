// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"

// Test app only. No submitted source, device actions, network or storage.
esp_err_t w1_lua_run(void);

// Time teardown of five parked VMs, armed test timers and a populated event queue.
// This fixture does not model a production scheduler or external load stopping.
esp_err_t w1_kill_fixture(void);

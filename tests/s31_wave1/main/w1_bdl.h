// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"
#include "esp_partition.h"

// Destructive only on the registered, verified-blank Wave 1 scratch range.
// Call once, synchronously, with no other flash writer active.
esp_err_t w1_bdl_run(const esp_partition_t *scratch);

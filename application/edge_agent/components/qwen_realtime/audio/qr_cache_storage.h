// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

// Dedicated firmware only. Shared DATA mount, held until reboot.
bool qr_cache_storage_init(void);

// Internal backing store. The first 8 bytes identify the owner and format.
// Save payload before publishing the corresponding record in the directory.
#include <stddef.h>
#include <stdint.h>
enum { QR_CACHE_BANK = 64 * 1024 };
size_t qr_cache_read_bank(unsigned voice, void *bank);
bool qr_cache_write_slot(unsigned voice, const uint8_t *bank,
                         size_t offset, size_t bytes, size_t entry, size_t entry_size);

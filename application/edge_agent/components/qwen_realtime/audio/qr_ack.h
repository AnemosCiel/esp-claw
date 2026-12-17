// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum { QR_ACK_WAKE, QR_ACK_INTERRUPT } qr_ack_kind_t;

// Wake always returns zero. Interrupt samples at 16 kHz are rounded up to a
// 256-sample DMA boundary. Missing or unknown clips select the tone fallback.
size_t qr_ack_samples(const char *voice, qr_ack_kind_t kind);

// Render at the original WAV level. Samples beyond the clip are zero.
void qr_ack_render(const char *voice, qr_ack_kind_t kind, int16_t *mono, size_t count, size_t offset);

// Decode a validated 132-byte IMA block. The requested range must fit 256 samples.
void qr_ack_decode(const uint8_t *block, size_t skip, size_t count, int16_t *out);

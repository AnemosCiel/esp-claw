// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum { QR_ACK_WAKE, QR_ACK_INTERRUPT } qr_ack_kind_t;

// 16 kHz mono samples rounded up to a 256-sample DMA boundary. A missing
// package or an unrecognized voice/event returns zero for the tone fallback.
size_t qr_ack_samples(const char *voice, qr_ack_kind_t kind);

// Render at the original WAV level. Samples beyond the clip are zero.
void qr_ack_render(const char *voice, qr_ack_kind_t kind, int16_t *mono, size_t count, size_t offset);

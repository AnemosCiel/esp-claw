// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "qr_audio.h"

enum { QR_TIMER_COUNT = 3, QR_TIMER_LABEL_BYTES = 48 };

typedef struct {
    int id;
    int seconds;
    char label[QR_TIMER_LABEL_BYTES + 1];
} qr_timer_info_t;

void qr_timer_init(void);
int qr_timer_set(int seconds, const char *label); // 1..3, 0 if full, -1 on error
int qr_timer_list(qr_timer_info_t out[QR_TIMER_COUNT]);
int qr_timer_cancel(int id); // 0 cancels all
bool qr_timer_poll(qr_audio_handle_t audio, qr_timer_info_t *fired);

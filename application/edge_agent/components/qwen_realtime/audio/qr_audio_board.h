// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev_defaults.h"

enum {
    QR_CODEC_RATE = 16000,
    QR_DMA_FRAMES = 256,
    QR_DMA_DESCRIPTORS = 6,
};

typedef struct {
    i2c_master_bus_handle_t bus;
    i2s_chan_handle_t tx;
    i2s_chan_handle_t rx;
    const audio_codec_ctrl_if_t *ctrl;
    const audio_codec_if_t *codec;
    bool tx_enabled;
    bool rx_enabled;
    bool codec_enabled;
    bool pa_configured;
} qr_audio_board_t;

// Open requires zero-initialized state and 2 * QR_DMA_FRAMES samples of temporary space.
// Always close after a partial open.
esp_err_t qr_audio_board_open(qr_audio_board_t *board, int16_t *scratch);
void qr_audio_board_close(qr_audio_board_t *board);
esp_err_t qr_audio_board_amp(qr_audio_board_t *board, bool enabled);
esp_err_t qr_audio_board_read(qr_audio_board_t *board, int16_t *stereo, size_t frames);
esp_err_t qr_audio_board_write(qr_audio_board_t *board, const int16_t *stereo);

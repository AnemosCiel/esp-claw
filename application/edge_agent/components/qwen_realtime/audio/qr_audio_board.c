// SPDX-License-Identifier: Apache-2.0
#include "qr_audio_board.h"

#include <stdatomic.h>
#include "driver/gpio.h"
#include "esp_check.h"
#include "es8311_codec.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "qr_board.h"

static const char *TAG = "qr_es8311";
_Static_assert(BOARD_I2C_PORT == I2C_NUM_0 && BOARD_I2S_PORT == I2S_NUM_0,
               "S31 audio owns I2C0 and I2S0");

// Keep exclusive ownership through partial startup and reverse cleanup.
// A rejected second client's close must never touch the active clocks.
static atomic_flag audio_claim = ATOMIC_FLAG_INIT;
static _Atomic(qr_audio_board_t *) audio_owner;

esp_err_t qr_audio_board_amp(qr_audio_board_t *board, bool enabled)
{
    if (!board->pa_configured) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = gpio_set_level(QR_BOARD_PA_GPIO, enabled);
    if (err != ESP_OK) {
        // The board's external pull-down keeps the NS4150B muted on a GPIO failure.
        gpio_set_direction(QR_BOARD_PA_GPIO, GPIO_MODE_DISABLE);
        board->pa_configured = false;
        ESP_LOGE(TAG, "PA disabled: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t qr_audio_board_read(qr_audio_board_t *board, int16_t *stereo, size_t frames)
{
    const size_t bytes = frames * 2 * sizeof(*stereo);
    size_t got = 0;
    esp_err_t err = i2s_channel_read(board->rx, stereo, bytes, &got, 200);
    return err == ESP_OK && got != bytes ? ESP_ERR_INVALID_SIZE : err;
}

esp_err_t qr_audio_board_write(qr_audio_board_t *board, const int16_t *stereo)
{
    const size_t bytes = QR_DMA_FRAMES * 2 * sizeof(*stereo);
    size_t sent = 0;
    esp_err_t err = i2s_channel_write(board->tx, stereo, bytes, &sent, 100);
    return err == ESP_OK && sent != bytes ? ESP_ERR_INVALID_SIZE : err;
}

static esp_err_t open_control(qr_audio_board_t *board)
{
    // Establish the mute latch before switching the active-high PA pin to output.
    ESP_RETURN_ON_ERROR(gpio_set_level(QR_BOARD_PA_GPIO, 0), TAG, "PA latch");
    const gpio_config_t pa = {
        .pin_bit_mask = 1ULL << QR_BOARD_PA_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&pa), TAG, "PA pin");
    board->pa_configured = true;
    const i2c_master_bus_config_t config = {
        .i2c_port = BOARD_I2C_PORT,
        .sda_io_num = QR_BOARD_I2C_SDA,
        .scl_io_num = QR_BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&config, &board->bus), TAG, "I2C0");
    audio_codec_i2c_cfg_t ctrl = {
        .port = BOARD_I2C_PORT,
        .addr = QR_BOARD_ES8311_ADDR << 1,
        .bus_handle = board->bus,
        .clock_speed_hz = 50000,
    };
    board->ctrl = audio_codec_new_i2c_ctrl(&ctrl);
    ESP_RETURN_ON_FALSE(board->ctrl, ESP_FAIL, TAG, "ES8311 control");
    uint8_t hi, lo;
    ESP_RETURN_ON_FALSE(board->ctrl->read_reg(board->ctrl, 0xfd, 1, &hi, 1) == ESP_CODEC_DEV_OK &&
                        board->ctrl->read_reg(board->ctrl, 0xfe, 1, &lo, 1) == ESP_CODEC_DEV_OK &&
                        hi == 0x83 && lo == 0x11, ESP_ERR_INVALID_RESPONSE, TAG, "ES8311 ID");
    return ESP_OK;
}

static esp_err_t open_clocks(qr_audio_board_t *board)
{
    // Both directions use one 16 kHz BCLK/WS pair. The cloud's 24 kHz stream is converted in software.
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(BOARD_I2S_PORT, I2S_ROLE_MASTER);
    channel.dma_desc_num = QR_DMA_DESCRIPTORS;
    channel.dma_frame_num = QR_DMA_FRAMES;
    channel.auto_clear_after_cb = true;
    const i2s_std_config_t format = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(QR_CODEC_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = QR_BOARD_I2S_MCLK,
            .bclk = QR_BOARD_I2S_BCLK,
            .ws = QR_BOARD_I2S_WS,
            .dout = QR_BOARD_I2S_DOUT,
            .din = QR_BOARD_I2S_DIN,
        },
    };
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel, &board->tx, &board->rx), TAG, "I2S0");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(board->tx, &format), TAG, "TX format");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(board->rx, &format), TAG, "RX format");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(board->tx), TAG, "TX enable");
    board->tx_enabled = true;
    ESP_RETURN_ON_ERROR(i2s_channel_enable(board->rx), TAG, "RX enable");
    board->rx_enabled = true;
    return ESP_OK;
}

static esp_err_t start_board(qr_audio_board_t *board, int16_t *scratch)
{
    ESP_RETURN_ON_ERROR(open_control(board), TAG, "control");
    ESP_RETURN_ON_ERROR(open_clocks(board), TAG, "clocks");

    // Power-on and warm reboot both require running clocks before ES8311 reset.
    uint8_t reset = 0x1f;
    ESP_RETURN_ON_FALSE(board->ctrl->write_reg(board->ctrl, 0, 1, &reset, 1) == ESP_CODEC_DEV_OK,
                        ESP_FAIL, TAG, "reset");
    vTaskDelay(pdMS_TO_TICKS(5) + 2);
    es8311_codec_cfg_t codec = {
        .ctrl_if = board->ctrl,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
        .pa_pin = -1,
        .use_mclk = true,
        .no_dac_ref = true,
        .mclk_div = 256,
    };
    board->codec = es8311_codec_new(&codec);
    ESP_RETURN_ON_FALSE(board->codec, ESP_FAIL, TAG, "codec");
    esp_codec_dev_sample_info_t format = {
        .sample_rate = QR_CODEC_RATE,
        .bits_per_sample = 16,
        .channel = 2,
    };
    const audio_codec_if_t *dev = board->codec;
    int reg;
    ESP_RETURN_ON_FALSE(dev->set_fs(dev, &format) == ESP_CODEC_DEV_OK &&
                        dev->get_reg(dev, 0x0a, &reg) == ESP_CODEC_DEV_OK && (reg & 0x1f) == 0x0c &&
                        dev->enable(dev, true) == ESP_CODEC_DEV_OK, ESP_ERR_INVALID_RESPONSE, TAG, "ADC format");
    board->codec_enabled = true;
    ESP_RETURN_ON_FALSE(dev->set_mic_gain(dev, 30.0f) == ESP_CODEC_DEV_OK &&
                        dev->get_reg(dev, 0x09, &reg) == ESP_CODEC_DEV_OK && (reg & 0x1f) == 0x0c &&
                        dev->set_vol(dev, -2.0f) == ESP_CODEC_DEV_OK, ESP_ERR_INVALID_RESPONSE, TAG, "DAC format/gain");

    // Discard the initial DMA backlog and allow one second of analog settling.
    const size_t discard = QR_CODEC_RATE + (QR_DMA_DESCRIPTORS + 1) * QR_DMA_FRAMES;
    for (size_t i = 0; i < discard; i += QR_DMA_FRAMES) {
        ESP_RETURN_ON_ERROR(qr_audio_board_read(board, scratch, QR_DMA_FRAMES), TAG, "ADC settle");
    }
    return ESP_OK;
}

esp_err_t qr_audio_board_open(qr_audio_board_t *board, int16_t *scratch)
{
    if (!board || !scratch) return ESP_ERR_INVALID_ARG;
    if (atomic_flag_test_and_set(&audio_claim)) return ESP_ERR_INVALID_STATE;
    esp_err_t err = start_board(board, scratch);
    atomic_store(&audio_owner, board);
    return err;
}

void qr_audio_board_close(qr_audio_board_t *board)
{
    qr_audio_board_t *expected = board;
    if (!board || !atomic_compare_exchange_strong(&audio_owner, &expected, NULL)) return;
    bool released = true;
    if (board->pa_configured) {
        qr_audio_board_amp(board, false);
    }
    // Unwind in reverse order. The codec needs its clocks until it is disabled.
    if (board->codec_enabled && board->codec->enable(board->codec, false) != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "codec disable failed");
    }
    if (board->codec && audio_codec_delete_codec_if(board->codec) != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "codec cleanup failed");
        released = false;
    }
    if (board->rx_enabled) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(i2s_channel_disable(board->rx));
    }
    if (board->tx_enabled) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(i2s_channel_disable(board->tx));
    }
    if (board->rx) {
        esp_err_t err = i2s_del_channel(board->rx);
        ESP_ERROR_CHECK_WITHOUT_ABORT(err);
        if (err != ESP_OK) released = false;
    }
    if (board->tx) {
        esp_err_t err = i2s_del_channel(board->tx);
        ESP_ERROR_CHECK_WITHOUT_ABORT(err);
        if (err != ESP_OK) released = false;
    }
    if (board->ctrl && audio_codec_delete_ctrl_if(board->ctrl) != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "I2C control cleanup failed");
        released = false;
    }
    if (board->bus) {
        esp_err_t err = i2c_del_master_bus(board->bus);
        ESP_ERROR_CHECK_WITHOUT_ABORT(err);
        if (err != ESP_OK) released = false;
    }
    *board = (qr_audio_board_t){0};
    // A leaked driver may still own its peripheral. Fail closed until reboot.
    if (released) atomic_flag_clear(&audio_claim);
}

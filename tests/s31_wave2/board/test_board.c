// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <string.h>
#include "qr_audio_board.c"

#ifdef NDEBUG
#error "Board tests require assertions"
#endif

static unsigned checks;
#define CHECK(expr) do { ++checks; assert(expr); } while (0)
static qr_audio_board_t other;
static int16_t scratch[2 * QR_DMA_FRAMES];

static void during_open(void)
{
    // Re-enter from gpio_config, before either bus is started.
    CHECK(qr_audio_board_open(&other, scratch) == ESP_ERR_INVALID_STATE);
    qr_audio_board_close(&other);
}

int main(void)
{
    CHECK(!strcmp(BOARD_PROFILE_ID, "esp32_s31_coreboard1"));
    CHECK(board_resource_owner(BOARD_RESOURCE_ES8311) == BOARD_OWNER_QWEN_AUDIO);
    for (int pin = 50; pin <= 57; ++pin) CHECK(board_gpio_owner(pin) == BOARD_OWNER_QWEN_AUDIO);
    CHECK(board_gpio_owner(60) == BOARD_OWNER_QWEN_LIGHT);
    CHECK(board_gpio_owner(-1) == BOARD_OWNER_NONE && board_gpio_owner(58) == BOARD_OWNER_NONE);
    CHECK(!strcmp(BOARD_RGB_PERIPH, "rmt_tx") && BOARD_RGB_RESOLUTION_HZ == 10000000);

    qr_audio_board_t board = {0};
    CHECK(qr_audio_board_open(NULL, scratch) == ESP_ERR_INVALID_ARG);
    fail_rx = true;
    CHECK(qr_audio_board_open(&board, scratch) == ESP_FAIL);
    CHECK(clocks == 1 && pairs && buses && !pa_high);
    CHECK(qr_audio_board_open(&other, scratch) == ESP_ERR_INVALID_STATE);
    qr_audio_board_close(&other);
    CHECK(pa_configs == 1 && clocks == 1 && buses == 1);
    qr_audio_board_close(&board);
    CHECK(!clocks && !pairs && !buses);
    fail_rx = false;
    CHECK(qr_audio_board_open(&board, scratch) == ESP_OK);
    CHECK(qr_audio_board_amp(&board, true) == ESP_OK && pa_high);
    CHECK(qr_audio_board_open(&other, scratch) == ESP_ERR_INVALID_STATE);
    qr_audio_board_close(&other);
    CHECK(pa_configs == 2 && pa_high && clocks == 2 && codec_on && buses && pairs);
    qr_audio_board_close(&board);
    qr_audio_board_close(&board);
    CHECK(!clocks && !pairs && !buses && !codecs && !pa_high);
    CHECK(qr_audio_board_open(&other, scratch) == ESP_OK);
    leak_bus = true;
    qr_audio_board_close(&other);
    CHECK(qr_audio_board_open(&board, scratch) == ESP_ERR_INVALID_STATE);
    CHECK(pa_configs == 3 && buses && !pairs && !clocks);
    printf("board: %u/%u checks PASS\n", checks, checks);
    return 0;
}

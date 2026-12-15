/* SPDX-License-Identifier: Apache-2.0 */
#include "qr_light.h"

#include <stdatomic.h>
#include <stddef.h>

#ifdef ESP_PLATFORM
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_board_manager.h"
#include "esp_board_periph.h"
#include "periph_rmt.h"
#endif

#define LIGHT_PERIPH "rmt_tx"
#define LIGHT_GPIO 60
#define LIGHT_PEAK 64
#define LIGHT_WAIT_MS 50

/* The generated board bridge skips rmt_tx at boot with the led_strip
 * device. Take one reference through the bridge for the firmware lifetime.
 * This checks GPIO60 against Lua claims before creating the RMT driver. */
static rmt_channel_handle_t board_channel(void)
{
    static rmt_channel_handle_t channel;
    if (channel) return channel;
    void *config = NULL, *handle = NULL;
    if (esp_board_manager_get_periph_config(LIGHT_PERIPH, &config) != ESP_OK || !config) {
        return NULL;
    }
    const periph_rmt_config_t *rmt = config;
    if (rmt->role != ESP_BOARD_PERIPH_ROLE_TX ||
        rmt->channel_config.tx.gpio_num != LIGHT_GPIO ||
        rmt->channel_config.tx.resolution_hz != 10000000 ||
        rmt->channel_config.tx.flags.invert_out ||
        esp_board_periph_ref_handle(LIGHT_PERIPH, &handle) != ESP_OK) {
        return NULL;
    }
    if (handle) channel = ((const periph_rmt_handle_t *)handle)->channel;
    if (!channel) esp_board_periph_unref_handle(LIGHT_PERIPH);
    return channel;
}

static void encode_pixel(rmt_symbol_word_t *frame, uint8_t red, uint8_t green, uint8_t blue)
{
    const uint8_t grb[] = {green, red, blue};
    unsigned peak = LIGHT_PEAK;
    for (size_t i = 0; i < sizeof(grb); ++i) {
        if (grb[i] > peak) peak = grb[i];
    }
    /* Same WS2812 timing as Espressif led_strip, in 100 ns ticks. */
    for (size_t i = 0; i < sizeof(grb); ++i) {
        unsigned value = (grb[i] * LIGHT_PEAK + peak / 2) / peak;
        for (unsigned mask = 0x80; mask; mask >>= 1) {
            *frame++ = (rmt_symbol_word_t) {
                .level0 = 1, .duration0 = (value & mask) ? 9 : 3,
                .level1 = 0, .duration1 = (value & mask) ? 6 : 9,
            };
        }
    }
    *frame = (rmt_symbol_word_t) { .duration0 = 1500, .duration1 = 1500 };
}

bool qr_light_set(uint8_t red, uint8_t green, uint8_t blue)
{
    static atomic_flag busy = ATOMIC_FLAG_INIT;
    static const rmt_copy_encoder_config_t copy_config;
    static rmt_encoder_handle_t encoder;
    /* Keep encoder and payload alive even if a timed-out transfer cannot
     * immediately be stopped. Never rewrite until we own the channel. */
    static rmt_symbol_word_t frame[25];
    const rmt_transmit_config_t tx = { .flags.queue_nonblocking = true };
    if (atomic_flag_test_and_set(&busy)) return false;

    bool ok = false;
    rmt_channel_handle_t channel = board_channel();
    if (!channel) goto done;
    if (!encoder && rmt_new_copy_encoder(&copy_config, &encoder) != ESP_OK) goto done;
    if (rmt_enable(channel) != ESP_OK) goto done;

    encode_pixel(frame, red, green, blue);
    if (rmt_transmit(channel, encoder, frame, sizeof(frame), &tx) == ESP_OK) {
        ok = rmt_tx_wait_all_done(channel, LIGHT_WAIT_MS) == ESP_OK;
    }
    if (rmt_disable(channel) != ESP_OK) ok = false;
done:
    atomic_flag_clear(&busy);
    return ok;
}

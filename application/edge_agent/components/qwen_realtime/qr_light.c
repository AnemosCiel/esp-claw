/* SPDX-License-Identifier: Apache-2.0 */
#include "qr_light.h"
#include "include/qr_output.h"

#include <stdatomic.h>
#include <stddef.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#include "board_profile.h"
#if CONFIG_QWEN_REALTIME_ONLY
#include "engine.h"
#endif
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_board_manager.h"
#include "esp_board_periph.h"
#include "periph_rmt.h"
#endif

#define LIGHT_PEAK 64
#define LIGHT_WAIT_MS 20
_Static_assert(BOARD_RGB_RESOLUTION_HZ == 10000000, "WS2812 symbols require 100 ns ticks");

// One channel and encoder for the firmware lifetime.
static rmt_channel_handle_t channel;
static rmt_encoder_handle_t pixel_encoder;

/* The generated board bridge skips rmt_tx at boot with the led_strip
 * device. Take one reference through the bridge for the firmware lifetime.
 * This checks GPIO60 against Lua claims before creating the RMT driver. */
static rmt_channel_handle_t board_channel(void)
{
    if (channel) return channel;
    void *config = NULL, *handle = NULL;
    if (esp_board_manager_get_periph_config(BOARD_RGB_PERIPH, &config) != ESP_OK || !config) {
        return NULL;
    }
    const periph_rmt_config_t *rmt = config;
    if (rmt->role != ESP_BOARD_PERIPH_ROLE_TX ||
        rmt->channel_config.tx.gpio_num != BOARD_RGB_GPIO ||
        rmt->channel_config.tx.resolution_hz != BOARD_RGB_RESOLUTION_HZ ||
        rmt->channel_config.tx.flags.invert_out ||
        esp_board_periph_ref_handle(BOARD_RGB_PERIPH, &handle) != ESP_OK) {
        return NULL;
    }
    if (handle) channel = ((const periph_rmt_handle_t *)handle)->channel;
    if (!channel) esp_board_periph_unref_handle(BOARD_RGB_PERIPH);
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

#if defined(S31_WAVE4) && S31_WAVE4 == 1
// All driver calls, including first reference / ISR allocation, run on led.
// IDF 6.1.1 disable returns an interrupted descriptor to COMPLETE. Drain
// that queue even if TX_DONE raced disable. Keep the exact recovery step
// across failures and never touch the borrowed payload while quarantined.
static enum { LIGHT_ENABLE, LIGHT_READY, LIGHT_DISABLE, LIGHT_DRAIN, LIGHT_RESET_ENCODER } recovery;
static rmt_symbol_word_t frame[25];

bool qr_light_stage(uint32_t rgb)
{
    static const rmt_copy_encoder_config_t copy_config;
    if (!board_channel()) return false;
    if (!pixel_encoder && rmt_new_copy_encoder(&copy_config, &pixel_encoder) != ESP_OK) return false;
    if (recovery == LIGHT_DISABLE) {
        if (rmt_disable(channel) != ESP_OK) return false;
        recovery = LIGHT_DRAIN;
    }
    if (recovery == LIGHT_DRAIN) {
        if (rmt_tx_wait_all_done(channel, LIGHT_WAIT_MS) != ESP_OK) return false;
        recovery = LIGHT_RESET_ENCODER;
    }
    if (recovery == LIGHT_RESET_ENCODER) {
        if (rmt_encoder_reset(pixel_encoder) != ESP_OK) return false;
        recovery = LIGHT_ENABLE;
    }
    if (recovery == LIGHT_ENABLE) {
        if (rmt_enable(channel) != ESP_OK) return false;
        recovery = LIGHT_READY;
    }
    encode_pixel(frame, rgb >> 16, rgb >> 8, rgb);
    return true;
}

bool qr_light_transmit(void)
{
    const rmt_transmit_config_t tx = { .flags.queue_nonblocking = true };
    if (recovery != LIGHT_READY) return false;
    if (rmt_transmit(channel, pixel_encoder, frame, sizeof(frame), &tx) != ESP_OK ||
        rmt_tx_wait_all_done(channel, LIGHT_WAIT_MS) != ESP_OK) {
        recovery = LIGHT_DISABLE;
        return false;
    }
    return true;
}
#else
static atomic_flag busy = ATOMIC_FLAG_INIT;
static bool enabled, needs_off;

static bool stop_channel(void)
{
    if (enabled && rmt_disable(channel) != ESP_OK) return false;
    enabled = false;
    return true;
}

typedef struct {
    qr_light_guard_t guard;
    uint32_t epoch;
    bool attempted;
} light_write_t;

static bool admitted(const light_write_t *write)
{
#if CONFIG_QWEN_REALTIME_ONLY
    if (!engine_epoch_valid(write->epoch)) return false;
#endif
    return !write->guard || write->guard(true);
}

static bool send_frame(uint8_t red, uint8_t green, uint8_t blue, light_write_t *write)
{
    /* Keep encoder and payload alive even if a timed-out transfer cannot
     * immediately be stopped. Never rewrite until we own the channel. */
    static rmt_symbol_word_t frame[25];
    const rmt_transmit_config_t tx = { .flags.queue_nonblocking = true };
    if (!stop_channel() || rmt_enable(channel) != ESP_OK) return false;
    enabled = true;
    bool ok = false;
    encode_pixel(frame, red, green, blue);
    // A NULL write is exclusively for unconditional safe-off frames.
    if (write) {
        if (!admitted(write)) {
            stop_channel();
            return false;
        }
        write->attempted = true;
    }
    needs_off = true; // Treat even a failed submission as possibly visible.
    if (rmt_transmit(channel, pixel_encoder, frame, sizeof(frame), &tx) == ESP_OK) {
        ok = rmt_tx_wait_all_done(channel, LIGHT_WAIT_MS) == ESP_OK;
    }
    if (!stop_channel() || !ok) return false;
    needs_off = red || green || blue;
    return true;
}

bool qr_light_safe_off(void)
{
    if (atomic_flag_test_and_set(&busy)) return false;
    bool ok = needs_off ? send_frame(0, 0, 0, NULL) : stop_channel();
    atomic_flag_clear(&busy);
    return ok;
}

bool qr_light_set(uint8_t red, uint8_t green, uint8_t blue)
{
    return qr_light_set_guarded(red, green, blue, NULL);
}

bool qr_light_set_guarded(uint8_t red, uint8_t green, uint8_t blue, qr_light_guard_t guard)
{
    light_write_t write = { .guard = guard };
#if CONFIG_QWEN_REALTIME_ONLY
    write.epoch = engine_voice_epoch();
    if (!write.epoch) write.epoch = engine_epoch();
    if (!engine_output_begin(write.epoch)) return false;
#endif
    bool ok = false;
    if (!atomic_flag_test_and_set(&busy)) {
        static const rmt_copy_encoder_config_t copy_config;
        bool ready = board_channel() && (pixel_encoder ||
                     rmt_new_copy_encoder(&copy_config, &pixel_encoder) == ESP_OK);
        if (ready && admitted(&write)) ok = send_frame(red, green, blue, &write);
        if (write.attempted && guard && !guard(false)) {
            // Still own both reservations. Never erase a newer writer's
            // frame. Failed attempts leave needs_off for safety retries.
            for (unsigned i = 0; i < 2 && needs_off; ++i) {
                send_frame(0, 0, 0, NULL);
            }
            ok = false;
        }
        atomic_flag_clear(&busy);
    }
#if CONFIG_QWEN_REALTIME_ONLY
    engine_output_end();
#endif
    return ok;
}
#endif

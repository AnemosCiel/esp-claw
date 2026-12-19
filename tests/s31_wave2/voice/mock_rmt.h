// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../../../application/edge_agent/components/board_profile/include/board_profile.h"

// Only the board and RMT calls are simulated. The driver, output admission,
// worker, job lifetime and RX cancellation all run their production code.
enum { ESP_OK, ESP_BOARD_PERIPH_ROLE_TX };
typedef int *rmt_channel_handle_t;
typedef int *rmt_encoder_handle_t;
typedef int rmt_copy_encoder_config_t;
typedef struct { unsigned level0, duration0, level1, duration1; } rmt_symbol_word_t;
typedef struct { struct { bool queue_nonblocking; } flags; } rmt_transmit_config_t;
typedef struct { rmt_channel_handle_t channel; } periph_rmt_handle_t;
typedef struct {
    int role;
    struct {
        struct {
            int gpio_num, resolution_hz;
            struct { bool invert_out; } flags;
        } tx;
    } channel_config;
} periph_rmt_config_t;

enum { NO_PAUSE, SETUP, ENABLE, TRANSMIT, WAIT_DONE };
static atomic_int pause_rmt;
static atomic_bool inside_rmt;
static unsigned black_frames, fail_black;
static bool lit;
static int hw, encoder;

static void rmt_barrier(int stage)
{
    if (atomic_load(&pause_rmt) != stage) return;
    atomic_store(&inside_rmt, true);
    while (atomic_load(&pause_rmt) == stage) yield_cpu();
    atomic_store(&inside_rmt, false);
}

static int esp_board_manager_get_periph_config(const char *name, void **out)
{
    static periph_rmt_config_t board = {
        .role = ESP_BOARD_PERIPH_ROLE_TX,
        .channel_config.tx = { .gpio_num = BOARD_RGB_GPIO, .resolution_hz = BOARD_RGB_RESOLUTION_HZ },
    };
    CHECK(!strcmp(name, BOARD_RGB_PERIPH));
    *out = &board;
    return ESP_OK;
}

static int esp_board_periph_ref_handle(const char *name, void **out)
{
    static periph_rmt_handle_t handle = { .channel = &hw };
    CHECK(!strcmp(name, BOARD_RGB_PERIPH));
    *out = &handle;
    return ESP_OK;
}

static int esp_board_periph_unref_handle(const char *name)
{
    CHECK(!strcmp(name, BOARD_RGB_PERIPH));
    return ESP_OK;
}

static int rmt_new_copy_encoder(const rmt_copy_encoder_config_t *cfg, rmt_encoder_handle_t *out)
{
    CHECK(cfg);
    rmt_barrier(SETUP);
    *out = &encoder;
    return ESP_OK;
}

static int rmt_enable(rmt_channel_handle_t ch)
{
    CHECK(ch == &hw);
    rmt_barrier(ENABLE);
    return ESP_OK;
}

static int rmt_transmit(rmt_channel_handle_t ch, rmt_encoder_handle_t enc,
                        const void *data, size_t size, const rmt_transmit_config_t *tx)
{
    CHECK(ch == &hw && enc == &encoder && size == 25 * sizeof(rmt_symbol_word_t));
    CHECK(tx->flags.queue_nonblocking);
    const rmt_symbol_word_t *frame = data;
    bool color = false;
    for (unsigned i = 0; i < 24; ++i) color |= frame[i].duration0 == 9;
    if (color) {
        CHECK(engine_voice_epoch());
        ++lights;
        rmt_barrier(TRANSMIT);
        if (atomic_load(&light_error)) return -1;
    } else {
        ++black_frames;
        if (fail_black) {
            --fail_black;
            return -1;
        }
    }
    lit = color;
    return ESP_OK;
}

static int rmt_tx_wait_all_done(rmt_channel_handle_t ch, int ms)
{
    CHECK(ch == &hw && ms == 20);
    rmt_barrier(WAIT_DONE);
    return ESP_OK;
}

static int rmt_disable(rmt_channel_handle_t ch)
{
    CHECK(ch == &hw);
    return ESP_OK;
}

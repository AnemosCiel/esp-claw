/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "qr_light.h"
#include "include/qr_output.h"
#include "../../application/edge_agent/components/board_profile/include/board_profile.h"
#include "../../application/edge_agent/components/engine/include/engine.h"

#define CONFIG_QWEN_REALTIME_ONLY 1

#ifdef NDEBUG
#error "Light tests require assertions"
#endif

#define CHECK(expr) do { ++checks; assert(expr); } while (0)
enum { ESP_OK = 0, ESP_BOARD_PERIPH_ROLE_TX = 1 };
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

static int hw, encoder;
static periph_rmt_config_t board = {
    .role = ESP_BOARD_PERIPH_ROLE_TX,
    .channel_config.tx = { .gpio_num = 60, .resolution_hz = 10000000 },
};
static periph_rmt_handle_t handle;
static unsigned checks, refs, encoders, disables, waits;
static bool conflict, no_mem, occupied, tx_error, timeout, stop_error;
static rmt_symbol_word_t frame_copy[25];
static uint32_t phase = 2, voice, attempted;
static unsigned begins, ends, config_reads;
static bool active, kill_on_tx, kill_on_setup;

uint32_t engine_voice_epoch(void) { return voice; }
uint32_t engine_epoch(void) { return phase; }
bool engine_epoch_valid(uint32_t epoch) { return epoch && epoch == phase && !(epoch & 1u); }

bool engine_output_begin(uint32_t epoch)
{
    attempted = epoch;
    if (!engine_epoch_valid(epoch) || active) return false;
    ++begins;
    active = true;
    return true;
}

void engine_output_end(void)
{
    assert(active);
    ++ends;
    active = false;
}

static int esp_board_manager_get_periph_config(const char *name, void **out)
{
    assert(!strcmp(name, "rmt_tx"));
    ++config_reads;
    *out = &board;
    return ESP_OK;
}

static int esp_board_periph_ref_handle(const char *name, void **out)
{
    assert(!strcmp(name, "rmt_tx"));
    if (conflict) return -1;
    ++refs;
    *out = &handle;
    return ESP_OK;
}

static int esp_board_periph_unref_handle(const char *name)
{
    assert(!strcmp(name, "rmt_tx") && refs);
    --refs;
    return ESP_OK;
}

static int rmt_new_copy_encoder(const rmt_copy_encoder_config_t *cfg, rmt_encoder_handle_t *out)
{
    assert(cfg);
    if (no_mem) return -1;
    ++encoders;
    *out = &encoder;
    if (kill_on_setup) ++phase;
    return ESP_OK;
}

static int rmt_enable(rmt_channel_handle_t channel)
{
    assert(channel == &hw);
    return occupied ? -1 : ESP_OK;
}

static int rmt_transmit(rmt_channel_handle_t channel, rmt_encoder_handle_t enc,
                        const void *data, size_t size, const rmt_transmit_config_t *tx)
{
    assert(channel == &hw && enc == &encoder && size == sizeof(frame_copy));
    assert(tx->flags.queue_nonblocking);
    if (kill_on_tx) {
        assert(active);
        ++phase;
        kill_on_tx = false;
    }
    CHECK(!qr_light_safe_off()); // Never wait on an in-flight transfer.
    CHECK(!qr_light_set(0, 0, 0)); /* Concurrent request must not overwrite data. */
    memcpy(frame_copy, data, size);
    return tx_error ? -1 : ESP_OK;
}

static int rmt_tx_wait_all_done(rmt_channel_handle_t channel, int ms)
{
    assert(channel == &hw && ms > 0 && ms <= 100);
    ++waits;
    return timeout ? -1 : ESP_OK;
}

static int rmt_disable(rmt_channel_handle_t channel)
{
    assert(channel == &hw);
    ++disables;
    return stop_error ? -1 : ESP_OK;
}

#include "qr_light.c"

static void check_frame(unsigned expected_grb)
{
    unsigned decoded = 0;
    for (unsigned i = 0; i < 24; ++i) {
        rmt_symbol_word_t s = frame_copy[i];
        assert(s.level0 == 1 && s.level1 == 0);
        assert((s.duration0 == 3 && s.duration1 == 9) || (s.duration0 == 9 && s.duration1 == 6));
        decoded = (decoded << 1) | (s.duration0 == 9);
    }
    CHECK(decoded == expected_grb);
    rmt_symbol_word_t reset = frame_copy[24];
    CHECK(!reset.level0 && !reset.level1 && reset.duration0 + reset.duration1 >= 2800);
}

int main(void)
{
    CHECK(qr_light_safe_off() && !config_reads && !encoders && !refs);
    phase = 0;
    CHECK(!qr_light_set(1, 2, 3) && !config_reads);
    phase = 4;
    voice = 2;
    CHECK(!qr_light_set(1, 2, 3) && attempted == 2 && !config_reads);
    voice = 0;
    board.channel_config.tx.gpio_num = 57;
    CHECK(!qr_light_set(1, 2, 3) && !refs);
    board.channel_config.tx.gpio_num = 60;
    conflict = true;
    CHECK(!qr_light_set(1, 2, 3) && !refs);
    conflict = false;
    CHECK(!qr_light_set(1, 2, 3) && !refs); /* Null RMT channel */
    handle.channel = &hw;
    no_mem = true;
    CHECK(!qr_light_set(1, 2, 3));
    CHECK(qr_light_safe_off() && !encoders && !waits && !disables);
    no_mem = false;
    kill_on_setup = true;
    CHECK(!qr_light_set(1, 2, 3) && phase == 5 && !waits && !disables && !active);
    CHECK(qr_light_safe_off() && !waits && !disables);
    kill_on_setup = false;
    phase = 6;
    occupied = true;
    CHECK(!qr_light_set(1, 2, 3) && !disables);
    occupied = false;
    tx_error = true;
    CHECK(!qr_light_set(1, 2, 3) && disables == 1 && !waits);
    tx_error = false;
    timeout = true;
    CHECK(!qr_light_set(1, 2, 3) && disables == 2);
    timeout = false;
    stop_error = true;
    CHECK(!qr_light_set(1, 2, 3) && disables == 3);
    CHECK(!qr_light_safe_off() && disables == 4 && waits == 2);
    stop_error = false;
    CHECK(qr_light_set(1, 2, 3));
    check_frame(0x020103);
    CHECK(qr_light_set(255, 128, 64));
    check_frame(0x204010);
    CHECK(qr_light_set(255, 255, 255));
    check_frame(0x404040);
    CHECK(qr_light_set(0, 0, 0));
    check_frame(0);
    voice = phase;
    kill_on_tx = true;
    CHECK(qr_light_set(1, 2, 3) && !active && phase == 7);
    CHECK(!qr_light_set(4, 5, 6));
    check_frame(0x020103);
    unsigned old_begins = begins;
    occupied = true;
    CHECK(!qr_light_safe_off());
    occupied = false;
    tx_error = true;
    CHECK(!qr_light_safe_off());
    tx_error = false;
    timeout = true;
    CHECK(!qr_light_safe_off());
    timeout = false;
    stop_error = true;
    CHECK(!qr_light_safe_off());
    stop_error = false;
    CHECK(qr_light_safe_off());
    check_frame(0);
    unsigned completed = waits;
    CHECK(qr_light_safe_off() && waits == completed);
    CHECK(begins == old_begins && begins == ends && !active);
    phase = 8;
    CHECK(!qr_light_set(1, 2, 3) && attempted == 6 && waits == completed);
    voice = 0;
    CHECK(qr_light_set(1, 2, 3) && begins == ends && !active);
    CHECK(qr_light_safe_off());
    check_frame(0);
    CHECK(refs == 1 && encoders == 1);
    printf("light: %u/%u checks PASS\n", checks, checks);
    return 0;
}

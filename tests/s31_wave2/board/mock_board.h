// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef int esp_err_t;
enum {
    ESP_OK = 0, ESP_CODEC_DEV_OK = 0, ESP_FAIL = -1, ESP_ERR_INVALID_STATE = 1,
    ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_RESPONSE, ESP_ERR_INVALID_SIZE,
    I2C_NUM_0 = 0, I2S_NUM_0 = 0, GPIO_MODE_OUTPUT, GPIO_MODE_DISABLE,
    I2C_CLK_SRC_DEFAULT, ESP_CODEC_DEV_WORK_MODE_BOTH,
};
#define ESP_RETURN_ON_ERROR(call, tag, ...) do { int e_ = (call); if (e_) return e_; } while (0)
#define ESP_RETURN_ON_FALSE(test, err, tag, ...) do { if (!(test)) return (err); } while (0)
#define ESP_ERROR_CHECK_WITHOUT_ABORT(call) ((void)(call))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGE(tag, ...) ((void)(tag))
#define pdMS_TO_TICKS(ms) (ms)
#define vTaskDelay(ticks) ((void)(ticks))
#define I2S_CHANNEL_DEFAULT_CONFIG(port, role) { .id = (port) }
#define I2S_STD_CLK_DEFAULT_CONFIG(rate) (rate)
#define I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(bits, mode) 0

typedef int i2c_master_bus_handle_t;
typedef int i2s_chan_handle_t;
typedef struct { uint64_t pin_bit_mask; int mode; } gpio_config_t;
typedef struct {
    int i2c_port, sda_io_num, scl_io_num, clk_source, glitch_ignore_cnt;
    struct { bool enable_internal_pullup; } flags;
} i2c_master_bus_config_t;
typedef struct { int port, addr, bus_handle, clock_speed_hz; } audio_codec_i2c_cfg_t;
typedef struct { int id, dma_desc_num, dma_frame_num; bool auto_clear_after_cb; } i2s_chan_config_t;
typedef struct {
    int clk_cfg, slot_cfg;
    struct { int mclk, bclk, ws, dout, din; } gpio_cfg;
} i2s_std_config_t;
typedef struct { int sample_rate, bits_per_sample, channel; } esp_codec_dev_sample_info_t;
typedef struct ctrl {
    int (*read_reg)(const struct ctrl *, int, int, uint8_t *, int);
    int (*write_reg)(const struct ctrl *, int, int, uint8_t *, int);
} audio_codec_ctrl_if_t;
typedef struct {
    const audio_codec_ctrl_if_t *ctrl_if;
    int codec_mode, pa_pin, mclk_div;
    bool use_mclk, no_dac_ref;
} es8311_codec_cfg_t;
typedef struct codec {
    int (*set_fs)(const struct codec *, esp_codec_dev_sample_info_t *);
    int (*get_reg)(const struct codec *, int, int *);
    int (*enable)(const struct codec *, bool);
    int (*set_mic_gain)(const struct codec *, float);
    int (*set_vol)(const struct codec *, float);
} audio_codec_if_t;

static unsigned pa_configs, buses, pairs, codecs, clocks;
static bool pa_high, codec_on, fail_rx, leak_bus;
static void during_open(void);

static int gpio_set_level(int pin, int high)
{
    assert(pin == 57);
    pa_high = high;
    return ESP_OK;
}
#define gpio_set_direction(pin, mode) ((void)(pin))
static int gpio_config(const gpio_config_t *cfg)
{
    assert(cfg->pin_bit_mask == (1ULL << 57) && !pa_high);
    ++pa_configs;
    during_open();
    return ESP_OK;
}
static int i2c_new_master_bus(const i2c_master_bus_config_t *cfg, int *bus)
{
    assert(!buses && !cfg->i2c_port && cfg->sda_io_num == 51 && cfg->scl_io_num == 50);
    *bus = ++buses;
    return ESP_OK;
}
static int i2c_del_master_bus(int bus)
{
    assert(bus && buses && !clocks && !codecs);
    if (leak_bus) return ESP_FAIL;
    --buses;
    return ESP_OK;
}
static int read_id(const struct ctrl *c, int reg, int n, uint8_t *out, int len)
{
    assert(c && n == 1 && len == 1);
    *out = reg == 0xfd ? 0x83 : 0x11;
    return ESP_OK;
}
static int reset_codec(const struct ctrl *c, int reg, int n, uint8_t *data, int len)
{
    assert(c && !reg && n == 1 && len == 1 && *data == 0x1f && clocks == 2);
    return ESP_OK;
}
static const struct ctrl *audio_codec_new_i2c_ctrl(audio_codec_i2c_cfg_t *cfg)
{
    static const struct ctrl ctrl = { read_id, reset_codec };
    assert(!cfg->port && cfg->bus_handle && cfg->addr == 0x30);
    return &ctrl;
}
#define audio_codec_delete_ctrl_if(ctrl) ((ctrl) ? ESP_OK : ESP_FAIL)
static int i2s_new_channel(i2s_chan_config_t *cfg, int *tx, int *rx)
{
    assert(!cfg->id && !pairs && buses);
    *tx = 1;
    *rx = 2;
    ++pairs;
    return ESP_OK;
}
static int i2s_channel_init_std_mode(int ch, const i2s_std_config_t *fmt)
{
    assert(ch && fmt->clk_cfg == 16000 && fmt->gpio_cfg.mclk == 52 &&
           fmt->gpio_cfg.bclk == 53 && fmt->gpio_cfg.ws == 55 &&
           fmt->gpio_cfg.dout == 56 && fmt->gpio_cfg.din == 54);
    return ESP_OK;
}
static int i2s_channel_enable(int ch)
{
    if (fail_rx && ch == 2) return ESP_FAIL;
    ++clocks;
    return ESP_OK;
}
static int i2s_channel_disable(int ch)
{
    assert(ch && !codec_on && !pa_high && clocks);
    --clocks;
    return ESP_OK;
}
static int i2s_del_channel(int ch)
{
    assert(!clocks && pairs);
    if (ch == 1) --pairs;
    return ESP_OK;
}
static int transfer(int ch, const void *buf, size_t len, size_t *done, int wait)
{
    assert(ch && buf && wait && codec_on);
    *done = len;
    return ESP_OK;
}
#define i2s_channel_read transfer
#define i2s_channel_write transfer
static int set_fs(const struct codec *c, esp_codec_dev_sample_info_t *fmt)
{
    assert(c && fmt->sample_rate == 16000);
    return ESP_OK;
}
static int get_reg(const struct codec *c, int reg, int *value)
{
    assert(c && (reg == 9 || reg == 10));
    *value = 12;
    return ESP_OK;
}
static int enable(const struct codec *c, bool on)
{
    assert(c && clocks == 2);
    codec_on = on;
    return ESP_OK;
}
static int gain(const struct codec *c, float value)
{
    assert(c && (value == -2 || value == 24));
    return ESP_OK;
}
static const struct codec *es8311_codec_new(es8311_codec_cfg_t *cfg)
{
    static const struct codec codec = { set_fs, get_reg, enable, gain, gain };
    assert(!codecs && cfg->pa_pin == -1 && cfg->ctrl_if && clocks == 2);
    ++codecs;
    return &codec;
}
static int audio_codec_delete_codec_if(const struct codec *c)
{
    assert(c && !codec_on && codecs);
    --codecs;
    return ESP_OK;
}

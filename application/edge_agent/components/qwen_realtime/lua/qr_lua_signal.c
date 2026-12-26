// SPDX-License-Identifier: Apache-2.0
#include "qr_hw.h"

#include <string.h>
#include "driver/rmt_tx.h"
#include "esp_private/rmt.h"
#include "esp_rom_sys.h"
#include "driver/pulse_cnt.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"

typedef struct {
    hw_device_t dev;
    rmt_channel_handle_t channel;
    uint32_t hz;
    bool enabled;
} pulse_tx_t;

static esp_err_t close_tx(hw_device_t *dev)
{
    pulse_tx_t *tx = (pulse_tx_t *)dev;
    if (tx->enabled) {
        esp_err_t err = rmt_disable(tx->channel);
        if (err != ESP_OK) return err;
        tx->enabled = false;
    }
    return tx->channel ? rmt_del_channel(tx->channel) : ESP_OK;
}

static int setup_tx(lua_State *L)
{
    int pin = hw_pin(L, 1);
    rmt_tx_channel_config_t cfg = {
        .gpio_num = pin, .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = hw_option(L, 2, 10000000, 1000000, 80000000),
        .mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL, .trans_queue_depth = 1,
    };
    hw_pad_t pad = {pin, "tx"};
    pulse_tx_t *tx = (pulse_tx_t *)hw_claim(L, HW_RMT, hw_free_id(L, HW_RMT, 4),
                                            &pad, 1, sizeof(*tx), close_tx);
    esp_err_t err = rmt_new_tx_channel(&cfg, &tx->channel);
    if (err == ESP_OK) err = rmt_get_channel_resolution(tx->channel, &tx->hz);
    if (err == ESP_OK) err = rmt_enable(tx->channel);
    tx->enabled = err == ESP_OK;
    return hw_ready(L, &tx->dev, err);
}

static int transmit(lua_State *L, pulse_tx_t *tx, rmt_encoder_handle_t enc,
                    const void *data, size_t len, bool latch)
{
    int64_t start = esp_timer_get_time();
    rmt_transmit_config_t cfg = {0};
    esp_err_t err = tx->enabled ? ESP_OK : rmt_enable(tx->channel);
    tx->enabled = err == ESP_OK;
    if (err == ESP_OK) err = rmt_transmit(tx->channel, enc, data, len, &cfg);
    if (err == ESP_OK) {
        do {
            err = rmt_tx_wait_all_done(tx->channel, 20);
        } while (err == ESP_ERR_TIMEOUT && claw_lua_current(claw_lua_context(L)));
        // Stop the ISR before releasing its encoder and the Lua-owned payload.
        if (err != ESP_OK && rmt_disable(tx->channel) == ESP_OK) tx->enabled = false;
        if (latch) esp_rom_delay_us(300);
    }
    rmt_del_encoder(enc);
    hw_account(L, start);
    return hw_result(L, err);
}

static int pulse_ticks(lua_State *L, int index, uint32_t hz)
{
    lua_rawgeti(L, 2, index);
    int us = hw_number(L, -1, 1, 32767);
    lua_pop(L, 1);
    int ticks = ((int64_t)us * hz + 500000) / 1000000;
    luaL_argcheck(L, ticks <= 32767, 2, "pulse too long");
    return ticks;
}

static int write_pulses(lua_State *L)
{
    pulse_tx_t *tx = (pulse_tx_t *)hw_get(L, HW_RMT, hw_pin(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    size_t n = lua_rawlen(L, 2);
    luaL_argcheck(L, n && !(n % 2), 2, "high/low pairs required");
    size_t bytes = n / 2 * sizeof(rmt_symbol_word_t);
    rmt_symbol_word_t *words = lua_newuserdatauv(L, bytes, 0);
    for (size_t i = 0; i < n; i += 2) {
        words[i / 2] = (rmt_symbol_word_t){
            .level0 = 1, .duration0 = pulse_ticks(L, i + 1, tx->hz),
            .level1 = 0, .duration1 = pulse_ticks(L, i + 2, tx->hz),
        };
    }
    rmt_encoder_handle_t enc;
    rmt_copy_encoder_config_t cfg = {};
    esp_err_t err = rmt_new_copy_encoder(&cfg, &enc);
    return err == ESP_OK ? transmit(L, tx, enc, words, bytes, false) : hw_result(L, err);
}

static int ws2812(lua_State *L)
{
    pulse_tx_t *tx = (pulse_tx_t *)hw_get(L, HW_RMT, hw_pin(L, 1));
    luaL_checktype(L, 2, LUA_TTABLE);
    size_t n = lua_rawlen(L, 2);
    luaL_argcheck(L, n > 0, 2, "empty rgb_list");
    uint8_t *grb = lua_newuserdatauv(L, 3 * n, 0);
    for (size_t i = 0; i < n; ++i) {
        lua_rawgeti(L, 2, i + 1);
        unsigned rgb = 0;
        if (lua_istable(L, -1)) {
            for (int j = 1; j <= 3; ++j) {
                lua_rawgeti(L, -1, j);
                rgb = rgb * 256 + hw_number(L, -1, 0, 255);
                lua_pop(L, 1);
            }
        } else {
            rgb = hw_number(L, -1, 0, 0xffffff);
        }
        grb[3 * i] = rgb >> 8;
        grb[3 * i + 1] = rgb >> 16;
        grb[3 * i + 2] = rgb;
        lua_pop(L, 1);
    }
    if (tx->hz < 3000000) return luaL_error(L, "resolution too low");
    unsigned short_ticks = (tx->hz * 3 + 5000000) / 10000000;
    unsigned long_ticks = (tx->hz * 9 + 5000000) / 10000000;
    rmt_bytes_encoder_config_t cfg = {
        .bit0 = {.level0 = 1, .duration0 = short_ticks, .duration1 = long_ticks},
        .bit1 = {.level0 = 1, .duration0 = long_ticks, .duration1 = short_ticks},
        .flags.msb_first = 1,
    };
    rmt_encoder_handle_t enc;
    esp_err_t err = rmt_new_bytes_encoder(&cfg, &enc);
    return err == ESP_OK ? transmit(L, tx, enc, grb, n * 3, true) : hw_result(L, err);
}

int qr_open_rmt(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"setup_tx", setup_tx}, {"write_pulses", write_pulses}, {"ws2812", ws2812}, {NULL, NULL},
    };
    return hw_module(L, HW_RMT, methods);
}

typedef struct {
    hw_device_t dev;
    pcnt_unit_handle_t unit;
    pcnt_channel_handle_t channel[2];
    bool enabled, started;
} counter_t;

static esp_err_t close_counter(hw_device_t *dev)
{
    counter_t *c = (counter_t *)dev;
    esp_err_t err;
    if (c->started) {
        err = pcnt_unit_stop(c->unit);
        if (err != ESP_OK) return err;
        c->started = false;
    }
    if (c->enabled) {
        err = pcnt_unit_disable(c->unit);
        if (err != ESP_OK) return err;
        c->enabled = false;
    }
    for (int i = 0; i < 2; ++i) {
        if (!c->channel[i]) continue;
        err = pcnt_del_channel(c->channel[i]);
        if (err != ESP_OK) return err;
        c->channel[i] = NULL;
    }
    return c->unit ? pcnt_del_unit(c->unit) : ESP_OK;
}

static int counter_setup(lua_State *L)
{
    int id = hw_number(L, 1, 0, 7), a = hw_pin(L, 2);
    int b = lua_isnoneornil(L, 3) ? -1 : hw_pin(L, 3);
    hw_pad_t pins[] = {{a, "a"}, {b, "b"}};
    counter_t *c = (counter_t *)hw_claim(L, HW_PCNT, id, pins, 2, sizeof(*c), close_counter);
    pcnt_unit_config_t cfg = {.group_id = id / 4, .low_limit = SHRT_MIN, .high_limit = SHRT_MAX};
    esp_err_t err = pcnt_new_unit(&cfg, &c->unit);
    for (int i = 0; err == ESP_OK && i < (b < 0 ? 1 : 2); ++i) {
        pcnt_chan_config_t ch = {.edge_gpio_num = pins[i].pin, .level_gpio_num = pins[1-i].pin};
        err = pcnt_new_channel(c->unit, &ch, &c->channel[i]);
        if (err != ESP_OK) break;
        err = pcnt_channel_set_edge_action(c->channel[i],
            i ? PCNT_CHANNEL_EDGE_ACTION_DECREASE : PCNT_CHANNEL_EDGE_ACTION_INCREASE,
            b < 0 ? PCNT_CHANNEL_EDGE_ACTION_HOLD :
            i ? PCNT_CHANNEL_EDGE_ACTION_INCREASE : PCNT_CHANNEL_EDGE_ACTION_DECREASE);
        if (err == ESP_OK && b >= 0) {
            err = pcnt_channel_set_level_action(c->channel[i], PCNT_CHANNEL_LEVEL_ACTION_INVERSE,
                                                PCNT_CHANNEL_LEVEL_ACTION_KEEP);
        }
    }
    if (err == ESP_OK) err = pcnt_unit_enable(c->unit);
    c->enabled = err == ESP_OK;
    if (err == ESP_OK) err = pcnt_unit_clear_count(c->unit);
    if (err == ESP_OK) err = pcnt_unit_start(c->unit);
    c->started = err == ESP_OK;
    return hw_ready(L, &c->dev, err);
}

static int counter_read(lua_State *L)
{
    counter_t *c = (counter_t *)hw_get(L, HW_PCNT, hw_number(L, 1, 0, 7));
    int count;
    esp_err_t err = pcnt_unit_get_count(c->unit, &count);
    if (err != ESP_OK) return hw_result(L, err);
    lua_pushinteger(L, count);
    return 1;
}

static int counter_clear(lua_State *L)
{
    counter_t *c = (counter_t *)hw_get(L, HW_PCNT, hw_number(L, 1, 0, 7));
    return hw_result(L, pcnt_unit_clear_count(c->unit));
}

int qr_open_pcnt(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"setup", counter_setup}, {"read", counter_read}, {"clear", counter_clear}, {NULL, NULL},
    };
    return hw_module(L, HW_PCNT, methods);
}

typedef struct {
    uint32_t id;
    bool ext;
    uint8_t len, data[8];
} can_msg_t;

typedef struct {
    hw_device_t dev;
    twai_node_handle_t node;
    QueueHandle_t rx, done;
    twai_frame_t tx;
    uint8_t payload[8];
    bool enabled, pending;
} can_bus_t;

static bool can_rx(twai_node_handle_t node, const twai_rx_done_event_data_t *event, void *arg)
{
    can_bus_t *bus = arg;
    can_msg_t msg = {0};
    twai_frame_t f = {.buffer = msg.data, .buffer_len = sizeof(msg.data)};
    if (twai_node_receive_from_isr(node, &f) != ESP_OK || f.header.fdf ||
        f.header.rtr || f.header.dlc > sizeof(msg.data)) return false;
    msg.id = f.header.id;
    msg.ext = f.header.ide;
    msg.len = f.header.dlc;
    BaseType_t woke = pdFALSE;
    xQueueSendFromISR(bus->rx, &msg, &woke);
    return woke == pdTRUE;
}

static bool can_tx_done(twai_node_handle_t node, const twai_tx_done_event_data_t *event, void *arg)
{
    can_bus_t *bus = arg;
    BaseType_t woke = pdFALSE;
    bool success = event->is_tx_success;
    xQueueSendFromISR(bus->done, &success, &woke);
    return woke == pdTRUE;
}

static esp_err_t close_can(hw_device_t *dev)
{
    can_bus_t *bus = (can_bus_t *)dev;
    if (bus->enabled) {
        esp_err_t err = twai_node_disable(bus->node);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err; // Already bus-off.
        bus->enabled = false;
    }
    if (bus->node) {
        esp_err_t err = twai_node_delete(bus->node);
        if (err != ESP_OK) return err;
    }
    if (bus->rx) vQueueDelete(bus->rx);
    if (bus->done) vQueueDelete(bus->done);
    return ESP_OK;
}

static int can_setup(lua_State *L)
{
    int id = hw_number(L, 1, 0, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    int tx = hw_pin_field(L, "tx", false), rx = hw_pin_field(L, "rx", false);
    twai_onchip_node_config_t cfg = {
        .io_cfg = {.tx = tx, .rx = rx, .quanta_clk_out = -1, .bus_off_indicator = -1},
        .bit_timing.bitrate = hw_field(L, "bitrate", 500000, 1000, 1000000),
        .fail_retry_cnt = 3, .tx_queue_depth = 1, .flags.no_receive_rtr = true,
    };
    hw_pad_t pins[] = {{tx, "tx"}, {rx, "rx"}};
    // IDF 6 allocates the physical controller. The Lua bus ID names its node handle.
    can_bus_t *bus = (can_bus_t *)hw_claim(L, HW_CAN, id, pins, 2, sizeof(*bus), close_can);
    bus->rx = xQueueCreate(16, sizeof(can_msg_t));
    bus->done = xQueueCreate(1, sizeof(bool));
    twai_event_callbacks_t cb = {.on_rx_done = can_rx, .on_tx_done = can_tx_done};
    esp_err_t err = bus->rx && bus->done ? twai_new_node_onchip(&cfg, &bus->node) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) err = twai_node_register_event_callbacks(bus->node, &cb, bus);
    if (err == ESP_OK) err = twai_node_enable(bus->node);
    bus->enabled = err == ESP_OK;
    return hw_ready(L, &bus->dev, err);
}

static int can_send(lua_State *L)
{
    can_bus_t *bus = (can_bus_t *)hw_get(L, HW_CAN, hw_number(L, 1, 0, 1));
    bool ext = lua_toboolean(L, 4);
    int id = hw_number(L, 2, 0, ext ? 0x1fffffff : 0x7ff);
    size_t len;
    const char *data = luaL_checklstring(L, 3, &len);
    luaL_argcheck(L, len <= 8, 3, "classic CAN payload too long");
    // IDF keeps the frame pointer until TX completion, even after a Lua timeout.
    bool success;
    if (bus->pending && xQueueReceive(bus->done, &success, 0) != pdTRUE)
        return hw_result(L, ESP_ERR_TIMEOUT);
    memcpy(bus->payload, data, len);
    bus->tx = (twai_frame_t){
        .header = {.id = id, .ide = ext, .dlc = len}, .buffer = bus->payload, .buffer_len = len,
    };
    esp_err_t err = twai_node_transmit(bus->node, &bus->tx, 0);
    bus->pending = err == ESP_OK;
    if (!bus->pending) return hw_result(L, err);
    if (!hw_receive(L, bus->done, &success, esp_timer_get_time() + 100000))
        return hw_result(L, ESP_ERR_TIMEOUT);
    bus->pending = false;
    return hw_result(L, success ? ESP_OK : ESP_FAIL);
}

static int can_recv(lua_State *L)
{
    can_bus_t *bus = (can_bus_t *)hw_get(L, HW_CAN, hw_number(L, 1, 0, 1));
    can_msg_t msg;
    if (!hw_receive(L, bus->rx, &msg, hw_until(L, 2))) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 3);
    lua_pushinteger(L, msg.id); lua_setfield(L, -2, "id");
    lua_pushboolean(L, msg.ext); lua_setfield(L, -2, "ext");
    lua_pushlstring(L, (const char *)msg.data, msg.len); lua_setfield(L, -2, "data");
    return 1;
}

int qr_open_can(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"setup", can_setup}, {"send", can_send}, {NULL, NULL},
    };
    hw_module(L, HW_CAN, methods);
    return hw_poll_method(L, "recv", can_recv, 2);
}

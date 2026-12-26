// SPDX-License-Identifier: Apache-2.0
#include "qr_hw.h"

#include <string.h>
#include "driver/i2c_master.h"
#include "driver/rtc_io.h"
#include "driver/spi_master.h"
#include "driver/uart.h"

typedef struct {
    hw_device_t dev;
    i2c_master_bus_handle_t bus;
    int hz;
} wire_t;

static esp_err_t close_wire(hw_device_t *dev)
{
    wire_t *wire = (wire_t *)dev;
    return wire->bus ? i2c_del_master_bus(wire->bus) : ESP_OK;
}

static int wire_id(lua_State *L)
{
    int bus = hw_number(L, 1, 0, 2);
    if (!bus) return luaL_error(L, "pin_denied");
    return bus;
}

static int setup_wire(lua_State *L)
{
    int bus = wire_id(L), sda = hw_pin(L, 2), scl = hw_pin(L, 3);
    int hz = hw_option(L, 4, 100000, 1, 1000000);
    // The third controller on S31 is LP I2C, routed only via the RTC matrix.
    if (bus == LP_I2C_NUM_0 && (!rtc_gpio_is_valid_gpio(sda) || !rtc_gpio_is_valid_gpio(scl)))
        return luaL_error(L, "pin_denied");
    hw_pad_t pins[] = {{sda, "sda"}, {scl, "scl"}};
    wire_t *wire = (wire_t *)hw_claim(L, HW_I2C, bus, pins, 2, sizeof(*wire), close_wire);
    wire->hz = hz;
    i2c_master_bus_config_t cfg = {
        .i2c_port = bus, .sda_io_num = sda, .scl_io_num = scl, .glitch_ignore_cnt = 7,
        .clk_source = I2C_CLK_SRC_DEFAULT, .flags.enable_internal_pullup = true,
    };
    if (bus == LP_I2C_NUM_0) cfg.lp_source_clk = LP_I2C_SCLK_DEFAULT;
    int64_t start = esp_timer_get_time();
    esp_err_t err = i2c_new_master_bus(&cfg, &wire->bus);
    hw_account(L, start);
    return hw_ready(L, &wire->dev, err);
}

static int scan(lua_State *L)
{
    wire_t *wire = (wire_t *)hw_get(L, HW_I2C, wire_id(L));
    lua_newtable(L);
    int n = 0;
    for (int addr = 8; addr < 0x78; ++addr) {
        if (!claw_lua_current(claw_lua_context(L))) return luaL_error(L, "cancelled");
        int64_t start = esp_timer_get_time();
        esp_err_t err = i2c_master_probe(wire->bus, addr, 30);
        hw_account(L, start);
        if (err == ESP_ERR_NOT_FOUND) continue;
        if (err != ESP_OK) return hw_result(L, err);
        lua_pushinteger(L, addr);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

static int wire_io(lua_State *L, bool read, bool reg)
{
    wire_t *wire = (wire_t *)hw_get(L, HW_I2C, wire_id(L));
    int addr = hw_number(L, 2, 0, 127);
    uint8_t index = reg ? hw_number(L, 3, 0, 255) : 0;
    int arg = reg ? 4 : 3;
    size_t len;
    uint8_t *rx = NULL;
    const uint8_t *tx = NULL;
    if (read) {
        len = hw_number(L, arg, 1, INT_MAX);
        rx = lua_newuserdatauv(L, len, 0);
    } else {
        tx = (const uint8_t *)luaL_checklstring(L, arg, &len);
        if (reg) {
            uint8_t *frame = lua_newuserdatauv(L, len + 1, 0);
            frame[0] = index;
            memcpy(frame + 1, tx, len);
            tx = frame;
            ++len;
        }
    }
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = wire->hz,
    };
    i2c_master_dev_handle_t device;
    int64_t start = esp_timer_get_time();
    esp_err_t err = i2c_master_bus_add_device(wire->bus, &cfg, &device);
    if (err == ESP_OK) {
        if (!read) err = i2c_master_transmit(device, tx, len, 250);
        else if (reg) err = i2c_master_transmit_receive(device, &index, 1, rx, len, 250);
        else err = i2c_master_receive(device, rx, len, 250);
        i2c_master_bus_rm_device(device);
    }
    hw_account(L, start);
    if (err != ESP_OK || !read) return hw_result(L, err);
    lua_pushlstring(L, (const char *)rx, len);
    return 1;
}

static int wire_write(lua_State *L) { return wire_io(L, false, false); }
static int wire_read(lua_State *L) { return wire_io(L, true, false); }
static int wire_write_reg(lua_State *L) { return wire_io(L, false, true); }
static int wire_read_reg(lua_State *L) { return wire_io(L, true, true); }

int qr_open_i2c(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"setup", setup_wire}, {"scan", scan}, {"read", wire_read}, {"write", wire_write},
        {"read_reg", wire_read_reg}, {"write_reg", wire_write_reg}, {NULL, NULL}
    };
    return hw_module(L, HW_I2C, methods);
}

typedef struct {
    hw_device_t dev;
    spi_host_device_t host;
    spi_device_handle_t device;
    bool started, tx, rx;
} serial_bus_t;

static esp_err_t close_spi(hw_device_t *dev)
{
    serial_bus_t *spi = (serial_bus_t *)dev;
    if (spi->device) {
        esp_err_t err = spi_bus_remove_device(spi->device);
        if (err != ESP_OK) return err;
        spi->device = NULL;
    }
    return spi->started ? spi_bus_free(spi->host) : ESP_OK;
}

static int setup_spi(lua_State *L)
{
    int bus = hw_number(L, 1, 2, 3);
    luaL_checktype(L, 2, LUA_TTABLE);
    int sck = hw_pin_field(L, "sck", false);
    int mosi = hw_pin_field(L, "mosi", true), miso = hw_pin_field(L, "miso", true);
    int cs = hw_pin_field(L, "cs", true);
    spi_device_interface_config_t cfg = {
        .clock_speed_hz = hw_field(L, "freq_hz", 1000000, 1, INT_MAX),
        .mode = hw_field(L, "mode", 0, 0, 3), .spics_io_num = cs, .queue_size = 1,
    };
    spi_bus_config_t pins = {
        .sclk_io_num = sck, .mosi_io_num = mosi, .miso_io_num = miso,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .data4_io_num = -1, .data5_io_num = -1,
        .data6_io_num = -1, .data7_io_num = -1, .max_transfer_sz = 8192,
    };
    hw_pad_t pads[] = {{sck, "sck"}, {mosi, "mosi"}, {miso, "miso"}, {cs, "cs"}};
    serial_bus_t *spi = (serial_bus_t *)hw_claim(L, HW_SPI, bus, pads, 4, sizeof(*spi), close_spi);
    spi->host = bus == 2 ? SPI2_HOST : SPI3_HOST;
    spi->tx = mosi >= 0;
    spi->rx = miso >= 0;
    esp_err_t err = spi_bus_initialize(spi->host, &pins, SPI_DMA_CH_AUTO);
    spi->started = err == ESP_OK;
    if (spi->started) err = spi_bus_add_device(spi->host, &cfg, &spi->device);
    return hw_ready(L, &spi->dev, err);
}

static int spi_io(lua_State *L, bool write, bool read)
{
    serial_bus_t *spi = (serial_bus_t *)hw_get(L, HW_SPI, hw_number(L, 1, 2, 3));
    if ((read && !spi->rx) || (write && !spi->tx)) return hw_result(L, ESP_ERR_INVALID_STATE);
    size_t len;
    const char *tx = write ? luaL_checklstring(L, 2, &len) : NULL;
    if (!write) len = hw_number(L, 2, 1, 8192);
    luaL_argcheck(L, len && len <= 8192, 2, "invalid transfer size");
    void *rx = read ? lua_newuserdatauv(L, len, 0) : NULL;
    spi_transaction_t t = {.length = len * 8, .tx_buffer = tx, .rx_buffer = rx};
    int64_t start = esp_timer_get_time();
    esp_err_t err = spi_device_transmit(spi->device, &t);
    hw_account(L, start);
    if (!read || err != ESP_OK) return hw_result(L, err);
    lua_pushlstring(L, rx, len);
    return 1;
}

static int transfer(lua_State *L) { return spi_io(L, true, true); }
static int write_spi(lua_State *L) { return spi_io(L, true, false); }
static int read_spi(lua_State *L) { return spi_io(L, false, true); }

int qr_open_spi(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"setup", setup_spi}, {"transfer", transfer}, {"write", write_spi}, {"read", read_spi}, {NULL, NULL}
    };
    return hw_module(L, HW_SPI, methods);
}

typedef struct {
    hw_device_t dev;
    bool installed;
} port_t;

static esp_err_t close_port(hw_device_t *dev)
{
    return ((port_t *)dev)->installed ? uart_driver_delete(dev->id) : ESP_OK;
}

static int port_id(lua_State *L)
{
    int port = hw_number(L, 1, 0, 3);
    if (!port) return luaL_error(L, "pin_denied");
    return port;
}

static int setup_port(lua_State *L)
{
    static const char *const names[] = {"none", "even", "odd", NULL};
    static const uart_parity_t parity[] = {UART_PARITY_DISABLE, UART_PARITY_EVEN, UART_PARITY_ODD};
    int id = port_id(L);
    luaL_checktype(L, 2, LUA_TTABLE);
    int tx = hw_pin_field(L, "tx", false), rx = hw_pin_field(L, "rx", false);
    lua_getfield(L, 2, "parity");
    int parity_index = luaL_checkoption(L, -1, "none", names);
    lua_pop(L, 1);
    uart_config_t cfg = {
        .baud_rate = hw_field(L, "baud", 115200, 1, INT_MAX),
        .data_bits = UART_DATA_5_BITS + hw_field(L, "bits", 8, 5, 8) - 5,
        .parity = parity[parity_index],
        .stop_bits = hw_field(L, "stop", 1, 1, 2) == 1 ? UART_STOP_BITS_1 : UART_STOP_BITS_2,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT,
    };
    hw_pad_t pins[] = {{tx, "tx"}, {rx, "rx"}};
    port_t *port = (port_t *)hw_claim(L, HW_UART, id, pins, 2, sizeof(*port), close_port);
    esp_err_t err = uart_driver_install(id, 2048, 0, 0, NULL, 0);
    port->installed = err == ESP_OK;
    if (err == ESP_OK) err = uart_param_config(id, &cfg);
    if (err == ESP_OK) err = uart_set_pin(id, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    return hw_ready(L, &port->dev, err);
}

static int port(lua_State *L)
{
    return hw_get(L, HW_UART, port_id(L))->id;
}

static int write_port(lua_State *L)
{
    int id = port(L);
    size_t len;
    const char *data = luaL_checklstring(L, 2, &len);
    int64_t start = esp_timer_get_time();
    size_t sent = 0;
    while (sent < len && claw_lua_current(claw_lua_context(L))) {
        int count = uart_tx_chars(id, data + sent, len - sent);
        if (count < 0) break;
        sent += count;
        if (sent < len) vTaskDelay(1);
    }
    hw_account(L, start);
    if (sent != len) return hw_result(L, ESP_FAIL);
    lua_pushinteger(L, sent);
    return 1;
}

static int read_port(lua_State *L)
{
    int id = port(L);
    int len = hw_number(L, 2, 1, INT_MAX);
    int64_t until = hw_until(L, 3);
    if (claw_lua_context(L)->mode == CLAW_FLEET) {
        size_t buffered;
        esp_err_t err = uart_get_buffered_data_len(id, &buffered);
        if (err != ESP_OK) return hw_result(L, err);
        if (!buffered) {
            lua_pushliteral(L, "");
            return 1;
        }
        if (buffered < (size_t)len) len = buffered;
    }
    char *buf = lua_newuserdatauv(L, len, 0);
    int64_t start = esp_timer_get_time();
    int n;
    do {
        n = uart_read_bytes(id, buf, 1, hw_ticks(until));
    } while (n == 0 && esp_timer_get_time() < until && claw_lua_current(claw_lua_context(L)));
    if (n == 1 && len > 1) {
        int extra = uart_read_bytes(id, buf + 1, len - 1, 0);
        if (extra > 0) n += extra;
    }
    hw_account(L, start);
    if (n < 0) return hw_result(L, ESP_FAIL);
    lua_pushlstring(L, buf, n);
    return 1;
}

static int available(lua_State *L)
{
    size_t bytes;
    esp_err_t err = uart_get_buffered_data_len(port(L), &bytes);
    if (err != ESP_OK) return hw_result(L, err);
    lua_pushinteger(L, bytes);
    return 1;
}

static int flush(lua_State *L)
{
    return hw_result(L, uart_flush_input(port(L)));
}

int qr_open_uart(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"setup", setup_port}, {"write", write_port},
        {"available", available}, {"flush", flush}, {NULL, NULL}
    };
    hw_module(L, HW_UART, methods);
    return hw_poll_method(L, "read", read_port, 3);
}

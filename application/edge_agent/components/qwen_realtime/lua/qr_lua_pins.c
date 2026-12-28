// SPDX-License-Identifier: Apache-2.0
#include "qr_hw.h"

#include <string.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali_scheme.h"
#include "hal/adc_hal_common.h"
#include "soc/adc_channel.h"

typedef struct {
    hw_device_t dev;
    bool output;
    unsigned level;
    uintptr_t irq;
} digital_t;

typedef struct {
    uintptr_t token;
    int level;
    int64_t ts_ms;
} edge_t;

static QueueHandle_t edges;
static uintptr_t sequence;

static void edge_isr(void *arg)
{
    uintptr_t token = (uintptr_t)arg;
    edge_t edge = {token, gpio_get_level(token & 0xff), esp_timer_get_time() / 1000};
    BaseType_t wake = pdFALSE;
    xQueueSendFromISR(edges, &edge, &wake);
    if (wake) portYIELD_FROM_ISR();
}

static esp_err_t detach(hw_device_t *dev)
{
    digital_t *gpio = (digital_t *)dev;
    if (!gpio->irq) return ESP_OK;
    esp_err_t err = gpio_isr_handler_remove(dev->id);
    if (err == ESP_OK) gpio->irq = 0;
    return err;
}

static int setup_gpio(lua_State *L)
{
    static const char *const modes[] = {"in", "out", "od", "in_pullup", "in_pulldown", NULL};
    static const char *const pulls[] = {"none", "up", "down", NULL};
    int pin = hw_pin(L, 1);
    int mode = luaL_checkoption(L, 2, NULL, modes);
    int pull = luaL_checkoption(L, 3, mode == 3 ? "up" : mode == 4 ? "down" : "none", pulls);
    if (pin == BOARD_GPIO_BOOT && (mode != 0 || pull != 0)) return luaL_error(L, "pin_denied");
    hw_pad_t pad = {pin, modes[mode]};
    int64_t start = esp_timer_get_time();
    digital_t *gpio = (digital_t *)hw_claim(L, HW_GPIO, pin, &pad, 1, sizeof(*gpio), detach);
    gpio->output = mode == 1 || mode == 2;
    gpio_config_t config = {
        .pin_bit_mask = 1ULL << pin,
        .mode = mode == 1 ? GPIO_MODE_INPUT_OUTPUT : mode == 2 ? GPIO_MODE_INPUT_OUTPUT_OD : GPIO_MODE_INPUT,
        .pull_up_en = pull == 1 || pin == BOARD_GPIO_BOOT,
        .pull_down_en = pull == 2,
    };
    if (gpio->output) gpio_set_level(pin, 0);
    esp_err_t err = gpio_config(&config);
    hw_account(L, start);
    return hw_ready(L, &gpio->dev, err);
}

static int read_gpio(lua_State *L)
{
    int pin = hw_pin(L, 1);
    if (pin != BOARD_GPIO_BOOT) hw_get(L, HW_GPIO, pin);
    lua_pushinteger(L, gpio_get_level(pin));
    return 1;
}

static int set_gpio(lua_State *L, bool toggle)
{
    int pin = hw_pin(L, 1);
    if (pin == BOARD_GPIO_BOOT) return luaL_error(L, "pin_denied");
    digital_t *gpio = (digital_t *)hw_get(L, HW_GPIO, pin);
    if (!gpio->output) return luaL_error(L, "pin_denied");
    unsigned level = toggle ? !gpio->level : hw_number(L, 2, 0, 1);
    esp_err_t err = gpio_set_level(pin, level);
    if (err == ESP_OK) gpio->level = level;
    return hw_result(L, err);
}

static int write_gpio(lua_State *L) { return set_gpio(L, false); }
static int toggle_gpio(lua_State *L) { return set_gpio(L, true); }

static int attach_irq(lua_State *L)
{
    static const char *const names[] = {"rising", "falling", "both", NULL};
    static const gpio_int_type_t types[] = {GPIO_INTR_POSEDGE, GPIO_INTR_NEGEDGE, GPIO_INTR_ANYEDGE};
    int pin = hw_pin(L, 1);
    if (pin == BOARD_GPIO_BOOT) return luaL_error(L, "pin_denied");
    digital_t *gpio = (digital_t *)hw_get(L, HW_GPIO, pin);
    int type = luaL_checkoption(L, 2, NULL, names);
    if (!edges) {
        esp_err_t install = gpio_install_isr_service(0);
        if (install != ESP_OK && install != ESP_ERR_INVALID_STATE) return hw_result(L, install);
        edges = xQueueCreate(32, sizeof(edge_t));
        if (!edges) return hw_result(L, ESP_ERR_NO_MEM);
    }
    esp_err_t err = detach(&gpio->dev);
    if (err == ESP_OK) err = gpio_set_intr_type(pin, types[type]);
    uintptr_t token = (++sequence << 8) | pin;
    if (err == ESP_OK) err = gpio_isr_handler_add(pin, edge_isr, (void *)token);
    if (err == ESP_OK) gpio->irq = token;
    return hw_result(L, err);
}

static int detach_irq(lua_State *L)
{
    int pin = hw_pin(L, 1);
    if (pin == BOARD_GPIO_BOOT) return luaL_error(L, "pin_denied");
    return hw_result(L, detach(hw_get(L, HW_GPIO, pin)));
}

static int poll_irq(lua_State *L)
{
    int64_t until = hw_until(L, 1);
    edge_t event;
    while (edges && hw_receive(L, edges, &event, until)) {
        int pin = event.token & 0xff;
        hw_device_t *dev = hw_at(pin);
        if (!dev || dev->owner != HW_GPIO || ((digital_t *)dev)->irq != event.token) continue;
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, pin); lua_setfield(L, -2, "pin");
        lua_pushinteger(L, event.level); lua_setfield(L, -2, "level");
        lua_pushinteger(L, event.ts_ms); lua_setfield(L, -2, "ts_ms");
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

int qr_open_gpio(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"setup", setup_gpio}, {"read", read_gpio}, {"write", write_gpio}, {"toggle", toggle_gpio},
        {"attach_irq", attach_irq}, {"detach_irq", detach_irq}, {NULL, NULL}
    };
    hw_module(L, HW_GPIO, methods);
    return hw_poll_method(L, "poll_irq", poll_irq, 1);
}

typedef struct {
    hw_device_t dev;
    int timer, bits;
    bool running;
} pwm_t;

static struct {
    int hz, bits, users;
} timers[SOC_LEDC_TIMER_NUM];

static void drop_timer(int timer)
{
    if (timer < 0 || --timers[timer].users) return;
    ledc_timer_pause(LEDC_LOW_SPEED_MODE, timer);
    ledc_timer_config(&(ledc_timer_config_t){
        .speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = timer, .deconfigure = true
    });
}

static esp_err_t close_pwm(hw_device_t *dev)
{
    pwm_t *pwm = (pwm_t *)dev;
    if (pwm->running) {
        ledc_stop(LEDC_LOW_SPEED_MODE, dev->id, 0);
        esp_err_t err = ledc_channel_config(&(ledc_channel_config_t){
            .speed_mode = LEDC_LOW_SPEED_MODE, .channel = dev->id, .deconfigure = true
        });
        if (err != ESP_OK) return err;
    }
    drop_timer(pwm->timer);
    return ESP_OK;
}

// Equal clocks share a timer. Retuning one output must not retune its neighbours.
static esp_err_t tune(pwm_t *pwm, int hz)
{
    int old = pwm->timer, next = -1;
    for (int i = 0; i < SOC_LEDC_TIMER_NUM; ++i) {
        if (!timers[i].users) next = i;
        else if (timers[i].hz == hz && timers[i].bits == pwm->bits) {
            next = i;
            break;
        }
    }
    if (next >= 0 && next == old) return ESP_OK;
    if (old >= 0 && timers[old].users == 1 && (next < 0 || !timers[next].users)) {
        esp_err_t err = ledc_set_freq(LEDC_LOW_SPEED_MODE, old, hz);
        if (err == ESP_OK) timers[old].hz = hz;
        return err;
    }
    if (next < 0) return ESP_ERR_NOT_FOUND;
    if (!timers[next].users) {
        ledc_timer_config_t cfg = {
            .speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = next, .duty_resolution = pwm->bits,
            .freq_hz = hz, .clk_cfg = LEDC_AUTO_CLK,
        };
        esp_err_t err = ledc_timer_config(&cfg);
        if (err != ESP_OK) return err;
        timers[next].hz = hz;
        timers[next].bits = pwm->bits;
    }
    ++timers[next].users;
    if (pwm->running) {
        esp_err_t err = ledc_bind_channel_timer(LEDC_LOW_SPEED_MODE, pwm->dev.id, next);
        if (err != ESP_OK) {
            drop_timer(next);
            return err;
        }
    }
    pwm->timer = next;
    drop_timer(old);
    return ESP_OK;
}

static lua_Number percentage(lua_State *L, int index, int max)
{
    lua_Number value = luaL_checknumber(L, index);
    luaL_argcheck(L, value >= 0 && value <= max, index, "out of range");
    return value;
}

static uint32_t duty_count(int bits, lua_Number pct)
{
    uint32_t top = 1u << bits;
    uint32_t duty = (uint32_t)(pct * top / 100 + 0.5);
    return bits == SOC_LEDC_TIMER_BIT_WIDTH && duty == top ? top - 1 : duty;
}

static int start_pwm(lua_State *L, int pin, int hz, lua_Number duty, int bits)
{
    int channel = hw_free_id(L, HW_PWM, SOC_LEDC_CHANNEL_NUM);
    hw_pad_t pad = {pin, "ledc"};
    int64_t start = esp_timer_get_time();
    pwm_t *pwm = (pwm_t *)hw_claim(L, HW_PWM, channel, &pad, 1, sizeof(*pwm), close_pwm);
    pwm->bits = bits;
    pwm->timer = -1;
    esp_err_t err = tune(pwm, hz);
    if (err == ESP_OK) {
        ledc_channel_config_t cfg = {
            .gpio_num = pin, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = channel,
            .timer_sel = pwm->timer, .duty = duty_count(bits, duty),
        };
        err = ledc_channel_config(&cfg);
        pwm->running = err == ESP_OK;
    }
    hw_account(L, start);
    return hw_ready(L, &pwm->dev, err);
}

static int setup_pwm(lua_State *L)
{
    int pin = hw_pin(L, 1), hz = hw_number(L, 2, 1, INT_MAX);
    lua_Number duty = lua_isnoneornil(L, 3) ? 0 : percentage(L, 3, 100);
    return start_pwm(L, pin, hz, duty, hw_option(L, 4, 10, 1, SOC_LEDC_TIMER_BIT_WIDTH));
}

static esp_err_t apply_duty(pwm_t *pwm, lua_Number pct)
{
    esp_err_t err = ledc_set_duty(LEDC_LOW_SPEED_MODE, pwm->dev.id, duty_count(pwm->bits, pct));
    return err == ESP_OK ? ledc_update_duty(LEDC_LOW_SPEED_MODE, pwm->dev.id) : err;
}

static int pwm_duty(lua_State *L)
{
    pwm_t *pwm = (pwm_t *)hw_get(L, HW_PWM, hw_pin(L, 1));
    return hw_result(L, apply_duty(pwm, percentage(L, 2, 100)));
}

static int pwm_freq(lua_State *L)
{
    pwm_t *pwm = (pwm_t *)hw_get(L, HW_PWM, hw_pin(L, 1));
    return hw_result(L, tune(pwm, hw_number(L, 2, 1, INT_MAX)));
}

static int pwm_servo(lua_State *L)
{
    int pin = hw_pin(L, 1);
    lua_Number duty = 2.5 + percentage(L, 2, 180) / 18;
    if (!hw_at(pin)) return start_pwm(L, pin, 50, duty, 14);
    pwm_t *pwm = (pwm_t *)hw_get(L, HW_PWM, pin);
    esp_err_t err = tune(pwm, 50);
    return hw_result(L, err == ESP_OK ? apply_duty(pwm, duty) : err);
}

int qr_open_pwm(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"setup", setup_pwm}, {"freq", pwm_freq}, {"duty", pwm_duty}, {"servo", pwm_servo}, {NULL, NULL}
    };
    return hw_module(L, HW_PWM, methods);
}

_Static_assert(ADC1_CHANNEL_0_GPIO_NUM == 42 && ADC1_CHANNEL_7_GPIO_NUM == 49, "J2 ADC1");
typedef struct {
    hw_device_t dev;
    int range_mv;
} analog_t;

static adc_oneshot_unit_handle_t adc;
static adc_cali_handle_t cal;
static int adc_users;

static esp_err_t close_adc(hw_device_t *dev)
{
    if (adc_users == 1 && adc) {
        esp_err_t err = adc_oneshot_del_unit(adc);
        if (err != ESP_OK) return err;
        adc = NULL;
        if (cal) adc_cali_delete_scheme_line_fitting(cal);
        cal = NULL;
    }
    --adc_users;
    return ESP_OK;
}

static int setup_adc(lua_State *L)
{
    int pin = hw_pin(L, 1);
    if (pin < 42 || pin > 49) return luaL_error(L, "pin_denied");
    int db = hw_option(L, 2, 12, 0, 12);
    luaL_argcheck(L, db == 0 || db == 2 || db == 6 || db == 12, 2, "invalid attenuation");
    hw_pad_t pad = {pin, "adc1"};
    int64_t start = esp_timer_get_time();
    analog_t *a = (analog_t *)hw_claim(L, HW_ADC, pin - 42, &pad, 1, sizeof(*a), close_adc);
    // S31 has one physical range. The Lua attenuation selector scales only the
    // 12-bit view, relative to full scale at 12 dB. Millivolts remain physical.
    a->range_mv = db == 12 ? 2000 : db == 6 ? 1002 : db == 2 ? 632 : 502;
    ++adc_users;
    esp_err_t err = ESP_OK;
    if (!adc) {
        adc_oneshot_unit_init_cfg_t cfg = {.unit_id = ADC_UNIT_1};
        err = adc_oneshot_new_unit(&cfg, &adc);
        adc_cali_line_fitting_config_t fit = {
            .unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_0, .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        if (err == ESP_OK) adc_cali_create_scheme_line_fitting(&fit, &cal);
    }
    adc_oneshot_chan_cfg_t channel = {.atten = ADC_ATTEN_DB_0, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (err == ESP_OK) err = adc_oneshot_config_channel(adc, a->dev.id, &channel);
    hw_account(L, start);
    return hw_ready(L, &a->dev, err);
}

static int sample(lua_State *L, bool millivolts)
{
    analog_t *a = (analog_t *)hw_get(L, HW_ADC, hw_pin(L, 1));
    int channel = a->dev.id, raw, mv;
    int64_t start = esp_timer_get_time();
    esp_err_t err = adc_oneshot_read(adc, channel, &raw);
    hw_account(L, start);
    if (err != ESP_OK) return hw_result(L, err);
    if (millivolts && cal && adc_cali_chan_raw_to_voltage(cal, channel, raw, &mv) == ESP_OK) {
        lua_pushinteger(L, mv);
    } else {
        // Match IDF 6.1.1's S31 line-fitting transfer before eFuse correction:
        // fold the 17 comparator bits, reverse N inputs, 4393 codes per 4 V.
        int code = adc_hal_sw_weight_apply(ADC_UNIT_1, raw);
        if (!(channel & 1)) code = code < 2197 ? 4394 - code : 2197;
        int scaled = code * 4000 - 2000 * 4393;
        if (scaled < 0) scaled = 0;
        int value = millivolts ? (scaled + 2196) / 4393 :
                    (int)((int64_t)scaled * 4095 / (4393 * a->range_mv));
        lua_pushinteger(L, !millivolts && value > 4095 ? 4095 : value);
    }
    return 1;
}

static int raw_adc(lua_State *L) { return sample(L, false); }
static int mv_adc(lua_State *L) { return sample(L, true); }

int qr_open_adc(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"setup", setup_adc}, {"read", raw_adc}, {"read_mv", mv_adc}, {NULL, NULL}
    };
    return hw_module(L, HW_ADC, methods);
}

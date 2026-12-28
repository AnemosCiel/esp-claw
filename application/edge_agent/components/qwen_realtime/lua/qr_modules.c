// SPDX-License-Identifier: Apache-2.0
#include "qr_modules.h"

#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lua.h"
#include "lauxlib.h"
#include "qr_light.h"
#include "qr_lua.h"
#include "qr_time.h"
#include "qr_timer.h"
#include "qr_volume.h"
#include "qr_wake_guard.h"

static void check_current(lua_State *L)
{
    if (!claw_lua_current(claw_lua_context(L))) luaL_error(L, "cancelled");
}

static int bounded(lua_State *L, int index, int low, int high)
{
    lua_Integer n = luaL_checkinteger(L, index);
    luaL_argcheck(L, n >= low && n <= high, index, "out_of_range");
    return n;
}

static atomic_bool clock_synced;

void qr_time_mark_synced(void)
{
    atomic_store(&clock_synced, true);
}

int64_t qr_time_now(void)
{
    // A retained RTC value alone cannot confirm synchronization this boot.
    time_t t = atomic_load(&clock_synced) ? time(NULL) : 0;
    return t >= 1704067200 ? t : 0;
}

static int local_time(lua_State *L)
{
    lua_pushnil(L);
    time_t t = qr_time_now();
    if (!t) return 1;
    struct tm tm;
#ifdef _WIN32
    if (localtime_s(&tm, &t)) return 1;
#else
    if (!localtime_r(&t, &tm)) return 1;
#endif
    char text[20];
    if (strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &tm) != 19) return 1;
    lua_pushstring(L, text);
    return 1;
}

static int uptime(lua_State *L)
{
    lua_pushinteger(L, esp_timer_get_time() / 1000);
    return 1;
}

static int memory(lua_State *L)
{
    lua_createtable(L, 0, 2);
    lua_pushinteger(L, heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
    lua_setfield(L, -2, "internal_free_kb");
    lua_pushinteger(L, heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
    lua_setfield(L, -2, "psram_free_kb");
    return 1;
}

static int wifi(lua_State *L)
{
    wifi_ap_record_t ap = {0};
    esp_netif_ip_info_t info;
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    bool up = sta && esp_wifi_sta_get_ap_info(&ap) == ESP_OK &&
              esp_netif_get_ip_info(sta, &info) == ESP_OK && info.ip.addr;
    char ip[16] = "";
    if (up) esp_ip4addr_ntoa(&info.ip, ip, sizeof(ip));
    const char *ssid = (const char *)ap.ssid;
    size_t n = strnlen(ssid, sizeof(ap.ssid));
    lua_createtable(L, 0, 3);
    lua_pushboolean(L, up);
    lua_setfield(L, -2, "connected");
    lua_pushstring(L, ip);
    lua_setfield(L, -2, "ip");
    lua_pushlstring(L, ssid, up && s31_utf8(ssid, n) ? n : 0);
    lua_setfield(L, -2, "ssid");
    return 1;
}

static int log_line(lua_State *L)
{
    claw_lua_context_t *api = claw_lua_context(L);
    char line[129];
    size_t n = 0;
    for (int i = 1; i <= lua_gettop(L) && n < sizeof(line) - 1; ++i) {
        size_t len;
        const char *s = luaL_tolstring(L, i, &len);
        if (i > 1) line[n++] = ' ';
        for (size_t j = 0; j < len && n < sizeof(line) - 1; ++j)
            line[n++] = (unsigned char)s[j] < 32 || s[j] == 127 ? ' ' : s[j];
        lua_pop(L, 1);
    }
    while (n && !s31_utf8(line, n)) --n;
    line[n] = 0;
    ESP_LOGI("lua", "%s: %s", api->script, line);
    if (api->log) api->log(api->ctx, line);
    return 0;
}

static int open_sys(lua_State *L)
{
    static const luaL_Reg f[] = {{"time", local_time}, {"uptime_ms", uptime}, {"mem", memory},
                                 {"wifi", wifi}, {"log", log_line}, {NULL, NULL}};
    luaL_newlib(L, f);
    return 1;
}

static int light(lua_State *L, int r, int g, int b, int ms)
{
    const qr_lua_input_t *in = qr_lua_input(L);
    qr_light_guard_t guard = in && in->access ? in->access->light_current : NULL;
    check_current(L);
    if ((guard && !guard(true)) || !qr_light_pattern(r, g, b, ms, claw_lua_context(L)->epoch, guard))
        return luaL_error(L, "light_busy");
    lua_pushboolean(L, 1);
    return 1;
}

static int led_set(lua_State *L)
{
    return light(L, bounded(L, 1, 0, 255), bounded(L, 2, 0, 255), bounded(L, 3, 0, 255), 0);
}

static int led_off(lua_State *L) { return light(L, 0, 0, 0, 0); }

static int blink(lua_State *L)
{
    return light(L, bounded(L, 1, 0, 255), bounded(L, 2, 0, 255), bounded(L, 3, 0, 255),
                 bounded(L, 4, 1, INT_MAX));
}

static int open_led(lua_State *L)
{
    static const luaL_Reg f[] = {{"set", led_set}, {"off", led_off}, {"blink", blink}, {NULL, NULL}};
    luaL_newlib(L, f);
    return 1;
}

static int volume(lua_State *L)
{
    if (!lua_isnoneornil(L, 1)) {
        check_current(L);
        if (!qr_volume_set_guarded(bounded(L, 1, 0, 100), -1, NULL, NULL))
            return luaL_error(L, "volume_failed");
    }
    lua_pushinteger(L, qr_volume_get().level);
    return 1;
}

static int mute(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TBOOLEAN);
    check_current(L);
    lua_pushboolean(L, qr_volume_set_guarded(-1, lua_toboolean(L, 1), NULL, NULL));
    return 1;
}

static int beep(lua_State *L)
{
    static const char *const kinds[] = {"tool", "sleep", "fault", "alarm", NULL};
    int kind = luaL_checkoption(L, 1, NULL, kinds);
    check_current(L);
    lua_pushboolean(L, qr_service_beep(kind));
    return 1;
}

static int wake_guard(lua_State *L)
{
    static const char *const modes[] = {"normal", "strict", NULL};
    bool strict = luaL_checkoption(L, 1, NULL, modes);
    int minutes = qr_guard_minutes(strict, luaL_optinteger(L, 2, 60));
    const qr_lua_input_t *in = qr_lua_input(L);
    check_current(L);
    minutes = qr_wake_guard_set(strict, minutes);
    if (in && in->access) in->access->strict_view = strict ? in->view : NULL;
    lua_createtable(L, 0, 4);
    lua_pushboolean(L, strict);
    lua_setfield(L, -2, "active");
    lua_pushboolean(L, strict);
    lua_setfield(L, -2, "requires_double_wake");
    lua_pushstring(L, modes[strict]);
    lua_setfield(L, -2, "mode");
    lua_pushinteger(L, minutes);
    lua_setfield(L, -2, "minutes_remaining");
    return 1;
}

static int open_audio(lua_State *L)
{
    static const luaL_Reg f[] = {{"volume", volume}, {"mute", mute}, {"beep", beep},
                                 {"wake_guard", wake_guard}, {NULL, NULL}};
    luaL_newlib(L, f);
    return 1;
}

static int timer_set(lua_State *L)
{
    int seconds = bounded(L, 1, 5, 10800);
    size_t n;
    const char *label = luaL_optlstring(L, 2, "", &n);
    if (n > QR_TIMER_LABEL_BYTES || !s31_utf8(label, n)) return luaL_error(L, "invalid_label");
    check_current(L);
    int id = qr_timer_set(seconds, label);
    if (id < 0) return luaL_error(L, "timer_failed");
    if (id) lua_pushinteger(L, id);
    else lua_pushnil(L);
    return 1;
}

static int timer_list(lua_State *L)
{
    qr_timer_info_t items[QR_TIMER_COUNT];
    int count = qr_timer_list(items);
    lua_createtable(L, count, 0);
    for (int i = 0; i < count; ++i) {
        lua_createtable(L, 0, 3);
        lua_pushinteger(L, items[i].id);
        lua_setfield(L, -2, "id");
        lua_pushinteger(L, items[i].seconds);
        lua_setfield(L, -2, "seconds");
        lua_pushstring(L, items[i].label);
        lua_setfield(L, -2, "label");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int timer_cancel(lua_State *L)
{
    check_current(L);
    lua_pushinteger(L, qr_timer_cancel(bounded(L, 1, 0, QR_TIMER_COUNT)));
    return 1;
}

static int open_timer(lua_State *L)
{
    static const luaL_Reg f[] = {{"set", timer_set}, {"list", timer_list},
                                 {"cancel", timer_cancel}, {NULL, NULL}};
    luaL_newlib(L, f);
    if (claw_lua_context(L)->mode == CLAW_FLEET) {
        lua_pushcfunction(L, claw_lua_sleep_ms);
        lua_setfield(L, -2, "sleep_ms");
    }
    return 1;
}

void qr_modules_register(void)
{
    static const claw_lua_module_t modules[] = {
        {"sys", 0, CLAW_BOTH, open_sys},
        {"cli", 0, CLAW_BOTH, qr_open_cli},
        {"led", CLAW_LED, CLAW_BOTH, open_led},
        {"audio", CLAW_AUDIO, CLAW_BOTH, open_audio},
        {"timer", CLAW_TIMER, CLAW_BOTH, open_timer},
        {"net", CLAW_NET, CLAW_BOTH, qr_open_net},
        {"fs", CLAW_FS, CLAW_BOTH, qr_open_fs},
        {"pin", 0, CLAW_BOTH, qr_open_pin},
        {"gpio", CLAW_GPIO, CLAW_BOTH, qr_open_gpio},
        {"pwm", CLAW_PWM, CLAW_BOTH, qr_open_pwm},
        {"adc", CLAW_ADC, CLAW_BOTH, qr_open_adc},
        {"i2c", CLAW_I2C, CLAW_BOTH, qr_open_i2c},
        {"spi", CLAW_SPI, CLAW_BOTH, qr_open_spi},
        {"uart", CLAW_UART, CLAW_BOTH, qr_open_uart},
        {"rmt", CLAW_RMT, CLAW_BOTH, qr_open_rmt},
        {"pcnt", CLAW_PCNT, CLAW_BOTH, qr_open_pcnt},
        {"can", CLAW_CAN, CLAW_BOTH, qr_open_can},
    };
    qr_timer_init();
    qr_pins_init();
    claw_lua_register_core();
    if (!claw_lua_register(modules, sizeof(modules) / sizeof(*modules))) abort();
}

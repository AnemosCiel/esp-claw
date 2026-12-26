// SPDX-License-Identifier: Apache-2.0
#include "qr_modules.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "board_profile.h"
#include "claw_paths.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "engine.h"
#include "esp_timer.h"
#include "lua.h"
#include "lauxlib.h"
#include "s31_json.h"

enum { PATH_BYTES = 384, FILE_BYTES = 8192 };

static int failure(lua_State *L, const char *reason)
{
    lua_pushnil(L);
    lua_pushstring(L, reason);
    return 2;
}

// ESP32-S31 DATA is FAT (no symlinks). Walk components from the trusted
// mount, rejecting links on file systems that support them.
static bool user_path(lua_State *L, char path[PATH_BYTES], bool list, bool create)
{
    size_t size;
    const char *rel = list ? luaL_optlstring(L, 1, "", &size) : luaL_checklstring(L, 1, &size);
    if ((!size && !list) || !s31_utf8(rel, size) || strstr(rel, "..") ||
        strpbrk(rel, "\\:") || rel[0] == '/' || (size && rel[size - 1] == '/')) return false;
    if (claw_paths_join(CLAW_PATH_DATA, "user", path, PATH_BYTES) != ESP_OK) return false;
    size_t n = strlen(path);
    if (n + 1 + size >= PATH_BYTES) return false;
    for (;;) {
        struct stat st;
#ifdef ESP_PLATFORM
        int rc = stat(path, &st);
#else
        int rc = lstat(path, &st);
        if (rc == 0 && S_ISLNK(st.st_mode)) return false;
#endif
        if (!*rel && !list) return rc ? errno == ENOENT : S_ISREG(st.st_mode);
        if (rc == 0) {
            if (!S_ISDIR(st.st_mode)) return false;
        } else if (errno != ENOENT ||
                   (create && mkdir(path, 0755) && errno != EEXIST)) return false;
        if (!*rel) return true;
        size_t len = strcspn(rel, "/");
        if (!len || rel[len - 1] == '.' || rel[len - 1] == ' ') return false;
        for (size_t i = 0; i < len; ++i) if ((unsigned char)rel[i] < 32) return false;
        path[n++] = '/';
        memcpy(path + n, rel, len);
        n += len;
        path[n] = 0;
        rel += len;
        if (*rel) ++rel;
    }
}

static int fs_read(lua_State *L)
{
    char path[PATH_BYTES];
    if (!user_path(L, path, false, false)) return failure(L, "path_denied");
    char *data = lua_newuserdatauv(L, FILE_BYTES + 1, 0);
    FILE *f = fopen(path, "rb");
    if (!f) return failure(L, "not_found");
    size_t n = fread(data, 1, FILE_BYTES + 1, f);
    bool ok = !ferror(f);
    fclose(f);
    if (!ok || n > FILE_BYTES) return failure(L, ok ? "too_large" : "read_failed");
    lua_pushlstring(L, data, n);
    return 1;
}

static int fs_write(lua_State *L)
{
    char path[PATH_BYTES];
    size_t n;
    const char *data = luaL_checklstring(L, 2, &n);
    if (n > FILE_BYTES) return failure(L, "too_large");
    if (!claw_lua_current(claw_lua_context(L))) return failure(L, "cancelled");
    if (!user_path(L, path, false, true)) return failure(L, "path_denied");
    FILE *f = fopen(path, "wb");
    if (!f) return failure(L, "write_failed");
    bool ok = fwrite(data, 1, n, f) == n;
    if (fclose(f) || !ok) return failure(L, "write_failed");
    lua_pushboolean(L, 1);
    return 1;
}

static int fs_delete(lua_State *L)
{
    char path[PATH_BYTES];
    if (!user_path(L, path, false, false)) return failure(L, "path_denied");
    if (!claw_lua_current(claw_lua_context(L))) return failure(L, "cancelled");
    if (unlink(path)) return failure(L, "delete_failed");
    lua_pushboolean(L, 1);
    return 1;
}

static int fs_list(lua_State *L)
{
    char path[PATH_BYTES];
    if (!user_path(L, path, true, false)) return failure(L, "path_denied");
    // Do not allocate through Lua while a VFS handle is held.
    char *list = lua_newuserdatauv(L, FILE_BYTES, 0);
    size_t n = 0;
    DIR *d = opendir(path);
    if (!d && errno != ENOENT) return failure(L, "list_failed");
    if (d) {
        struct dirent *entry;
        while ((entry = readdir(d))) {
            const char *name = entry->d_name;
            if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
            size_t bytes = strlen(name) + 1;
            if (bytes > FILE_BYTES - n) {
                closedir(d);
                return failure(L, "too_large");
            }
            memcpy(list + n, name, bytes);
            n += bytes;
        }
        closedir(d);
    }
    lua_newtable(L);
    int i = 0;
    for (size_t p = 0; p < n; p += strlen(list + p) + 1) {
        lua_pushstring(L, list + p);
        lua_rawseti(L, -2, ++i);
    }
    return 1;
}

static int timed_fs(lua_State *L, lua_CFunction op)
{
    int64_t start = esp_timer_get_time();
    int results = op(L);
    claw_lua_context(L)->network_us += esp_timer_get_time() - start;
    return results;
}

static int timed_read(lua_State *L)   { return timed_fs(L, fs_read); }
static int timed_write(lua_State *L)  { return timed_fs(L, fs_write); }
static int timed_delete(lua_State *L) { return timed_fs(L, fs_delete); }
static int timed_list(lua_State *L)   { return timed_fs(L, fs_list); }

int qr_open_fs(lua_State *L)
{
    static const luaL_Reg f[] = {{"read", timed_read}, {"write", timed_write}, {"delete", timed_delete},
                                 {"list", timed_list}, {NULL, NULL}};
    luaL_newlib(L, f);
    return 1;
}

// One timer/channel per user pad. The engine serializes all output changes
// and calls safe_off after draining the active writer on an emergency stop.
enum { FIRST_PIN = 4, PIN_COUNT = 2 };
_Static_assert(PIN_COUNT <= SOC_LEDC_TIMER_NUM && PIN_COUNT <= SOC_LEDC_CHANNEL_NUM, "PWM channels");
_Static_assert(BOARD_GPIO_USER_MASK == (3ULL << FIRST_PIN), "update PWM pin mapping");
static bool claimed[PIN_COUNT], pwm[PIN_COUNT];

static int user_pin(lua_State *L)
{
    int valid;
    lua_Integer pin = lua_tointegerx(L, 1, &valid);
    if (!valid || pin < 0 || pin >= SOC_GPIO_PIN_COUNT || !board_gpio_user_allowed(pin))
        return luaL_error(L, "pin_denied");
    return pin;
}

static void begin(lua_State *L, int pin)
{
    claw_lua_context_t *ctx = claw_lua_context(L);
    if (!claw_lua_current(ctx) || !engine_output_begin(ctx->epoch)) luaL_error(L, "output_busy");
    claimed[pin - FIRST_PIN] = true;
}

static int finish(lua_State *L, esp_err_t rc)
{
    engine_output_end();
    if (rc != ESP_OK) return failure(L, "gpio_failed");
    lua_pushboolean(L, 1);
    return 1;
}

static void stop_pwm(int i)
{
    if (pwm[i]) {
        ledc_stop(LEDC_LOW_SPEED_MODE, i, 0);
        pwm[i] = false;
        gpio_reset_pin(FIRST_PIN + i);
    }
}

void qr_gpio_safe_off(void)
{
    for (int i = 0; i < PIN_COUNT; ++i) {
        if (!claimed[i]) continue;
        stop_pwm(i);
        gpio_reset_pin(FIRST_PIN + i);
        claimed[i] = false;
    }
}

static int pin_mode(lua_State *L)
{
    static const char *const modes[] = {"in", "out", "in_pullup", "in_pulldown", NULL};
    int pin = user_pin(L);
    int mode = luaL_checkoption(L, 2, NULL, modes);
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << pin, .mode = mode == 1 ? GPIO_MODE_INPUT_OUTPUT : GPIO_MODE_INPUT,
        .pull_up_en = mode == 2, .pull_down_en = mode == 3,
    };
    begin(L, pin);
    stop_pwm(pin - FIRST_PIN);
    return finish(L, gpio_config(&cfg));
}

static int pin_read(lua_State *L)
{
    lua_pushinteger(L, gpio_get_level(user_pin(L)));
    return 1;
}

static int pin_write(lua_State *L)
{
    int pin = user_pin(L);
    lua_Integer level = lua_isboolean(L, 2) ? lua_toboolean(L, 2) : luaL_checkinteger(L, 2);
    luaL_argcheck(L, level == 0 || level == 1, 2, "invalid_level");
    begin(L, pin);
    return finish(L, gpio_set_level(pin, level));
}

static int pwm_set(lua_State *L)
{
    int pin = user_pin(L), i = pin - FIRST_PIN;
    lua_Integer freq = luaL_checkinteger(L, 2);
    lua_Number duty = luaL_checknumber(L, 3);
    luaL_argcheck(L, freq > 0 && freq <= UINT32_MAX, 2, "invalid_freq");
    luaL_argcheck(L, duty >= 0 && duty <= 100, 3, "invalid_duty");
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = i, .freq_hz = freq,
        .duty_resolution = LEDC_TIMER_10_BIT, .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_channel_config_t channel = {
        .gpio_num = pin, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = i,
        .timer_sel = i, .duty = (uint32_t)(duty * 1024 / 100),
    };
    begin(L, pin);
    esp_err_t rc = ledc_timer_config(&timer);
    if (rc == ESP_OK) rc = ledc_channel_config(&channel);
    if (rc == ESP_OK) pwm[i] = true;
    return finish(L, rc);
}

static int pwm_stop(lua_State *L)
{
    int pin = user_pin(L);
    begin(L, pin);
    stop_pwm(pin - FIRST_PIN);
    return finish(L, ESP_OK);
}

int qr_open_gpio(lua_State *L)
{
    static const luaL_Reg f[] = {{"mode", pin_mode}, {"read", pin_read}, {"write", pin_write}, {NULL, NULL}};
    luaL_newlib(L, f);
    return 1;
}

int qr_open_pwm(lua_State *L)
{
    static const luaL_Reg f[] = {{"set", pwm_set}, {"stop", pwm_stop}, {NULL, NULL}};
    luaL_newlib(L, f);
    return 1;
}

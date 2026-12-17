// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qr_lua.h"

static unsigned checks;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
    exit(EXIT_FAILURE); } ++checks; } while (0)

static void reject(const char *source, bool allowed, const char *reason)
{
    qr_lua_result_t out = {.set_light = true, .red = 255, .text = "old"};
    const char *error = qr_lua_run(source, strlen(source), NULL, 0, allowed, &out);
    CHECK(error && !strcmp(error, reason));
    CHECK(!out.set_light && !out.red && !out.green && !out.blue && !out.text[0]);
    CHECK(out.peak_bytes <= 128 * 1024);
}

int main(void)
{
    qr_lua_result_t out;
    const qr_lua_arg_t args[] = {
        {.name = "name", .type = QR_LUA_STRING, .text = "灯光"},
        {.name = "r", .type = QR_LUA_INT, .number = 255},
        {.name = "on", .type = QR_LUA_BOOL, .number = 1},
        {.name = "n", .type = QR_LUA_INT, .number = INT32_MIN}
    };
    const char *src = "if args.on then device.light(args.r,0,27) end "
                      "secret=123 return args.name..tostring(args.n)";
    CHECK(!qr_lua_run(src, strlen(src), args, 4, true, &out));
    CHECK(!strcmp(out.text, "灯光-2147483648"));
    CHECK(out.set_light && out.red == 255 && !out.green && out.blue == 27);
    CHECK(out.peak_bytes && out.peak_bytes <= 128 * 1024);
    src = "if secret or args.name or os or io or debug or package or coroutine or require or load "
          "or loadfile or dofile or print or pcall or xpcall or collectgarbage or setmetatable "
          "or string or table or math or _G then return 'bad' end "
          "if device.uptime_s()>=0 and device.internal_free_kib()>=0 and device.psram_free_kib()>=0 "
          "and #(device.local_time() or '0000-00-00 00:00:00')==19 then return 'ok' end";
    CHECK(!qr_lua_run(src, strlen(src), NULL, 0, false, &out));
    CHECK(!strcmp(out.text, "ok") && !out.set_light);
    reject("device.light(1,2,3) return 'ok'", false, "light_denied");
    reject("device.light(1,2,3) device.light(1,2,3) return 'ok'", true, "light_denied");
    reject("device.light(0,0,256)", true, "invalid_rgb");
    reject("device.light(-1,0,0)", true, "invalid_rgb");
    reject("device.light(1.0,2,3)", true, "invalid_rgb");
    reject("device.light(1,'2',3)", true, "invalid_rgb");
    reject("device.light(1,2,3) os.execute('')", true, "runtime");
    reject("device.light(1,2,3) while true do end", true, "budget");
    reject("device.light(1,2,3) local s='xx' while true do s=s..s end", true, "memory");
    reject("device.light(1,2,3) return 'bad\\nresult'", true, "invalid_result");
    reject("return 'a\\0b'", false, "invalid_result");
    reject("return 'a\\u{2028}b'", false, "invalid_result");
    reject("return '\\xff'", false, "invalid_result");
    reject("return '\\xed\\xa0\\x80'", false, "invalid_result");
    reject("return '\\xf4\\x90\\x80\\x80'", false, "invalid_result");
    reject("return '  '", false, "invalid_result");
    reject("return ''", false, "invalid_result");
    reject("return 123", false, "invalid_result");
    reject("return 'a','b'", false, "invalid_result");
    reject("return tostring(device)", false, "invalid_scalar");
    reject("return (", false, "syntax");
    reject("\x1bLua", false, "syntax");
    reject("", false, "invalid_source");
    CHECK(qr_lua_run("a\0b", 3, NULL, 0, false, &out));
    CHECK(qr_lua_run("x", 1, NULL, 1, false, &out));
    CHECK(qr_lua_run("x", 1, args, 5, false, &out));
    char text[194];
    memset(text, 'a', sizeof(text));
    text[193] = 0;
    qr_lua_arg_t arg = {.name = "s", .type = QR_LUA_STRING, .text = text};
    src = "return args.s";
    CHECK(qr_lua_run(src, strlen(src), &arg, 1, false, &out));
    text[192] = 0;
    CHECK(!qr_lua_run(src, strlen(src), &arg, 1, false, &out));
    CHECK(!strcmp(out.text, text));
    src = "return args.s..'x'";
    CHECK(qr_lua_run(src, strlen(src), &arg, 1, false, &out) && !out.text[0]);
    printf("lua: %u/%u checks PASS\n", checks, checks);
    return 0;
}

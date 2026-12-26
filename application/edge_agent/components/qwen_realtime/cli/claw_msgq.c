// SPDX-License-Identifier: Apache-2.0
#include "cli_internal.h"
#include "qr_hw.h"
#include "s31_json.h"
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"
#include <stdatomic.h>
#include <string.h>

enum { DEPTH = 32, PAYLOAD = 1024, TOPIC = 64 };
typedef struct {
    uint32_t id, source, ts_ms;
    char topic[TOPIC + 1], payload[PAYLOAD + 1];
} message_t;

static QueueHandle_t inbox;
static atomic_uint sequence;
// S31 uses 32-bit Lua integers. Keep the route of recently delivered IDs
// independently of the inbox so unread messages never lose their destination.
typedef struct { uint32_t id, source; } route_t;
static route_t delivered[DEPTH * 2];
static size_t cursor;
static portMUX_TYPE routes_lock = portMUX_INITIALIZER_UNLOCKED;
static const char *const channels[] = {"all", "uart", "usb", "tcp", "ws", "web", "server"};

void cli_msgq_init(void)
{
    inbox = xQueueCreateWithCaps(DEPTH, sizeof(message_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

cJSON *cli_enqueue(uint32_t source, const char *topic, const char *payload)
{
    if (!inbox) return cli_error("unavailable");
    if (!topic || !*topic || strlen(topic) > TOPIC || !payload) return cli_error("invalid_args");
    if (strlen(payload) > PAYLOAD) return cli_error("payload_too_large");
    if (!s31_utf8(topic, strlen(topic)) || !s31_utf8(payload, strlen(payload))) return cli_error("invalid_args");
    message_t msg = {.id = 1 + (atomic_fetch_add(&sequence, 1) % INT32_MAX),
                     .source = source, .ts_ms = esp_timer_get_time() / 1000};
    strcpy(msg.topic, topic);
    strcpy(msg.payload, payload);
    if (!xQueueSend(inbox, &msg, 0)) return cli_error("queue_full");
    cJSON *out = cli_ok();
    cJSON_AddBoolToObject(out, "queued", true);
    cJSON_AddNumberToObject(out, "id", msg.id);
    return out;
}

static int receive_step(lua_State *L, int status, lua_KContext unused)
{
    (void)status;
    (void)unused;
    int64_t until = *(int64_t *)lua_touserdata(L, 1);
    claw_lua_context_t *ctx = claw_lua_context(L);
    if (!claw_lua_current(ctx)) return luaL_error(L, "cancelled");
    bool fleet = ctx->mode == CLAW_FLEET;
    message_t msg;
    if (!inbox || !hw_receive(L, inbox, &msg, fleet ? 0 : until)) {
        if (inbox && fleet && esp_timer_get_time() < until) return lua_yieldk(L, 0, 0, receive_step);
        lua_pushnil(L);
        return 1;
    }
    portENTER_CRITICAL(&routes_lock);
    delivered[cursor++ % (DEPTH * 2)] = (route_t){msg.id, msg.source};
    portEXIT_CRITICAL(&routes_lock);
    lua_createtable(L, 0, 5);
    lua_pushinteger(L, msg.id);
    lua_setfield(L, -2, "id");
    lua_pushinteger(L, msg.ts_ms);
    lua_setfield(L, -2, "ts_ms");
    lua_pushstring(L, channels[claw_cli_kind(msg.source)]);
    lua_setfield(L, -2, "source");
    lua_pushstring(L, msg.topic);
    lua_setfield(L, -2, "topic");
    lua_pushstring(L, msg.payload);
    lua_setfield(L, -2, "payload");
    return 1;
}

static int receive_msg(lua_State *L)
{
    claw_lua_context_t *ctx = claw_lua_context(L);
    int64_t until = lua_isnoneornil(L, 1) ? INT64_MAX : hw_until(L, 1);
    // Leave one scheduler tick for the voice VM to return nil on timeout.
    if (ctx->deadline_us && until > ctx->deadline_us - 30000) until = ctx->deadline_us - 30000;
    lua_settop(L, 0);
    *(int64_t *)lua_newuserdatauv(L, sizeof(int64_t), 0) = until;
    return receive_step(L, 0, 0);
}

static int poll_msg(lua_State *L)
{
    lua_settop(L, 0);
    lua_pushinteger(L, 0);
    return receive_msg(L);
}

static int emit(lua_State *L, bool reply)
{
    lua_Integer id = reply ? luaL_checkinteger(L, 1) : 0;
    uint32_t route = 0;
    if (reply) {
        portENTER_CRITICAL(&routes_lock);
        for (size_t i = 0; i < DEPTH * 2; ++i) {
            if (delivered[i].id == (uint32_t)id) { route = delivered[i].source; break; }
        }
        portEXIT_CRITICAL(&routes_lock);
        if (!route) return luaL_error(L, "invalid_id");
    }
    size_t len;
    const char *text = luaL_checklstring(L, reply ? 2 : 1, &len);
    if (len > PAYLOAD || !s31_utf8(text, len)) return luaL_error(L, "invalid_text");
    if (!claw_lua_current(claw_lua_context(L))) return luaL_error(L, "cancelled");
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "from", "lua");
    if (reply) cJSON_AddNumberToObject(out, "id", id);
    cJSON_AddStringToObject(out, reply ? "reply" : "text", text);
    char *json = cJSON_PrintUnformatted(out);
    cJSON_Delete(out);
    bool sent = json && cli_event(route, json);
    cJSON_free(json);
    lua_pushboolean(L, sent);
    return 1;
}

static int reply_msg(lua_State *L) { return emit(L, true); }
static int send_msg(lua_State *L) { return emit(L, false); }

int qr_open_cli(lua_State *L)
{
    static const luaL_Reg methods[] = {{"recv", receive_msg}, {"poll", poll_msg},
        {"reply", reply_msg}, {"send", send_msg}, {NULL, NULL}};
    luaL_newlib(L, methods);
    return 1;
}

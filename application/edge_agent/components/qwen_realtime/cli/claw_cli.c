// SPDX-License-Identifier: Apache-2.0
#include "cli_internal.h"
#include "claw_pin_mgr.h"
#include "engine.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "qr_lua.h"
#include "qr_modules.h"
#include "s31_json.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#define field cJSON_GetObjectItemCaseSensitive
static esp_err_t (*restart_device)(void);

void claw_cli_init(esp_err_t (*restart)(void))
{
    restart_device = restart;
    cli_msgq_init();
    cli_transport_init();
    cli_server_init();
}

cJSON *cli_ok(void)
{
    cJSON *out = cJSON_CreateObject();
    cJSON_AddBoolToObject(out, "ok", true);
    return out;
}

cJSON *cli_error(const char *error)
{
    cJSON *out = cJSON_CreateObject();
    cJSON_AddBoolToObject(out, "ok", false);
    cJSON_AddStringToObject(out, "error", error);
    return out;
}

cJSON *cli_output(const char *text)
{
    cJSON *out = cli_ok();
    cJSON_AddStringToObject(out, "output", text);
    return out;
}

cJSON *cli_json(cJSON *value)
{
    if (!value || cJSON_IsFalse(field(value, "ok"))) return value;
    char *text = cJSON_PrintUnformatted(value);
    cJSON_Delete(value);
    cJSON *out = text ? cli_output(text) : cli_error("memory");
    cJSON_free(text);
    return out;
}

char *cli_word(char **input)
{
    char *word = *input + strspn(*input, " \t");
    char *end = word + strcspn(word, " \t");
    if (*end) *end++ = 0;
    *input = end + strspn(end, " \t");
    return *word ? word : NULL;
}

bool cli_number(const char *value, unsigned *out)
{
    if (!value || *value < '0' || *value > '9') return false;
    char *end;
    errno = 0;
    unsigned long n = strtoul(value, &end, 10);
    if (errno || *end || n > UINT_MAX) return false;
    *out = (unsigned)n;
    return true;
}

cJSON *claw_cli_pins(void)
{
    claw_pin_info_t pins[CLAW_PIN_COUNT];
    size_t n = claw_pin_mgr_snapshot(pins, CLAW_PIN_COUNT);
    cJSON *out = cli_ok();
    cJSON *items = cJSON_AddArrayToObject(out, "pins");
    for (size_t i = 0; i < n; ++i) {
        claw_pin_info_t *p = &pins[i];
        cJSON *item = cJSON_CreateObject();
        cJSON_AddItemToArray(items, item);
        cJSON_AddNumberToObject(item, "pin", p->pin);
        cJSON_AddStringToObject(item, "owner", p->owner);
        cJSON_AddNumberToObject(item, "id", p->id);
        cJSON_AddStringToObject(item, "mode", p->mode);
        cJSON_AddNumberToObject(item, "adc_ch", p->adc_ch);
        cJSON_AddNumberToObject(item, "lane", p->lane);
        cJSON_AddStringToObject(item, "script", p->script);
        cJSON_AddBoolToObject(item, "readonly", p->pin == 61);
    }
    return out;
}

cJSON *claw_cli_pin_reset(void)
{
    return qr_gpio_safe_off() ? cli_output("reset") : cli_error("pin_busy");
}

static cJSON *lanes(void)
{
    static const char *const names[] = {"idle", "queued", "running", "sleeping",
                                        "wait_kv", "done", "stopped", "failed"};
    cJSON *items = cJSON_CreateArray();
    for (unsigned i = 0; i < ENGINE_LANES; ++i) {
        engine_lane_status_t status;
        if (!engine_fleet_status(i, &status)) continue;
        cJSON *item = cJSON_CreateObject();
        cJSON_AddItemToArray(items, item);
        cJSON_AddNumberToObject(item, "lane", i + 1);
        cJSON_AddStringToObject(item, "script", status.script);
        cJSON_AddStringToObject(item, "state", names[status.state]);
        if (status.error) cJSON_AddStringToObject(item, "error", status.error);
    }
    return cli_json(items);
}

// Like USB "instance", public lane numbers are 1..4.
static cJSON *fleet(bool run, char *args)
{
    const char *name = run ? cli_word(&args) : NULL;
    if (!run && !strcmp(args, "all")) {
        for (unsigned i = 0; i < ENGINE_LANES; ++i) engine_fleet_stop(i);
        return cli_output("stopped");
    }
    unsigned lane = 1;
    if ((!run || *args) && (!cli_number(args, &lane) || !lane || lane > ENGINE_LANES))
        return cli_error("invalid_lane");
    --lane;
    if (!run) {
        engine_fleet_stop(lane);
        return cli_output("stopped");
    }
    if (!skill_name_valid(name)) return cli_error("invalid_name");
    uint32_t epoch = engine_epoch();
    char *src = malloc(ENGINE_SOURCE_MAX);
    if (!src) return cli_error("memory");
    skill_entry_t info;
    const char *err = skill_registry_read(SKILL_SCRIPT, name, 0, src, ENGINE_SOURCE_MAX, &info);
    if (!err) err = engine_fleet_start_at(epoch, lane, lane, name, src, info.size);
    free(src);
    return err ? cli_error(err) : cli_output("accepted");
}

static cJSON *execute(char *args)
{
    const char *name = cli_word(&args);
    if (!skill_name_valid(name)) return cli_error("invalid_name");
    cJSON *params = *args ? s31_json_parse(args, strlen(args), CLI_LINE_MAX, 8, 1024) : cJSON_CreateObject();
    qr_lua_result_t result = {0};
    size_t bytes;
    bool cached;
    const char *err = cJSON_IsObject(params) ?
        qr_lua_trial(SKILL_SCRIPT, name, NULL, params, &result, &bytes, &cached) : "invalid_args";
    cJSON_Delete(params);
    return err ? cli_error(err) : cli_output(result.text);
}

static cJSON *system_command(const char *cmd, const char *args)
{
    if (!strcmp(cmd, "server")) {
        cJSON *patch = NULL;
        if (*args) {
            patch = cJSON_CreateObject();
            bool enable = strcmp(args, "off") != 0;
            cJSON_AddBoolToObject(patch, "enabled", enable);
            if (enable) cJSON_AddStringToObject(patch, "url", args);
        }
        cJSON *result = claw_cli_server(patch);
        cJSON_Delete(patch);
        return cli_json(result);
    }
    if (*args) return cli_error("invalid_args");
    if (!strcmp(cmd, "info")) {
        cJSON *out = cJSON_CreateObject();
        cJSON_AddStringToObject(out, "version", esp_app_get_description()->version);
        cJSON_AddNumberToObject(out, "uptime_ms", esp_timer_get_time() / 1000);
        cJSON_AddNumberToObject(out, "free_heap", esp_get_free_heap_size());
        cJSON_AddItemToObject(out, "eth", cli_eth_info());
        return cli_json(out);
    }
    if (!strcmp(cmd, "eth")) return cli_json(cli_eth_info());
    if (!strcmp(cmd, "reboot")) return restart_device && restart_device() == ESP_OK ?
        cli_output("scheduled") : cli_error("unavailable");
    return cli_error("unknown_command");
}

bool claw_cli_recognizes(const char *line)
{
    if (!strncmp(line, "cli ", 4) || !strncmp(line, "sys ", 4) || !strncmp(line, "lua ", 4)) return true;
    // Allow the whitespace emitted by JSON encoders without taking over USB control frames.
    if (*line != '{') return false;
    const char *key = line + 1 + strspn(line + 1, " \t");
    if (strncmp(key, "\"to\"", 4)) return false;
    const char *sep = key + 4 + strspn(key + 4, " \t");
    return *sep == ':' && !strncmp(sep + 1 + strspn(sep + 1, " \t"), "\"lua\"", 5);
}

static cJSON *dispatch(uint32_t source, char *line)
{
    if (!restart_device) return cli_error("unavailable");
    size_t len = strlen(line);
    if (len > CLI_LINE_MAX) return cli_error("line_too_long");
    while (len && (line[len-1] == '\r' || line[len-1] == '\n')) line[--len] = 0;
    if (strpbrk(line, "\r\n")) return cli_error("invalid_args");
    if (*line == '{') {
        cJSON *msg = s31_json_parse(line, len, CLI_LINE_MAX, 1, 8);
        const char *to = cJSON_GetStringValue(field(msg, "to"));
        const char *topic = cJSON_GetStringValue(field(msg, "topic"));
        cJSON *payload = field(msg, "payload");
        cJSON *out = to && !strcmp(to, "lua") ?
            cli_enqueue(source, topic, payload ? cJSON_GetStringValue(payload) : "") : cli_error("invalid_args");
        cJSON_Delete(msg);
        return out;
    }
    const char *prefix = cli_word(&line);
    const char *cmd = cli_word(&line);
    if (!prefix || !cmd) return cli_error("invalid_args");
    if (!strcmp(prefix, "lua")) return cli_enqueue(source, cmd, line);
    if (!strcmp(prefix, "sys")) return system_command(cmd, line);
    if (strcmp(prefix, "cli")) return cli_error("unknown_command");
    if (!strcmp(cmd, "help")) return cli_output(
        "cli help | ls | put <root|lib> <name> <base64> | upload <root|lib> <name> <bytes> <crc32-hex> | "
        "chunk <seq from 0> <base64> | commit | compile [name] | rm <root|lib> <name> | run <name> [1..4] | "
        "stop <lane|all> | lanes | exec <name> [args_json] | pins | pin_reset | bc\n"
        "sys info | eth | server [ws_url|off] | reboot\nlua <topic> [payload]");
    if (!strcmp(cmd, "run")) return fleet(true, line);
    if (!strcmp(cmd, "stop")) return fleet(false, line);
    if (!strcmp(cmd, "exec")) return execute(line);
    if (!strcmp(cmd, "lanes") && !*line) return lanes();
    if (!strcmp(cmd, "pins") && !*line) return cli_json(claw_cli_pins());
    if (!strcmp(cmd, "pin_reset") && !*line) return claw_cli_pin_reset();
    if (!strcmp(cmd, "bc") && !*line) return cli_json(claw_cli_bytecode());
    return cli_files(source, cmd, line);
}

cJSON *claw_cli_dispatch(uint32_t source, char *line, claw_cli_send_fn reply_cb)
{
    cJSON *out = line ? dispatch(source, line) : cli_error("invalid_args");
    if (!reply_cb) return out;
    char *json = cJSON_PrintUnformatted(out);
    cJSON_Delete(out);
    reply_cb(source, json ? json : "{\"ok\":false,\"error\":\"memory\"}");
    cJSON_free(json);
    return NULL;
}

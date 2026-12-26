// SPDX-License-Identifier: Apache-2.0
#include "http_server_priv.h"

#include <stdlib.h>
#include <string.h>
#include "engine.h"
#include "luac_store.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "qr_lua.h"

#define field cJSON_GetObjectItemCaseSensitive
enum { BODY_LIMIT = 6 * ENGINE_SOURCE_MAX + 4096 };

static esp_err_t failed(httpd_req_t *req, const char *err)
{
    httpd_resp_set_status(req, !strcmp(err, "not_found") ? "404 Not Found" : "400 Bad Request");
    cJSON *out = cJSON_CreateObject();
    cJSON_AddBoolToObject(out, "ok", false);
    cJSON_AddStringToObject(out, "error", err);
    return http_server_send_json_response(req, out);
}

static cJSON *metadata(skill_kind_t kind, const char *name, const char *source, size_t size)
{
    cJSON *out = cJSON_CreateObject();
    skill_header_t header = {0};
    const char *err = kind == SKILL_SCRIPT ? skill_header_parse(source, size, &header) : NULL;
    size_t bytes;
    bool cached = luac_load(kind, name, luac_source_crc(source, size), NULL, 0, &bytes);
    cJSON_AddNumberToObject(out, "bytecode_bytes", bytes);
    cJSON_AddBoolToObject(out, "bytecode_ok", cached);
    cJSON_AddStringToObject(out, "kind", kind == SKILL_SCRIPT ? "root" : "lib");
    cJSON_AddStringToObject(out, "name", name);
    cJSON_AddNumberToObject(out, "size", size);
    cJSON_AddBoolToObject(out, "builtin", kind == SKILL_SCRIPT && skill_registry_builtin(name));
    cJSON_AddBoolToObject(out, "exposed", header.enabled && !err);
    cJSON_AddBoolToObject(out, "enabled", header.enabled);
    http_server_json_add_string(out, "desc", cJSON_GetStringValue(field(header.json, "desc")));
    const char *keys[] = {"params", "caps", "required"};
    for (int i = 0; i < 3; ++i) {
        cJSON *item = cJSON_DetachItemFromObjectCaseSensitive(header.json, keys[i]);
        if (!item) item = i == 0 ? cJSON_CreateObject() : cJSON_CreateArray();
        cJSON_AddItemToObject(out, keys[i], item);
    }
    if (err) cJSON_AddStringToObject(out, "error", err);
    cJSON_Delete(header.json);
    return out;
}

static char *source_buffer(void)
{
    return heap_caps_malloc(ENGINE_SOURCE_MAX + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static esp_err_t skills_list(httpd_req_t *req)
{
    char *src = source_buffer();
    if (!src) return failed(req, "memory");
    cJSON *out = cJSON_CreateObject();
    cJSON_AddItemToObject(out, "caps", cJSON_CreateStringArray(claw_cap_names, CLAW_CAP_COUNT));
    cJSON *items = cJSON_AddArrayToObject(out, "items");
    const char *err = NULL;
    uint64_t rev = 0;
    for (int kind = SKILL_SCRIPT; kind <= SKILL_LIB && !err; ++kind) {
        size_t cursor = 0;
        do {
            skill_entry_t page[8];
            size_t count = 0;
            err = skill_registry_list(kind, cursor, rev, page, 8, &count, &cursor, &rev);
            for (size_t i = 0; i < count && !err; ++i) {
                skill_entry_t file;
                err = skill_registry_read(kind, page[i].name, page[i].rev, src, ENGINE_SOURCE_MAX, &file);
                if (!err) cJSON_AddItemToArray(items, metadata(kind, file.name, src, file.size));
            }
        } while (cursor && !err);
    }
    free(src);
    if (err) {
        cJSON_Delete(out);
        return failed(req, err);
    }
    return http_server_send_json_response(req, out);
}

static bool parse_kind(const char *type, skill_kind_t *kind)
{
    if (!type) return false;
    if (!strcmp(type, "root") || !strcmp(type, "script")) *kind = SKILL_SCRIPT;
    else if (!strcmp(type, "lib")) *kind = SKILL_LIB;
    else return false;
    return true;
}

static esp_err_t skill_file(httpd_req_t *req)
{
    char query[96], kind_buf[8], name_buf[SKILL_NAME_MAX + 1];
    cJSON *body = NULL;
    const char *type, *name, *src = NULL;
    if (req->method == HTTP_POST) {
        body = http_server_receive_json(req, BODY_LIMIT, 1, false);
        type = cJSON_GetStringValue(field(body, "kind"));
        name = cJSON_GetStringValue(field(body, "name"));
        src = cJSON_GetStringValue(field(body, "source"));
    } else {
        if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
            httpd_query_key_value(query, "kind", kind_buf, sizeof(kind_buf)) != ESP_OK ||
            httpd_query_key_value(query, "name", name_buf, sizeof(name_buf)) != ESP_OK)
            return failed(req, "invalid_query");
        type = kind_buf;
        name = name_buf;
    }
    skill_kind_t kind;
    if (!parse_kind(type, &kind) || !skill_name_valid(name) ||
        (body && (!src || !*src || strlen(src) > ENGINE_SOURCE_MAX))) {
        cJSON_Delete(body);
        return failed(req, "invalid_args");
    }
    skill_entry_t file = {0};
    char *buf = req->method == HTTP_GET ? source_buffer() : NULL;
    if (req->method == HTTP_GET && !buf) return failed(req, "memory");
    const char *err = skill_registry_read(kind, name, 0, buf, buf ? ENGINE_SOURCE_MAX : 0, &file);
    cJSON *out = NULL;
    if (buf) {
        if (!err) {
            buf[file.size] = 0;
            out = metadata(kind, name, buf, file.size);
            cJSON_AddStringToObject(out, "source", buf);
        }
        free(buf);
    } else if (!err || (src && !strcmp(err, "not_found"))) {
        skill_edit_t edit = {
            .kind = kind, .name = name, .data = src, .size = src ? strlen(src) : 0,
            .deleting = req->method == HTTP_DELETE, .expected_rev = file.rev,
        };
        uint64_t rev;
        err = skill_registry_apply(&edit, engine_epoch(), &rev);
        if (!err) {
            out = src ? metadata(kind, name, src, edit.size) : cJSON_CreateObject();
            cJSON_AddBoolToObject(out, "ok", true);
            cJSON_AddBoolToObject(out, "wake_pending", true);
        }
    }
    cJSON_Delete(body);
    return err ? failed(req, err) : http_server_send_json_response(req, out);
}

static const char *trial(cJSON *body, qr_lua_result_t *result)
{
    const char *name = cJSON_GetStringValue(field(body, "name"));
    skill_kind_t kind = SKILL_SCRIPT;
    cJSON *type = field(body, "kind");
    if (type && !parse_kind(cJSON_GetStringValue(type), &kind)) return "invalid_args";
    cJSON *args = field(body, "args"), *draft = field(body, "source");
    if (!skill_name_valid(name) || (draft && !cJSON_IsString(draft))) return "invalid_args";
    if (!args) args = cJSON_AddObjectToObject(body, "args");
    if (!cJSON_IsObject(args)) return "invalid_args";
    char *buf = NULL;
    const char *source = cJSON_GetStringValue(draft);
    size_t size;
    if (source) {
        size = strlen(source);
    } else {
        buf = source_buffer();
        if (!buf) return "memory";
        skill_entry_t file;
        const char *err = skill_registry_read(kind, name, 0, buf, ENGINE_SOURCE_MAX, &file);
        if (err) {
            free(buf);
            return err;
        }
        buf[file.size] = 0;
        source = buf;
        size = file.size;
    }
    skill_header_t header = {0};
    const char *err = kind == SKILL_SCRIPT ? skill_header_parse(source, size, &header) : NULL;
    if (!err && !skill_args_valid(header.json, args)) err = "invalid_args";
    if (!err) {
        skill_snapshot_t *snapshot = skill_registry_acquire();
        qr_lua_input_t input = {
            .kind = kind, .name = name, .source = source, .size = size, .grants = header.grants,
            .args = args, .snapshot = snapshot, .epoch = engine_epoch(),
        };
        err = qr_lua_run(&input, result);
        skill_registry_release(snapshot);
    }
    cJSON_Delete(header.json);
    free(buf);
    return err;
}

static esp_err_t skill_run(httpd_req_t *req)
{
    cJSON *body = http_server_receive_json(req, BODY_LIMIT, 9, false);
    int64_t start = esp_timer_get_time();
    qr_lua_result_t result = {0};
    const char *err = trial(body, &result);
    cJSON_Delete(body);
    cJSON *out = cJSON_CreateObject();
    cJSON_AddBoolToObject(out, "ok", !err);
    cJSON_AddStringToObject(out, "result", result.text);
    http_server_json_add_string(out, "error", err);
    cJSON_AddNumberToObject(out, "elapsed_ms", (esp_timer_get_time() - start) / 1000);
    cJSON_AddNumberToObject(out, "peak_bytes", result.peak_bytes);
    cJSON *logs = cJSON_AddArrayToObject(out, "logs");
    for (unsigned i = 0; i < result.log_count; ++i)
        cJSON_AddItemToArray(logs, cJSON_CreateString(result.logs[i]));
    return http_server_send_json_response(req, out);
}

esp_err_t http_server_register_skill_routes(httpd_handle_t server)
{
    if (!server || !httpd_get_global_transport_ctx(server)) return ESP_ERR_INVALID_ARG;
    const httpd_uri_t routes[] = {
        { .uri = "/api/qwen/skills", .method = HTTP_GET, .handler = skills_list },
        { .uri = "/api/qwen/skill", .method = HTTP_GET, .handler = skill_file },
        { .uri = "/api/qwen/skill", .method = HTTP_POST, .handler = skill_file },
        { .uri = "/api/qwen/skill", .method = HTTP_DELETE, .handler = skill_file },
        { .uri = "/api/qwen/skill/run", .method = HTTP_POST, .handler = skill_run },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

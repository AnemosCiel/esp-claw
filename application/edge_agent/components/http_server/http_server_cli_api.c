// SPDX-License-Identifier: Apache-2.0
#include "http_server_priv.h"
#include "claw_cli.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static esp_err_t command(httpd_req_t *req)
{
    cJSON *body = http_server_receive_json(req, 6 * CLI_LINE_MAX + 128, 1, false);
    char *line = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "cmd"));
    cJSON *out = claw_cli_dispatch(CLI_WEB, line, NULL);
    cJSON_Delete(body);
    return http_server_send_json_response(req, out);
}

static esp_err_t events(httpd_req_t *req)
{
    uint64_t since = 0;
    char query[80], value[24];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "since", value, sizeof(value)) == ESP_OK)
        since = strtoull(value, NULL, 10);
    return http_server_send_json_response(req, claw_cli_events(since));
}

static esp_err_t pins(httpd_req_t *req)
{
    if (req->method == HTTP_POST && req->content_len) {
        cJSON *body = http_server_receive_json(req, 128, 1, false);
        bool valid = cJSON_IsObject(body);
        cJSON_Delete(body);
        if (!valid) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid_args");
    }
    return http_server_send_json_response(req, req->method == HTTP_POST ?
                                          claw_cli_pin_reset() : claw_cli_pins());
}

static esp_err_t bytecode(httpd_req_t *req)
{
    return http_server_send_json_response(req, claw_cli_bytecode());
}

static esp_err_t server_config(httpd_req_t *req)
{
    cJSON *body = NULL;
    if (req->method == HTTP_POST) {
        body = http_server_receive_json(req, 5120, 1, false);
        if (!body) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid_args");
    }
    cJSON *out = claw_cli_server(body);
    cJSON_Delete(body);
    return http_server_send_json_response(req, out);
}

typedef struct {
    uint32_t source;
    size_t used;
    bool fragmented;
    char line[CLI_LINE_MAX];
} ws_peer_t;

static void ws_closed(void *ctx)
{
    ws_peer_t *peer = ctx;
    claw_cli_disconnect(peer->source);
    free(peer);
}

static esp_err_t ws_receive(httpd_req_t *req)
{
    // In IDF 6.1 the upgrade is handled internally. Allocate on the first frame.
    if (httpd_ws_get_fd_info(req->handle, httpd_req_to_sockfd(req)) != HTTPD_WS_CLIENT_WEBSOCKET)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "websocket_required");
    ws_peer_t *peer = req->sess_ctx;
    if (!peer) {
        peer = calloc(1, sizeof(*peer));
        if (!peer) return ESP_ERR_NO_MEM;
        peer->source = claw_cli_connect(CLI_WS);
        if (!peer->source) {
            free(peer);
            return ESP_ERR_NO_MEM;
        }
        req->sess_ctx = peer;
        req->free_ctx = ws_closed;
    }
    httpd_ws_frame_t f = {0};
    if (httpd_ws_recv_frame(req, &f, 0) != ESP_OK) return ESP_FAIL;
    if (f.type == HTTPD_WS_TYPE_PONG) {
        uint8_t discard[125];
        f.payload = discard;
        return f.len ? httpd_ws_recv_frame(req, &f, sizeof(discard)) : ESP_OK;
    }
    if (f.type != (peer->fragmented ? HTTPD_WS_TYPE_CONTINUE : HTTPD_WS_TYPE_TEXT))
        return ESP_FAIL;
    peer->fragmented = !f.final;
    if (f.len > sizeof(peer->line) - peer->used) return ESP_ERR_INVALID_SIZE;
    f.payload = (uint8_t *)peer->line + peer->used;
    if (f.len && httpd_ws_recv_frame(req, &f, f.len) != ESP_OK) return ESP_FAIL;
    peer->used += f.len;
    if (f.final) {
        claw_cli_submit(peer->source, peer->line, peer->used);
        peer->used = 0;
    }
    return ESP_OK;
}

static httpd_handle_t active;
static pthread_mutex_t lifecycle = PTHREAD_MUTEX_INITIALIZER;
typedef struct { httpd_handle_t server; uint32_t source; char json[]; } ws_tx_t;

static void ws_send_work(void *arg)
{
    ws_tx_t *tx = arg;
    int fds[HTTP_SERVER_TLS_CLIENTS];
    size_t count = HTTP_SERVER_TLS_CLIENTS;
    httpd_ws_frame_t f = {.type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)tx->json,
                          .len = strlen(tx->json)};
    if (httpd_get_client_list(tx->server, &count, fds) == ESP_OK) {
        for (size_t i = 0; i < count; ++i) {
            if (httpd_ws_get_fd_info(tx->server, fds[i]) != HTTPD_WS_CLIENT_WEBSOCKET) continue;
            ws_peer_t *peer = httpd_sess_get_ctx(tx->server, fds[i]);
            if (!tx->source || (peer && tx->source == peer->source))
                httpd_ws_send_frame_async(tx->server, fds[i], &f);
        }
    }
    free(tx);
}

static void ws_send(uint32_t source, const char *json)
{
    ws_tx_t *tx = malloc(sizeof(*tx) + strlen(json) + 1);
    if (!tx) return;
    tx->source = source;
    strcpy(tx->json, json);
    pthread_mutex_lock(&lifecycle);
    tx->server = active;
    if (!active || httpd_queue_work(active, ws_send_work, tx) != ESP_OK) free(tx);
    pthread_mutex_unlock(&lifecycle);
}

void http_server_cli_stop(void)
{
    claw_cli_bind(CLI_WS, NULL);
    pthread_mutex_lock(&lifecycle);
    active = NULL;
    pthread_mutex_unlock(&lifecycle);
}

esp_err_t http_server_register_cli_routes(httpd_handle_t server)
{
    if (!server || !httpd_get_global_transport_ctx(server)) return ESP_ERR_INVALID_ARG;
    const httpd_uri_t routes[] = {
        {.uri = "/api/qwen/cli", .method = HTTP_POST, .handler = command},
        {.uri = "/api/qwen/cli/events", .method = HTTP_GET, .handler = events},
        {.uri = "/api/qwen/pins", .method = HTTP_GET, .handler = pins},
        {.uri = "/api/qwen/pins/reset", .method = HTTP_POST, .handler = pins},
        {.uri = "/api/qwen/bytecode", .method = HTTP_GET, .handler = bytecode},
        {.uri = "/api/qwen/server", .method = HTTP_GET, .handler = server_config},
        {.uri = "/api/qwen/server", .method = HTTP_POST, .handler = server_config},
        {.uri = "/ws/cli", .method = HTTP_GET, .handler = ws_receive, .is_websocket = true},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(*routes); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) return err;
    }
    pthread_mutex_lock(&lifecycle);
    active = server;
    pthread_mutex_unlock(&lifecycle);
    claw_cli_bind(CLI_WS, ws_send);
    return ESP_OK;
}

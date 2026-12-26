// SPDX-License-Identifier: Apache-2.0
#include "cli_internal.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_websocket_client.h"
#include "esp_transport_ssl.h"
#include "esp_transport_tcp.h"
#include "esp_transport_ws.h"
#include "nvs.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char url[512], token[256];
    bool enabled;
} server_config_t;

static server_config_t saved;
static pthread_mutex_t config_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint revision, active;
static pthread_mutex_t tx_lock = PTHREAD_MUTEX_INITIALIZER;
static esp_websocket_client_handle_t client;

static bool valid(const server_config_t *cfg)
{
    const char *url = cfg->url;
    if (!memchr(url, 0, sizeof(cfg->url)) || !memchr(cfg->token, 0, sizeof(cfg->token))) return false;
    if (strpbrk(cfg->token, "\r\n")) return false;
    if (!*url) return !cfg->enabled;
    size_t start = !strncmp(url, "wss://", 6) ? 6 : !strncmp(url, "ws://", 5) ? 5 : 0;
    if (!start || !strcspn(url + start, "/?#") || strchr(url, '@')) return false;
    for (; *url; ++url) if ((unsigned char)*url <= ' ' || *url == 127) return false;
    return true;
}

static size_t origin_length(const char *url)
{
    const char *scheme = strstr(url, "://");
    return scheme ? (size_t)(scheme + 3 - url) + strcspn(scheme + 3, "/?#") : 0;
}

static const char *configure(const cJSON *body)
{
    server_config_t next = saved;
    cJSON *url = cJSON_GetObjectItemCaseSensitive(body, "url");
    cJSON *token = cJSON_GetObjectItemCaseSensitive(body, "token");
    cJSON *clear = cJSON_GetObjectItemCaseSensitive(body, "clear_token");
    cJSON *enable = cJSON_GetObjectItemCaseSensitive(body, "enabled");
    if (!cJSON_IsObject(body) || (enable && !cJSON_IsBool(enable)) || (clear && !cJSON_IsBool(clear)) ||
        (url && (!cJSON_IsString(url) || strlen(url->valuestring) >= sizeof(next.url))) ||
        (token && (!cJSON_IsString(token) || strlen(token->valuestring) >= sizeof(next.token))))
        return "invalid_args";
    if (enable) next.enabled = cJSON_IsTrue(enable);
    if (url) {
        // Never forward a saved Bearer token to a newly selected origin.
        size_t origin = origin_length(saved.url);
        if (origin != origin_length(url->valuestring) || strncmp(saved.url, url->valuestring, origin))
            memset(next.token, 0, sizeof(next.token));
        strlcpy(next.url, url->valuestring, sizeof(next.url));
    }
    if (cJSON_IsTrue(clear)) memset(next.token, 0, sizeof(next.token));
    else if (token && *token->valuestring && strcmp(token->valuestring, "****")) {
        memset(next.token, 0, sizeof(next.token));
        strlcpy(next.token, token->valuestring, sizeof(next.token));
    }
    if (!valid(&next)) return "invalid_server";
    if (!memcmp(&next, &saved, sizeof(next))) return NULL;
    nvs_handle_t handle;
    if (nvs_open("cli_server", NVS_READWRITE, &handle) != ESP_OK) return "storage";
    esp_err_t err = nvs_set_blob(handle, "config", &next, sizeof(next));
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) return "storage";
    saved = next;
    atomic_fetch_add(&revision, 1);
    atomic_store(&active, 0);
    return NULL;
}

cJSON *claw_cli_server(const cJSON *update)
{
    pthread_mutex_lock(&config_lock);
    const char *err = update ? configure(update) : NULL;
    cJSON *out = err ? cli_error(err) : cli_ok();
    if (!err) {
        cJSON_AddBoolToObject(out, "enabled", saved.enabled);
        cJSON_AddStringToObject(out, "url", saved.url);
        cJSON_AddStringToObject(out, "token", saved.token[0] ? "****" : "");
        cJSON_AddBoolToObject(out, "connected", saved.enabled && atomic_load(&active));
    }
    pthread_mutex_unlock(&config_lock);
    return out;
}

static void send_server(uint32_t source, const char *json)
{
    pthread_mutex_lock(&tx_lock);
    uint32_t live = atomic_load(&active);
    if (client && live && (!source || live == source))
        esp_websocket_client_send_text(client, json, strlen(json), pdMS_TO_TICKS(500));
    pthread_mutex_unlock(&tx_lock);
}

void cli_server_init(void)
{
    nvs_handle_t handle;
    if (nvs_open("cli_server", NVS_READONLY, &handle) == ESP_OK) {
        size_t size = sizeof(saved);
        if (nvs_get_blob(handle, "config", &saved, &size) != ESP_OK || size != sizeof(saved) || !valid(&saved))
            memset(&saved, 0, sizeof(saved));
        nvs_close(handle);
    }
    claw_cli_bind(CLI_SERVER, send_server);
}

typedef struct {
    atomic_bool done, connected;
    uint32_t source, version;
    size_t used;
    bool text;
    char line[CLI_LINE_MAX];
} remote_t;

static void on_ws(void *ctx, esp_event_base_t base, int32_t event, void *data)
{
    (void)base;
    remote_t *r = ctx;
    if (r->version != atomic_load(&revision)) return;
    if (event == WEBSOCKET_EVENT_CONNECTED) {
        atomic_store(&active, r->source);
        atomic_store(&r->connected, true);
    } else if (event == WEBSOCKET_EVENT_DATA) {
        esp_websocket_event_data_t *part = data;
        if (part->op_code == 2) r->text = false;
        if (part->op_code == 1 && !part->payload_offset) {
            r->used = 0;
            r->text = true;
        }
        if (!r->text || part->op_code > 1 || part->data_len < 0) return;
        if (r->used + part->data_len <= CLI_LINE_MAX) {
            if (part->data_len) memcpy(r->line + r->used, part->data_ptr, part->data_len);
            r->used += part->data_len;
        } else r->used = CLI_LINE_MAX + 1;
        if (part->fin && part->payload_offset + part->data_len == part->payload_len) {
            r->text = false;
            claw_cli_submit(r->source, r->line, r->used);
        }
    } else if (event == WEBSOCKET_EVENT_DISCONNECTED || event == WEBSOCKET_EVENT_FINISH ||
               event == WEBSOCKET_EVENT_ERROR || event == WEBSOCKET_EVENT_CLOSED) {
        atomic_store(&active, 0);
        atomic_store(&r->done, true);
    }
}

// esp_websocket_client follows 3xx even with auto-reconnect disabled. Permit
// exactly one dial per client so an Upgrade never forwards credentials or CLI
// control to a Location supplied by the peer. Retries create a fresh client.
typedef struct {
    esp_transport_handle_t socket;
    bool dialed;
} remote_link_t;

static int dial_once(esp_transport_handle_t t, const char *host, int port, int timeout)
{
    remote_link_t *link = esp_transport_get_context_data(t);
    if (link->dialed) return -1;
    link->dialed = true;
    return esp_transport_connect(link->socket, host, port, timeout);
}

static esp_transport_handle_t link_socket(esp_transport_handle_t t)
{
    remote_link_t *link = esp_transport_get_context_data(t);
    return link->socket;
}

static int link_read(esp_transport_handle_t t, char *buf, int len, int ms)
{ return esp_transport_read(link_socket(t), buf, len, ms); }
static int link_write(esp_transport_handle_t t, const char *buf, int len, int ms)
{ return esp_transport_write(link_socket(t), buf, len, ms); }
static int link_poll_read(esp_transport_handle_t t, int ms)
{ return esp_transport_poll_read(link_socket(t), ms); }
static int link_poll_write(esp_transport_handle_t t, int ms)
{ return esp_transport_poll_write(link_socket(t), ms); }
static int link_close(esp_transport_handle_t t)
{ return esp_transport_close(link_socket(t)); }

static bool connect_server(const server_config_t *cfg, unsigned version)
{
    // IDF 6.1.1 logs the whole Upgrade request on a failed write, even at ERROR.
    // The remote CLI can connect before the voice client has muted these tags.
    esp_log_level_set("transport_ws", ESP_LOG_NONE);
    esp_log_level_set("websocket_client", ESP_LOG_NONE);
    if (esp_log_level_get("transport_ws") != ESP_LOG_NONE ||
        esp_log_level_get("websocket_client") != ESP_LOG_NONE) return false;
    bool tls = !strncmp(cfg->url, "wss://", 6);
    remote_t rx = {.version = version};
    remote_link_t link = {.socket = tls ? esp_transport_ssl_init() : esp_transport_tcp_init()};
    esp_transport_handle_t gate = esp_transport_init(), transport = NULL;
    if (!link.socket || !gate) goto cleanup;
    if (tls) esp_transport_ssl_crt_bundle_attach(link.socket, esp_crt_bundle_attach);
    esp_transport_set_context_data(gate, &link);
    esp_transport_set_func(gate, dial_once, link_read, link_write, link_close,
                           link_poll_read, link_poll_write, NULL);
    transport = esp_transport_ws_init(gate);
    if (!transport) goto cleanup;
    esp_transport_set_default_port(transport, tls ? 443 : 80);

    const char *uri = strpbrk(cfg->url + (tls ? 6 : 5), "/?");
    char auth[sizeof(cfg->token) + 32], path[sizeof(cfg->url) + 1];
    snprintf(path, sizeof(path), "%s%s", uri && *uri == '/' ? "" : "/", uri ? uri : "");
    snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", cfg->token);
    esp_transport_ws_config_t upgrade = {
        .ws_path = path, .headers = cfg->token[0] ? auth : NULL, .propagate_control_frames = true,
    };
    if (esp_transport_ws_set_config(transport, &upgrade) != ESP_OK) goto cleanup;
    esp_websocket_client_config_t opts = {
        .uri = cfg->url, .disable_auto_reconnect = true, .network_timeout_ms = 5000,
        .ext_transport = transport, .buffer_size = CLI_LINE_MAX, .task_stack = 6144,
    };
    rx.source = claw_cli_connect(CLI_SERVER);
    if (!rx.source) goto cleanup;
    esp_websocket_client_handle_t ws = esp_websocket_client_init(&opts);
    if (!ws) goto cleanup;
    pthread_mutex_lock(&tx_lock);
    client = ws;
    pthread_mutex_unlock(&tx_lock);
    if (esp_websocket_register_events(ws, WEBSOCKET_EVENT_ANY, on_ws, &rx) == ESP_OK &&
        esp_websocket_client_start(ws) == ESP_OK) {
        while (version == atomic_load(&revision) && !atomic_load(&rx.done) && cli_has_ip())
            vTaskDelay(pdMS_TO_TICKS(250));
    }
    pthread_mutex_lock(&tx_lock);
    client = NULL;
    pthread_mutex_unlock(&tx_lock);
    // destroy waits for the client's event task, including the final callback.
    esp_websocket_client_destroy(ws);
    atomic_store(&active, 0);
cleanup:
    if (rx.source) claw_cli_disconnect(rx.source);
    esp_transport_destroy(transport);
    esp_transport_destroy(gate);
    esp_transport_destroy(link.socket);
    return atomic_load(&rx.connected);
}

void cli_server_task(void *arg)
{
    (void)arg;
    cli_eth_start();
    unsigned backoff = 2;
    for (;;) {
        pthread_mutex_lock(&config_lock);
        server_config_t cfg = saved;
        unsigned version = atomic_load(&revision);
        pthread_mutex_unlock(&config_lock);
        if (!cfg.enabled || !cli_has_ip()) {
            backoff = 2;
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        if (connect_server(&cfg, version)) backoff = 2;
        for (unsigned i = 0; i < 4 * backoff && version == atomic_load(&revision); ++i)
            vTaskDelay(pdMS_TO_TICKS(250));
        backoff = version != atomic_load(&revision) ? 2 : backoff < 30 ? backoff * 2 : 60;
    }
}

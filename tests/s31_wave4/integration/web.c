// SPDX-License-Identifier: Apache-2.0
// Use the firmware's parser, revision checks, DATA save and response builder.
// Only the HTTP transport and the service status are supplied by the Host.
#include <assert.h>
#include "http_server_qwen_api.c"

_Static_assert(QWEN_HTTP_W4 && PAGE_MEMORIES == 10, "dedicated W4 handler");

static bool speaking;
static uint64_t pending;
void qr_service_profile_saved(uint64_t revision) { assert(revision); pending = revision; }

const char *qr_status_get(char *state, size_t cap, char *reason, size_t n)
{
    assert(!reason && !n && cap >= sizeof("standby"));
    strcpy(state, speaking ? "speaking" : "standby");
    return "";
}

esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *req, const char *name, char *dst, size_t cap)
{
    assert(req && !strcmp(name, "Content-Type") && cap >= sizeof("application/json"));
    strcpy(dst, "application/json");
    return ESP_OK;
}

int httpd_req_recv(httpd_req_t *req, char *dst, size_t len)
{
    assert(len && len <= req->content_len - req->pos);
    if (len > 31) len = 31;
    memcpy(dst, req->body + req->pos, len);
    req->pos += len;
    return (int)len;
}

esp_err_t httpd_resp_set_status(httpd_req_t *req, const char *status)
{
    req->status = atoi(status);
    return ESP_OK;
}

esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *key, const char *value)
{
    assert(req && key && value);
    return ESP_OK;
}

esp_err_t httpd_resp_send_err(httpd_req_t *req, int status, const char *why)
{
    assert(why);
    req->status = status;
    return ESP_OK;
}

esp_err_t httpd_resp_send_500(httpd_req_t *req)
{
    req->status = 500;
    return ESP_OK;
}

esp_err_t httpd_resp_send(httpd_req_t *req, const char *data, int len)
{
    assert(req->status == 409 && !data && !len);
    return ESP_OK;
}

esp_err_t http_server_send_json_response(httpd_req_t *req, cJSON *root)
{
    assert(cJSON_PrintPreallocated(root, req->reply, sizeof(req->reply), false));
    cJSON_Delete(root);
    req->status = 200;
    return ESP_OK;
}

__attribute__((externally_visible)) void web_request(const char *mode)
{
    speaking = !strcmp(mode, "web-live") || !strcmp(mode, "web-status");
    qr_profile_session_active(!strcmp(mode, "web-live") || !strcmp(mode, "web-rx"));
    char body[PROFILE_BODY_LIMIT + 1];
    assert(fgets(body, sizeof(body), stdin));
    httpd_req_t req = {.body = body, .content_len = strlen(body), .method = HTTP_POST};
    assert(profile_handler(&req) == ESP_OK && req.pos == req.content_len);
    if (strcmp(mode, "web")) {
        if (req.status == 200) assert(pending);
        else assert(!pending);
    }
    qr_profile_session_active(false);
    printf("{\"status\":%d,\"reply\":%s}\n", req.status, req.reply[0] ? req.reply : "null");
}

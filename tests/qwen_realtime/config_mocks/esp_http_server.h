/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stddef.h>
#include "esp_err.h"

enum { HTTP_GET, HTTP_POST, HTTPD_400_BAD_REQUEST = 400, HTTPD_500_INTERNAL_SERVER_ERROR = 500 };
typedef void *httpd_handle_t;
typedef int httpd_err_code_t;
typedef struct {
    int method;
    httpd_handle_t handle;
    size_t content_len;
    const char *type;
    const char *body;
    size_t pos;
    int status;
    char reply[2816];
} httpd_req_t;

typedef struct {
    const char *uri;
    int method;
    esp_err_t (*handler)(httpd_req_t *);
} httpd_uri_t;

esp_err_t httpd_resp_send_500(httpd_req_t *req);
esp_err_t httpd_resp_send_err(httpd_req_t *req, int status, const char *error);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *req, const char *name, char *dst, size_t size);
int httpd_req_recv(httpd_req_t *req, char *dst, size_t len);
esp_err_t httpd_register_uri_handler(httpd_handle_t server, const httpd_uri_t *route);
void *httpd_get_global_transport_ctx(httpd_handle_t server);

enum { HTTPD_404_NOT_FOUND = 404 };
typedef struct {
    unsigned server_port, ctrl_port, max_uri_handlers, stack_size, max_open_sockets, task_caps;
    bool lru_purge_enable;
} httpd_config_t;
#define HTTPD_DEFAULT_CONFIG() ((httpd_config_t){0})
esp_err_t httpd_start(httpd_handle_t *out, const httpd_config_t *config);
esp_err_t httpd_stop(httpd_handle_t server);
esp_err_t httpd_register_err_handler(httpd_handle_t server, httpd_err_code_t error,
                                     esp_err_t (*handler)(httpd_req_t *, httpd_err_code_t));
esp_err_t httpd_resp_set_status(httpd_req_t *req, const char *status);
esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *key, const char *value);
esp_err_t httpd_resp_send(httpd_req_t *req, const char *data, int len);

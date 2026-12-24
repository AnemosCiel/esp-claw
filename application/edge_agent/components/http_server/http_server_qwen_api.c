/* SPDX-License-Identifier: Apache-2.0 */
#include "http_server_priv.h"
#include "qr_config.h"
#include "qr_diag.h"
#include "qr_profile.h"
#include "qwen_realtime.h"
#include "s31_json.h"
#include "wifi_manager.h"

#if CONFIG_QWEN_REALTIME_ONLY && defined(S31_WAVE4) && S31_WAVE4 == 1
#define QWEN_HTTP_W4 1
#include "qr_volume.h"
#else
#define QWEN_HTTP_W4 0
#endif

#include <inttypes.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static atomic_flag config_busy = ATOMIC_FLAG_INIT;

bool http_server_config_try_lock(void)
{
    return !atomic_flag_test_and_set(&config_busy);
}

void http_server_config_unlock(void)
{
    atomic_flag_clear(&config_busy);
}

static void wipe(void *data, size_t size)
{
    volatile unsigned char *p = data;
    while (size--) {
        *p++ = 0;
    }
}

static bool add_diagnostics(cJSON *root)
{
    qr_diag_t d = {0};
    qr_interrupt_totals_t totals;
    qr_diag_snapshot(&d, &totals);
    cJSON *counts = cJSON_AddObjectToObject(root, "interrupt_totals");
    if (!counts || !cJSON_AddNumberToObject(counts, "local_interrupts", totals.local_interrupts) ||
        !cJSON_AddNumberToObject(counts, "vad_interrupts", totals.vad_interrupts) ||
        !cJSON_AddNumberToObject(counts, "stalls", totals.stalls) ||
        !cJSON_AddNumberToObject(counts, "overflows", totals.overflows) ||
        !cJSON_AddNumberToObject(counts, "server_cancelled", totals.server_cancelled) ||
        !cJSON_AddNumberToObject(counts, "server_incomplete", totals.server_incomplete) ||
        !cJSON_AddNumberToObject(counts, "link_errors", totals.link_errors)) {
        return false;
    }
    cJSON *obj = cJSON_AddObjectToObject(root, "diagnostics");
    return obj && cJSON_AddNumberToObject(obj, "output_hz", d.output_hz) &&
           cJSON_AddNumberToObject(obj, "connections", d.connections) &&
           cJSON_AddNumberToObject(obj, "vad_interrupts", d.vad_interrupts) &&
           cJSON_AddNumberToObject(obj, "max_gap_ms", d.max_gap_ms) &&
           cJSON_AddNumberToObject(obj, "dropped_frames", d.dropped_frames) &&
           cJSON_AddNumberToObject(obj, "stalls", d.stalls) &&
           cJSON_AddNumberToObject(obj, "stall_ms", d.stall_ms) &&
           cJSON_AddNumberToObject(obj, "worst_stall_ms", d.worst_stall_ms) &&
           cJSON_AddNumberToObject(obj, "overflows", d.overflows) &&
           cJSON_AddNumberToObject(obj, "wake_state", d.wake_state) &&
           cJSON_AddNumberToObject(obj, "last_issue", d.last_issue) &&
           cJSON_AddNumberToObject(obj, "local_interrupts", d.local_interrupts) &&
           cJSON_AddNumberToObject(obj, "wake_cue_ms", d.wake_cue_ms) &&
           cJSON_AddNumberToObject(obj, "max_reply_ms", d.max_reply_ms) &&
           cJSON_AddNumberToObject(obj, "max_buffer_ms", d.max_buffer_ms) &&
           cJSON_AddNumberToObject(obj, "max_stop_ms", d.max_stop_ms);
}

#if QWEN_HTTP_W4
static bool add_runtime(cJSON *root, const qr_config_t *cfg)
{
    qr_settings_status_t status;
    qr_service_settings(cfg, &status);
    return cJSON_AddNumberToObject(root, "idle_seconds", cfg->idle_seconds) &&
           cJSON_AddStringToObject(root, "default_city", cfg->default_city) &&
           cJSON_AddStringToObject(root, "running_default_city", status.default_city) &&
           cJSON_AddStringToObject(root, "custom_voice", cfg->custom_voice) &&
           cJSON_AddStringToObject(root, "running_voice", status.voice) &&
           cJSON_AddStringToObject(root, "running_custom_voice", status.custom_voice) &&
           cJSON_AddStringToObject(root, "running_vad_mode", status.vad_mode) &&
           cJSON_AddNumberToObject(root, "running_idle_seconds", status.idle_seconds) &&
           cJSON_AddBoolToObject(root, "wake_pending", status.wake_pending) &&
           cJSON_AddBoolToObject(root, "persona_pending", status.persona_pending) &&
           cJSON_AddBoolToObject(root, "restart_required", status.restart_required);
}
#endif

static esp_err_t send_settings(httpd_req_t *req, const qr_config_t *cfg, bool recovery_required)
{
    cJSON *root = cJSON_CreateObject();
    if (!root || !cJSON_AddBoolToObject(root, "recovery_required", recovery_required) ||
        !cJSON_AddBoolToObject(root, "enabled", cfg->enabled) ||
        !cJSON_AddStringToObject(root, "api_key", qr_config_masked_key(cfg)) ||
        !cJSON_AddStringToObject(root, "ws_url", cfg->ws_url) ||
        !cJSON_AddStringToObject(root, "model", cfg->model) ||
        !cJSON_AddStringToObject(root, "voice", cfg->voice) ||
        !cJSON_AddStringToObject(root, "vad_mode", cfg->vad_mode) ||
#if QWEN_HTTP_W4
        !add_runtime(root, cfg) ||
#endif
        (req->method == HTTP_GET && !add_diagnostics(root))) {
        cJSON_Delete(root);
        return httpd_resp_send_500(req);
    }
    return http_server_send_json_response(req, root);
}

static bool read_field(cJSON *root, const char *name, char *out, size_t size)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, name));
    if (!value || strlen(value) >= size) {
        return false;
    }
    strcpy(out, value);
    return true;
}

static const char *parse_settings(cJSON *root, qr_config_t *next, const qr_config_t *saved)
{
    cJSON *enabled = cJSON_GetObjectItemCaseSensitive(root, "enabled");
    cJSON *clear_key = cJSON_GetObjectItemCaseSensitive(root, "clear_api_key");
    int fields = 7;
#if QWEN_HTTP_W4
    if (cJSON_GetObjectItemCaseSensitive(root, "custom_voice")) {
        if (!read_field(root, "custom_voice", next->custom_voice, sizeof(next->custom_voice))) {
            return "Invalid custom voice ID";
        }
        ++fields;
    } else {
        strcpy(next->custom_voice, saved->custom_voice);
    }
    const cJSON *city = cJSON_GetObjectItemCaseSensitive(root, "default_city");
    if (city) {
        if (!qr_city_normalize(cJSON_GetStringValue(city), next->default_city)) return "Invalid default city";
        ++fields;
    } else {
        memcpy(next->default_city, saved->default_city, sizeof(next->default_city));
    }
    const cJSON *idle = cJSON_GetObjectItemCaseSensitive(root, "idle_seconds");
    next->idle_seconds = saved->idle_seconds; // Previous web clients omit this field.
    if (idle) {
        if (!cJSON_IsNumber(idle) || (idle->valuedouble != 10 && idle->valuedouble != 15 &&
                                      idle->valuedouble != 30)) return "Invalid idle seconds";
        next->idle_seconds = (unsigned char)idle->valuedouble;
        ++fields;
    }
#endif
    if (!cJSON_IsObject(root) || cJSON_GetArraySize(root) != fields ||
        !cJSON_IsBool(enabled) || !cJSON_IsBool(clear_key) ||
        !read_field(root, "api_key", next->api_key, sizeof(next->api_key)) ||
        !read_field(root, "ws_url", next->ws_url, sizeof(next->ws_url)) ||
        !read_field(root, "voice", next->voice, sizeof(next->voice)) ||
        !read_field(root, "model", next->model, sizeof(next->model)) ||
        !read_field(root, "vad_mode", next->vad_mode, sizeof(next->vad_mode))) {
        return "Invalid or oversized Qwen settings";
    }
    next->enabled = cJSON_IsTrue(enabled);
    return qr_config_prepare(next, saved, cJSON_IsTrue(clear_key));
}

/* Allow only JSON, optionally with one UTF-8 charset. HTTP optional
 * whitespace is SP / HTAB, never a line break or part of a token. */
static bool is_json_type(char *type)
{
    static const char json[] = "application/json";
    type += strspn(type, " \t");
    size_t len = strlen(type);
    while (len && (type[len - 1] == ' ' || type[len - 1] == '\t')) {
        type[--len] = '\0';
    }
    if (strncasecmp(type, json, sizeof(json) - 1) != 0) {
        return false;
    }
    type += sizeof(json) - 1;
    type += strspn(type, " \t");
    if (!*type) {
        return true;
    }
    if (*type++ != ';') {
        return false;
    }
    type += strspn(type, " \t");
    return strcasecmp(type, "charset=utf-8") == 0 || strcasecmp(type, "charset=\"utf-8\"") == 0;
}


static void wipe_values(cJSON *root)
{
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, root) {
        if (item->valuestring) {
            wipe(item->valuestring, strlen(item->valuestring));
        }
        if (item->child) wipe_values(item);
    }
}

static void free_settings(cJSON *root)
{
    wipe_values(root);
    cJSON_Delete(root);
}

static cJSON *receive_settings(httpd_req_t *req, size_t max_size, unsigned max_depth)
{
    char type[40];
    if (req->content_len == 0 || req->content_len > max_size ||
        httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
        !is_json_type(type)) {
        return NULL;
    }
    char *buf = calloc(1, req->content_len + 1);
    if (!buf) {
        return NULL;
    }
    size_t offset = 0;
    while (offset < req->content_len) {
        int n = httpd_req_recv(req, buf + offset, req->content_len - offset);
        if (n <= 0) {
            break;
        }
        offset += (size_t)n;
    }
    /* Only unsigned integer literals are used. Reject rounded fractions
     * and exponents before conversion. Field types are checked by the route. */
    cJSON *root = offset == req->content_len ?
                  s31_json_parse_uint(buf, offset, max_size, max_depth, 24, NULL) : NULL;
    wipe(buf, req->content_len);
    free(buf);
    return root;
}

#if QWEN_HTTP_W4
static esp_err_t probe_handler(httpd_req_t *req)
{
    cJSON *body = receive_settings(req, 3072, 1);
    qr_config_t *pair = calloc(2, sizeof(*pair));
    const char *result = "invalid";
    if (pair && cJSON_IsObject(body)) {
        esp_err_t loaded = qr_config_load(pair);
        if (loaded == ESP_OK || loaded == ESP_ERR_INVALID_RESPONSE) {
            qr_config_t *candidate = &pair[1];
            qr_config_defaults(candidate);
            candidate->enabled = true;
            int count = cJSON_GetArraySize(body);
            bool supplied = count == 2 &&
                            read_field(body, "ws_url", candidate->ws_url, sizeof(candidate->ws_url)) &&
                            read_field(body, "api_key", candidate->api_key, sizeof(candidate->api_key));
            if (!count) strcpy(candidate->ws_url, pair->ws_url);
            if ((!count || supplied) && !qr_config_prepare(candidate, pair, false) &&
                candidate->api_key[0]) {
                result = qr_probe_connection(candidate);
            }
        } else {
            result = "network";
        }
    }
    free_settings(body);
    if (pair) {
        wipe(pair, 2 * sizeof(*pair));
        free(pair);
    }
    cJSON *reply = cJSON_CreateObject();
    if (!reply || !cJSON_AddStringToObject(reply, "result", result)) {
        cJSON_Delete(reply);
        return httpd_resp_send_500(req);
    }
    return http_server_send_json_response(req, reply);
}
#endif

static esp_err_t settings_handler(httpd_req_t *req)
{
    bool writing = req->method == HTTP_POST;
    qr_config_t *configs = calloc(writing ? 2 : 1, sizeof(*configs));
    if (!configs) {
        return httpd_resp_send_500(req);
    }
    esp_err_t result;
    /* A corrupt record has already been replaced by empty defaults in RAM.
     * Let the operator re-enter settings, without treating I/O errors as absence. */
    esp_err_t load_err = qr_config_load(configs);
    bool recovery = load_err == ESP_ERR_INVALID_RESPONSE;
    if (load_err != ESP_OK && !recovery) {
        result = httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot read Qwen settings");
    } else if (!writing) {
        result = send_settings(req, configs, recovery);
    } else {
        cJSON *root = receive_settings(req, 3072, 1);
        qr_config_t *next = &configs[1];
        const char *error = root ? parse_settings(root, next, configs) : "Expected a flat JSON object";
        free_settings(root);
        if (error) {
            result = httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, error);
        } else if (qr_config_save(next) != ESP_OK) {
            result = httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot write Qwen settings");
        } else {
            result = send_settings(req, next, false);
        }
    }
    wipe(configs, (writing ? 2 : 1) * sizeof(*configs));
    free(configs);
    return result;
}

/* An SSID can be arbitrary octets. Only return names representable as
 * editable, unambiguous UTF-8 text in the JSON provisioning form. */
static bool wifi_text_valid(const char *text)
{
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        unsigned first = *p++;
        if (first < 0x20 || first == 0x7f) return false;
        if (first < 0x80) continue;
        if (first < 0xc2 || first > 0xf4) return false;
        /* Reject C1 controls, overlong encodings, surrogates and > U+10FFFF. */
        if ((first == 0xc2 && *p < 0xa0) || (first == 0xe0 && *p < 0xa0) ||
            (first == 0xed && *p >= 0xa0) || (first == 0xf0 && *p < 0x90) ||
            (first == 0xf4 && *p >= 0x90)) return false;
        unsigned tail = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        while (tail--) {
            if ((*p++ & 0xc0) != 0x80) return false;
        }
    }
    return true;
}

typedef struct {
    const char *ssid;
    const char *password;
    const char *ap_ssid;
    const char *ap_password;
    const char *behavior;
} wifi_update_t;

static bool parse_wifi(cJSON *root, wifi_update_t *update)
{
    if (!cJSON_IsObject(root)) return false;
    cJSON *field = cJSON_GetObjectItemCaseSensitive(root, "mode");
    const char *mode = cJSON_GetStringValue(field);
    bool sta = mode && !strcmp(mode, "sta");
    bool ap = mode && !strcmp(mode, "ap");
    bool both = mode && !strcmp(mode, "apsta");
    if (field && !sta && !ap && !both) return false;

    /* Each schema requires every named field exactly once. Checking the
     * total as well rejects duplicates, unknown fields and mixed modes. */
    if (cJSON_GetArraySize(root) != (ap ? 4 : both ? 5 : sta ? 3 : 2)) return false;
    if (ap) {
        if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "confirm_ap_only"))) return false;
        update->ssid = update->password = "";
    } else {
        update->ssid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "wifi_ssid"));
        update->password = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "wifi_password"));
        if (!update->ssid || !*update->ssid || strlen(update->ssid) > 31 ||
            !update->password || (*update->password && strlen(update->password) < 8) ||
            strlen(update->password) > 63 ||
            (field && (!wifi_text_valid(update->ssid) || !wifi_text_valid(update->password)))) return false;
    }
    if (ap || both) {
        update->ap_ssid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "ap_ssid"));
        update->ap_password = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "ap_password"));
        if (!update->ap_ssid || !*update->ap_ssid || strlen(update->ap_ssid) > 32 ||
            !update->ap_password || strlen(update->ap_password) < 8 || strlen(update->ap_password) > 63 ||
            !wifi_text_valid(update->ap_ssid) || !wifi_text_valid(update->ap_password) ||
            !strcmp(update->ssid, update->ap_ssid)) return false;
        update->behavior = "keep";
    } else if (sta) {
        update->behavior = "close_on_sta";
    }
    /* Legacy forms leave both the saved AP and its behavior untouched. */
    return true;
}

static esp_err_t wifi_handler(httpd_req_t *req)
{
    cJSON *root = receive_settings(req, 2048, 1);
    wifi_update_t update = {0};
    if (!parse_wifi(root, &update)) {
        free_settings(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi settings or confirmation");
    }

    // Never expose the full app configuration or place it on the TLS task stack.
    app_config_t *config = calloc(1, sizeof(*config));
    if (!config || !http_server_config_try_lock()) {
        free(config);
        free_settings(root);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Configuration busy, retry");
    }
    http_server_services_t *services = &http_server_ctx()->services;
    esp_err_t err = services->load_config(config);
    bool invalid = false;
    if (err == ESP_OK) {
        wipe(config->wifi_ssid, sizeof(config->wifi_ssid));
        wipe(config->wifi_password, sizeof(config->wifi_password));
        strcpy(config->wifi_ssid, update.ssid);
        strcpy(config->wifi_password, update.password);
        if (update.ap_ssid) {
            wipe(config->ap_ssid, sizeof(config->ap_ssid));
            wipe(config->ap_password, sizeof(config->ap_password));
            strcpy(config->ap_ssid, update.ap_ssid);
            strcpy(config->ap_password, update.ap_password);
        }
        if (update.behavior) strcpy(config->ap_behavior, update.behavior);
        invalid = app_config_validate_wifi(config, NULL) != ESP_OK;
        if (!invalid) {
            err = services->save_config(config);
        }
    }
    http_server_config_unlock();
    wipe(config, sizeof(*config));
    free(config);
    free_settings(root);
    if (invalid) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi settings");
    }
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot save Wi-Fi settings");
    }
    cJSON *reply = cJSON_CreateObject();
    if (!reply || !cJSON_AddBoolToObject(reply, "ok", true)) {
        cJSON_Delete(reply);
        return httpd_resp_send_500(req);
    }
    return http_server_send_json_response(req, reply);
}

enum { WIFI_SCAN_LIMIT = 24, WIFI_RESULT_LIMIT = 12 };

static int strongest_first(const void *a, const void *b)
{
    const wifi_manager_scan_record_t *left = a, *right = b;
    return right->rssi - left->rssi;
}

static cJSON *scan_reply(wifi_manager_scan_record_t *records, uint16_t count)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *networks = root ? cJSON_AddArrayToObject(root, "networks") : NULL;
    if (!networks) {
        cJSON_Delete(root);
        return NULL;
    }
    qsort(records, count, sizeof(*records), strongest_first);
    unsigned added = 0;
    for (unsigned i = 0; i < count && added < WIFI_RESULT_LIMIT; ++i) {
        const char *ssid = records[i].ssid;
        /* 32 octets can be valid over the air, but wifi_manager uses strlcpy
         * into sta.ssid[32]. Match app_config_validate_wifi's 31-byte limit
         * so every offered name can be saved and joined without truncation. */
        if (!*ssid || !memchr(ssid, 0, 32) || !wifi_text_valid(ssid)) continue;
        unsigned j = 0;
        while (j < added && strcmp(records[j].ssid, ssid)) ++j;
        if (j < added) continue;

        cJSON *item = cJSON_CreateObject();
        if (!item || !cJSON_AddStringToObject(item, "ssid", ssid) ||
            !cJSON_AddNumberToObject(item, "rssi", records[i].rssi) ||
            !cJSON_AddBoolToObject(item, "secure", records[i].authmode != WIFI_AUTH_OPEN) ||
            !cJSON_AddItemToArray(networks, item)) {
            cJSON_Delete(item);
            cJSON_Delete(root);
            return NULL;
        }
        /* Compact the accepted names in-place for bounded de-duplication. */
        records[added++] = records[i];
    }
    return root;
}

static bool service_idle(void)
{
    char state[24] = {0};
    /* A live service may report "error" over an active session if audio
     * faults. Allow setup errors only before a model has started. */
    const char *model = qr_status_get(state, sizeof(state), NULL, 0);
    return !strcmp(state, "sleeping") || !strcmp(state, "standby") ||
           !strcmp(state, "unconfigured") || !strcmp(state, "disabled") ||
           (!strcmp(state, "error") && model && !*model);
}

static bool scan_allowed(void)
{
    http_server_wifi_status_t status = {0};
    return http_server_ctx()->services.get_wifi_status(&status) == ESP_OK &&
           (status.ap_active || status.wifi_connected) && service_idle();
}

#if QWEN_HTTP_W4
/* 2024 payload bytes (240 + 120 + 96 + 3*96 + 10*128) at six wire
 * bytes each for JSON Unicode escapes, plus escaped keys and envelope. */
enum { PAGE_MEMORIES = 10, PROFILE_BODY_LIMIT = 16 * 1024 };
_Static_assert(PAGE_MEMORIES == QR_MEMORY_COUNT, "Expose every DATA position");
static const char *const memory_keys[PAGE_MEMORIES] = {
    "memory1", "memory2", "memory3", "memory4", "memory5",
    "memory6", "memory7", "memory8", "memory9", "memory10"
};
#else
/* The shipped page edits four fields. Overlay them on the loaded revision
 * so a legacy save cannot clear or disclose the other six DATA entries. */
enum { PAGE_MEMORIES = 4, PROFILE_BODY_LIMIT = 2816 };
_Static_assert(PAGE_MEMORIES <= QR_MEMORY_COUNT, "Legacy form requires four memories");
static const char *const memory_keys[PAGE_MEMORIES] = {"memory1", "memory2", "memory3", "memory4"};
#endif

static bool unsigned_field(const cJSON *item, uint32_t max)
{
    return cJSON_IsNumber(item) && item->valuedouble >= 0 && item->valuedouble <= max &&
           item->valuedouble == (uint32_t)item->valuedouble;
}

/* Empty person fields are required for guest mode. Never alias slot zero
 * to the previously selected person, including during an activation. */
static bool person_field(cJSON *body, const char *key, char *field, size_t size)
{
    if (field) {
        memset(field, 0, size);
        return read_field(body, key, field, size);
    }
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, key));
    return value && !*value;
}

static qr_profile_result_t update_profile(cJSON *body, qr_profile_t *p, unsigned slot, unsigned memories)
{
    const cJSON *revision = cJSON_GetObjectItemCaseSensitive(body, "revision");
    const cJSON *activate = cJSON_GetObjectItemCaseSensitive(body, "activate");
    if (!cJSON_IsBool(activate)) return QR_PROFILE_INVALID;
    if (unsigned_field(revision, UINT32_MAX)) {
        if ((uint32_t)revision->valuedouble != p->revision) return QR_PROFILE_CONFLICT;
    } else {
        /* QRP1 revisions fit in uint32_t. Never round a DATA revision
         * through a JSON double or accept a prefix of its decimal string. */
        const char *rev = cJSON_GetStringValue(revision);
#if QWEN_HTTP_W4
        if (!rev || !*rev || (rev[0] == '0' && rev[1]) || rev[strspn(rev, "0123456789")] ||
            strlen(rev) > 20 || (strlen(rev) == 20 && strcmp(rev, "18446744073709551615") > 0)) {
            return QR_PROFILE_INVALID;
        }
        char current[21];
        snprintf(current, sizeof(current), "%" PRIu64, p->revision);
        if (strcmp(rev, current)) return QR_PROFILE_CONFLICT;
#else
        if (!rev || *rev < '1' || *rev > '9' || strlen(rev) > 20 ||
            rev[strspn(rev, "0123456789")]) return QR_PROFILE_INVALID;
        uint64_t stored = p->revision;
        char current[21];
        snprintf(current, sizeof(current), "%" PRIu64, stored);
        if (stored <= UINT32_MAX || strcmp(rev, current)) return QR_PROFILE_CONFLICT;
#endif
    }
    /* Older clients submit only soul and person fields. The optional object
     * replaces all three supplements together, including explicit clears. */
    cJSON *styles = cJSON_GetObjectItemCaseSensitive(body, "styles");
    if (styles) {
        if (!cJSON_IsObject(styles) || cJSON_GetArraySize(styles) != QR_STYLE_COUNT) return QR_PROFILE_INVALID;
        memset(p->styles, 0, sizeof(p->styles));
        for (unsigned i = 0; i < QR_STYLE_COUNT; ++i) {
            if (!read_field(styles, qr_style_voices[i], p->styles[i], sizeof(p->styles[i]))) {
                return QR_PROFILE_INVALID;
            }
        }
    }
    qr_person_t *person = slot ? &p->people[slot - 1] : NULL;
    memset(p->soul, 0, sizeof(p->soul));
    if (!read_field(body, "soul", p->soul, sizeof(p->soul)) ||
        !person_field(body, "relation", person ? person->relation : NULL, sizeof(person->relation)) ||
        !person_field(body, "care", person ? person->care : NULL, sizeof(person->care))) {
        return QR_PROFILE_INVALID;
    }
    for (unsigned i = 0; i < memories; ++i) {
        if (!person_field(body, memory_keys[i], person ? person->memories[i] : NULL, sizeof(person->memories[i]))) {
            return QR_PROFILE_INVALID;
        }
    }
    if (cJSON_IsTrue(activate)) p->active = slot;
    if (!qr_profile_valid(p)) return QR_PROFILE_INVALID;
    if (!http_server_config_try_lock()) return QR_PROFILE_BUSY;
#if QWEN_HTTP_W4
    uint64_t previous = p->revision;
    qr_profile_result_t result = qr_profile_save_web(p, service_idle());
    if (result == QR_PROFILE_OK && previous != p->revision) qr_service_profile_saved(p->revision);
#else
    qr_profile_result_t result = service_idle() ? qr_profile_save_when_idle(p) : QR_PROFILE_BUSY;
#endif
    http_server_config_unlock();
    return result;
}

static cJSON *profile_reply(const qr_profile_t *p, unsigned slot)
{
    const qr_person_t *person = slot ? &p->people[slot - 1] : NULL;
    cJSON *reply = cJSON_CreateObject();
    uint64_t stored = p->revision;
    char revision[21];
    snprintf(revision, sizeof(revision), "%" PRIu64, stored);
    bool ok = reply && cJSON_AddNumberToObject(reply, "slot", slot) &&
              cJSON_AddNumberToObject(reply, "active", p->active) &&
#if QWEN_HTTP_W4
              cJSON_AddStringToObject(reply, "revision", revision) &&
#else
              (stored <= UINT32_MAX ? cJSON_AddNumberToObject(reply, "revision", stored) :
                                      cJSON_AddStringToObject(reply, "revision", revision)) &&
#endif
              cJSON_AddStringToObject(reply, "soul", p->soul) &&
              cJSON_AddStringToObject(reply, "relation", person ? person->relation : "") &&
              cJSON_AddStringToObject(reply, "care", person ? person->care : "");
    cJSON *styles = ok ? cJSON_AddObjectToObject(reply, "styles") : NULL;
    ok = styles != NULL;
    for (unsigned i = 0; ok && i < QR_STYLE_COUNT; ++i) {
        ok = cJSON_AddStringToObject(styles, qr_style_voices[i], p->styles[i]) != NULL;
    }
    for (unsigned i = 0; ok && i < PAGE_MEMORIES; ++i) {
        ok = cJSON_AddStringToObject(reply, memory_keys[i], person ? person->memories[i] : "") != NULL;
    }
    if (ok) return reply;
    free_settings(reply);
    return NULL;
}

static esp_err_t profile_handler(httpd_req_t *req)
{
    cJSON *body = receive_settings(req, PROFILE_BODY_LIMIT, 2);
    if (!cJSON_IsObject(body)) {
        free_settings(body);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid profile request");
    }
    const char *op = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "op"));
    const cJSON *index = cJSON_GetObjectItemCaseSensitive(body, "slot");
    const cJSON *styles = cJSON_GetObjectItemCaseSensitive(body, "styles");
    bool save = op && !strcmp(op, "save");
    int memories = PAGE_MEMORIES;
    int fields = 7 + !!styles;
#if QWEN_HTTP_W4
    const cJSON *source = cJSON_GetObjectItemCaseSensitive(body, "sourceSlot");
    fields += !!source;
    /* Only the legacy four-position form can omit the loaded slot.
     * Always overlay it on the current snapshot, preserving slots 5..10. */
    if (cJSON_GetArraySize(body) == fields + 4) memories = 4;
    if (save && (source || memories == PAGE_MEMORIES) && !unsigned_field(source, QR_PROFILE_COUNT)) {
        free_settings(body);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid source slot");
    }
#endif
    /* Requiring every field and the exact count also rejects duplicate keys. */
    if (!op || (!save && strcmp(op, "read")) ||
        ((save || index) && !unsigned_field(index, QR_PROFILE_COUNT)) ||
        cJSON_GetArraySize(body) != (save ? fields + memories : (index ? 2 : 1))) {
        free_settings(body);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid profile request");
    }
    qr_profile_t *p = calloc(1, sizeof(*p));
    qr_profile_result_t result = p ? qr_profile_load(p) : QR_PROFILE_ERROR;
    cJSON *reply = NULL;
    if (result == QR_PROFILE_OK) {
        unsigned slot = index ? (unsigned)index->valuedouble : p->active;
        if (!qr_profile_valid(p)) result = QR_PROFILE_ERROR;
#if QWEN_HTTP_W4
        else if (save && source && source->valuedouble != slot) result = QR_PROFILE_CONFLICT;
#endif
        else if (save) result = update_profile(body, p, slot, memories);
        if (result == QR_PROFILE_OK) reply = profile_reply(p, slot);
    }
    free_settings(body);
    if (p) {
        wipe(p, sizeof(*p));
        free(p);
    }
    if (reply) return http_server_send_json_response(req, reply);
    if (result == QR_PROFILE_INVALID) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid profile");
    if (result == QR_PROFILE_BUSY || result == QR_PROFILE_CONFLICT) {
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
#if QWEN_HTTP_W4
        httpd_resp_set_status(req, "409 Conflict");
#else
        httpd_resp_set_status(req, result == QR_PROFILE_BUSY ? "503 Service Unavailable" : "409 Conflict");
#endif
        return httpd_resp_send(req, NULL, 0);
    }
    return httpd_resp_send_500(req);
}

#if QWEN_HTTP_W4
static esp_err_t volume_handler(httpd_req_t *req)
{
    if (req->method == HTTP_POST) {
        cJSON *body = receive_settings(req, 256, 1);
        const cJSON *level = cJSON_GetObjectItemCaseSensitive(body, "level");
        const cJSON *muted = cJSON_GetObjectItemCaseSensitive(body, "muted");
        if (!cJSON_IsObject(body) || (!level && !muted) || cJSON_GetArraySize(body) != !!level + !!muted ||
            (level && !unsigned_field(level, 100)) || (muted && !cJSON_IsBool(muted))) {
            free_settings(body);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid volume");
        }
        int next_level = level ? (int)level->valuedouble : -1;
        int next_muted = muted ? cJSON_IsTrue(muted) : -1;
        free_settings(body);
        if (!qr_volume_set_guarded(next_level, next_muted, NULL, NULL)) return httpd_resp_send_500(req);
    } else if (req->content_len) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Unexpected body");
    }
    qr_volume_state_t state = qr_volume_get();
    cJSON *reply = cJSON_CreateObject();
    if (!reply || !cJSON_AddNumberToObject(reply, "level", state.level) ||
        !cJSON_AddBoolToObject(reply, "muted", state.muted) ||
        !cJSON_AddBoolToObject(reply, "saved", state.saved)) {
        cJSON_Delete(reply);
        return httpd_resp_send_500(req);
    }
    return http_server_send_json_response(req, reply);
}
#endif

static esp_err_t wifi_scan_handler(httpd_req_t *req)
{
    cJSON *body = receive_settings(req, 64, 1);
    bool empty = cJSON_IsObject(body) && cJSON_GetArraySize(body) == 0;
    free_settings(body);
    if (!empty) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Expected an empty JSON object");
    }
    wifi_manager_scan_record_t *records = calloc(WIFI_SCAN_LIMIT, sizeof(*records));
    if (!records) return httpd_resp_send_500(req);
    if (!http_server_config_try_lock()) {
        free(records);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Configuration busy, retry");
    }
    uint16_t count = 0;
    /* wifi_manager temporarily enables STA for AP-only provisioning and
     * restores the original mode before returning, including on errors. */
    esp_err_t err = scan_allowed() ? wifi_manager_scan_aps(records, WIFI_SCAN_LIMIT, &count)
                                   : ESP_ERR_INVALID_STATE;
    http_server_config_unlock();
    cJSON *reply = err == ESP_OK && count <= WIFI_SCAN_LIMIT ? scan_reply(records, count) : NULL;
    free(records);
    if (!reply) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Wi-Fi scan unavailable, retry when idle");
    }
    return http_server_send_json_response(req, reply);
}

esp_err_t http_server_register_qwen_routes(httpd_handle_t server)
{
    // Only esp_https_server installs a global TLS context on this board.
    // Reject accidental registration on the plain captive portal.
    if (!server || !httpd_get_global_transport_ctx(server)) {
        return ESP_ERR_INVALID_ARG;
    }
#if CONFIG_QWEN_REALTIME_ONLY
    if (http_server_ctx()->storage_readonly) {
        return ESP_ERR_INVALID_STATE;
    }
#endif
    httpd_uri_t route = {
        .uri = "/api/qwen-realtime",
        .method = HTTP_GET,
        .handler = settings_handler,
    };
    esp_err_t err = httpd_register_uri_handler(server, &route);
    if (err != ESP_OK) {
        return err;
    }
    route.method = HTTP_POST;
    err = httpd_register_uri_handler(server, &route);
    if (err != ESP_OK) {
        return err;
    }
    route.uri = "/api/qwen-wifi";
    route.handler = wifi_handler;
    err = httpd_register_uri_handler(server, &route);
    if (err != ESP_OK) {
        return err;
    }
    route.uri = "/api/qwen-wifi/scan";
    route.handler = wifi_scan_handler;
    err = httpd_register_uri_handler(server, &route);
    if (err != ESP_OK) {
        return err;
    }
    route.uri = "/api/qwen/profile";
    route.handler = profile_handler;
#if QWEN_HTTP_W4
    err = httpd_register_uri_handler(server, &route);
    if (err != ESP_OK) return err;
    route.uri = "/api/qwen/volume";
    route.handler = volume_handler;
    route.method = HTTP_GET;
    err = httpd_register_uri_handler(server, &route);
    if (err != ESP_OK) return err;
    route.method = HTTP_POST;
    err = httpd_register_uri_handler(server, &route);
    if (err != ESP_OK) return err;
    route.uri = "/api/qwen/test-connection";
    route.handler = probe_handler;
#endif
    return httpd_register_uri_handler(server, &route);
}

/* SPDX-License-Identifier: Apache-2.0 */
#include "qr_config.h"

#include <stddef.h>
#include <string.h>
#include <strings.h>

#define QR_PATH "/api-ws/v1/realtime"
#define QR_QUERY "?model="

void qr_config_defaults(qr_config_t *out)
{
    memset(out, 0, sizeof(*out));
    strcpy(out->ws_url, QR_DEFAULT_WS_URL);
    strcpy(out->model, QR_DEFAULT_MODEL);
    strcpy(out->voice, QR_DEFAULT_VOICE);
    strcpy(out->vad_mode, "semantic_vad");
}

const char *qr_config_masked_key(const qr_config_t *cfg)
{
    return cfg && cfg->api_key[0] ? "sk-****" : "";
}

static bool alphanumeric(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

static bool valid_token(const char *s, size_t capacity)
{
    if (!memchr(s, '\0', capacity) || !alphanumeric(*s)) {
        return false;
    }
    for (; *s; ++s) {
        if (!alphanumeric(*s) && *s != '-' && *s != '_' && *s != '.') {
            return false;
        }
    }
    return true;
}

static bool equal_part(const char *start, const char *end, const char *target)
{
    size_t len = (size_t)(end - start);
    return strlen(target) == len && memcmp(start, target, len) == 0;
}

static bool omni38(const char *model)
{
    return !strncmp(model, "qwen3.8-", sizeof("qwen3.8-") - 1);
}

bool qr_config_needs_workspace(const qr_config_t *cfg)
{
    if (!cfg || !omni38(cfg->model)) {
        return false;
    }
    const char local[] = "wss://dashscope.aliyuncs.com/";
    const char intl[] = "wss://dashscope-intl.aliyuncs.com/";
    return !strncmp(cfg->ws_url, local, sizeof(local) - 1) ||
           !strncmp(cfg->ws_url, intl, sizeof(intl) - 1);
}

static bool valid_host(const char *host, const char *end)
{
    if (equal_part(host, end, "dashscope.aliyuncs.com") ||
        equal_part(host, end, "dashscope-intl.aliyuncs.com")) {
        return true;
    }
    const char *dot = memchr(host, '.', (size_t)(end - host));
    if (!dot || dot == host || dot - host > 63 || *host == '-' || dot[-1] == '-') {
        return false;
    }
    for (const char *p = host; p < dot; ++p) {
        if (!alphanumeric(*p) && *p != '-') {
            return false;
        }
    }
    return equal_part(dot, end, ".cn-beijing.maas.aliyuncs.com") ||
           equal_part(dot, end, ".ap-southeast-1.maas.aliyuncs.com");
}

/* Narrow endpoint grammar prevents userinfo, ports, redirects via paths,
 * embedded credentials, control bytes and ambiguous/duplicate model params. */
static const char *endpoint_end(const qr_config_t *cfg)
{
    const char *url = cfg->ws_url;
    const char scheme[] = "wss://";
    if (!memchr(url, '\0', sizeof(cfg->ws_url)) || strncmp(url, scheme, sizeof(scheme) - 1)) {
        return NULL;
    }
    const char *host = url + sizeof(scheme) - 1;
    const char *path = strchr(host, '/');
    if (!path || !valid_host(host, path) || strncmp(path, QR_PATH, sizeof(QR_PATH) - 1)) {
        return NULL;
    }
    const char *end = path + sizeof(QR_PATH) - 1;
    if (*end && (strncmp(end, QR_QUERY, sizeof(QR_QUERY) - 1) ||
                 !valid_token(end + sizeof(QR_QUERY) - 1, sizeof(cfg->model)))) {
        return NULL;
    }
    return end;
}

/* Require a DNS name with a public-looking suffix. No IP literals, userinfo
 * or local names. Actual DNS resolution and fetching happen at DashScope. */
static bool voiceprint_host(const char *host, const char *end)
{
    if (end - host > 4 && !memcmp(end - 4, ":443", 4)) end -= 4;
    if (end - host > 253) return false;
    const char *label = host;
    for (const char *p = host; p <= end; ++p) {
        if (p != end && *p != '.') {
            if (!alphanumeric(*p) && *p != '-') return false;
            continue;
        }
        if (p == label || p - label > 63 || *label == '-' || p[-1] == '-') return false;
        if (p == end) break;
        label = p + 1;
    }
    if (label == host || end - label < 2) return false;
    for (const char *p = label; p < end; ++p) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))) return false;
    }
    static const char *const reserved[] = {
        "localhost", "local", "lan", "internal", "home", "arpa", "invalid", "test", "onion",
    };
    for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); ++i) {
        size_t len = (size_t)(end - label);
        if (strlen(reserved[i]) == len && !strncasecmp(label, reserved[i], len)) return false;
    }
    return true;
}

static bool valid_voiceprint_url(const char *url)
{
    const char scheme[] = "https://";
    if (strncmp(url, scheme, sizeof(scheme) - 1)) return false;
    const char *host = url + sizeof(scheme) - 1;
    const char *path = strchr(host, '/');
    if (!path || !path[1] || path[1] == '?' || !voiceprint_host(host, path)) return false;
    for (const char *p = path; *p; ++p) {
        if (*p == '%') {
            if (!p[1] || !p[2] || !strchr("0123456789ABCDEFabcdef", p[1]) ||
                !strchr("0123456789ABCDEFabcdef", p[2]) || p[1] == '0' || p[1] == '1' ||
                (p[1] == '7' && (p[2] == 'F' || p[2] == 'f'))) return false;
            p += 2;
        } else if (!alphanumeric(*p) && !strchr("-._~:/?@!$&()*+,;=", *p)) {
            return false;
        }
    }
    return true;
}

static const char *validate_fields(const qr_config_t *cfg)
{
    /* Check raw NVS representation before evaluating a potentially invalid bool. */
    if (!cfg || *(const unsigned char *)&cfg->enabled > 1) {
        return "Invalid enable switch";
    }
    if (cfg->api_key[0] && !valid_token(cfg->api_key, sizeof(cfg->api_key))) {
        return "Invalid API key";
    }
    if (!valid_token(cfg->model, sizeof(cfg->model)) || !valid_token(cfg->voice, sizeof(cfg->voice))) {
        return "Invalid model or voice";
    }
    if (!memchr(cfg->vad_mode, '\0', sizeof(cfg->vad_mode))) {
        return "Invalid VAD mode";
    }
    if (cfg->voiceprint_url[0]) {
        if (!memchr(cfg->voiceprint_url, '\0', sizeof(cfg->voiceprint_url)) ||
            !valid_voiceprint_url(cfg->voiceprint_url)) {
            return "Use a public HTTPS audio URL for voiceprint registration";
        }
        if (strcmp(cfg->model, QR_VOICEPRINT_MODEL) || strcmp(cfg->vad_mode, QR_VOICEPRINT_VAD)) {
            return "Voiceprint requires " QR_VOICEPRINT_MODEL " and " QR_VOICEPRINT_VAD;
        }
    } else if (!strcmp(cfg->model, QR_VOICEPRINT_MODEL) || !strcmp(cfg->vad_mode, QR_VOICEPRINT_VAD)) {
        return "Voiceprint mode requires a reference audio URL";
    } else if (strcmp(cfg->vad_mode, "semantic_vad") && strcmp(cfg->vad_mode, "server_vad")) {
        return "Invalid VAD mode";
    }
    return NULL;
}

bool qr_config_valid(const qr_config_t *cfg)
{
    if (validate_fields(cfg)) {
        return false;
    }
    const char *end = endpoint_end(cfg);
    return end && *end && !strcmp(end + sizeof(QR_QUERY) - 1, cfg->model);
}

const char *qr_config_prepare(qr_config_t *next, const qr_config_t *saved, bool clear_key, bool clear_voiceprint)
{
    if (!next || !qr_config_valid(saved) || saved == next) {
        return "Invalid previous configuration";
    }
    const char *end = endpoint_end(next);
    if (!end) {
        return "Use the DashScope or workspace WSS endpoint with /api-ws/v1/realtime";
    }
    size_t base_len = (size_t)(end - next->ws_url);
    bool changed = strncmp(saved->ws_url, next->ws_url, base_len) || saved->ws_url[base_len] != '?';
    if (clear_voiceprint && next->voiceprint_url[0]) {
        return "Cannot set and clear voiceprint together";
    }
    if (!next->voiceprint_url[0] && !clear_voiceprint && saved->voiceprint_url[0]) {
        if (changed) return "Re-enter or clear the voiceprint URL when changing endpoints";
        strcpy(next->voiceprint_url, saved->voiceprint_url);
    }
    if (next->voiceprint_url[0] && !next->voice[0]) strcpy(next->voice, QR_VOICEPRINT_VOICE);
    const char *err = validate_fields(next);
    if (err) return err;
    /* Restrict new choices without invalidating previously stored voice IDs.
     * An old voice is only portable within its original model. */
    bool retained = !strcmp(next->voice, saved->voice) && !strcmp(next->model, saved->model);
    if (!strcmp(next->voice, "Cici") && !omni38(next->model)) {
        return "Cici requires Qwen 3.8";
    }
    if (next->voiceprint_url[0]) {
        if (!retained && strcmp(next->voice, QR_VOICEPRINT_VOICE) &&
            strcmp(next->voice, "longwan_v3.1") && strcmp(next->voice, "longanlingxi_v3.1")) {
            return "Choose a Qwen Audio 3.1 voice preset";
        }
    } else if (!retained && strcmp(next->voice, "Momo") && strcmp(next->voice, "Tina") &&
               strcmp(next->voice, "Cici")) {
        return "Choose Momo, Tina or Cici (Qwen 3.8 only)";
    }
    /* Keep legacy records readable and allow disabling an incomplete setup. */
    if (next->enabled && qr_config_needs_workspace(next)) {
        return "Use the workspace-specific MaaS WSS endpoint for Qwen 3.8";
    }
    size_t len = base_len + sizeof(QR_QUERY) - 1 + strlen(next->model);
    if (len >= sizeof(next->ws_url)) {
        return "Endpoint too long";
    }
    if (clear_key && next->api_key[0]) {
        return "Cannot set and clear the key together";
    }
    if (!next->api_key[0] && !clear_key && saved->api_key[0]) {
        if (changed) {
            return "Re-enter or clear the API key when changing endpoints";
        }
        strcpy(next->api_key, saved->api_key);
    }
    /* Zero unused bytes as well, including remnants of a previously longer value. */
    memset(next->ws_url + base_len, 0, sizeof(next->ws_url) - base_len);
    strcpy(next->ws_url + base_len, QR_QUERY);
    strcpy(next->ws_url + base_len + sizeof(QR_QUERY) - 1, next->model);
    size_t key_len = strlen(next->api_key);
    memset(next->api_key + key_len, 0, sizeof(next->api_key) - key_len);
    size_t url_len = strlen(next->voiceprint_url);
    memset(next->voiceprint_url + url_len, 0, sizeof(next->voiceprint_url) - url_len);
    return NULL;
}

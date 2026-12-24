/* SPDX-License-Identifier: Apache-2.0 */
#include "qr_config.h"
#include "qr_voice.h"

#include <stddef.h>
#include <string.h>
#include <strings.h>

#define QR_PATH "/api-ws/v1/realtime"
#define QR_QUERY "?model="
#define QR_BEIJING_SUFFIX ".cn-beijing.maas.aliyuncs.com"

void qr_config_defaults(qr_config_t *out)
{
    memset(out, 0, sizeof(*out));
    strcpy(out->ws_url, QR_DEFAULT_WS_URL);
    strcpy(out->model, QR_DEFAULT_MODEL);
    strcpy(out->voice, QR_DEFAULT_VOICE);
    strcpy(out->vad_mode, "semantic_vad");
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    out->idle_seconds = 15;
#endif
}

const char *qr_config_masked_key(const qr_config_t *cfg)
{
    return cfg && cfg->api_key[0] ? "sk-****" : "";
}

static bool alphanumeric(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

#if defined(S31_WAVE4) && S31_WAVE4 == 1
/* Trim Unicode spaces, but reject control characters even at the edges.
 * Validate UTF-8 here too: a persisted city does not pass through JSON. */
bool qr_city_normalize(const char *src, char out[64])
{
    if (!src || !out) return false;
    const unsigned char *p = (const unsigned char *)src;
    const unsigned char *start = NULL, *end = NULL;
    while (*p) {
        const unsigned char *current = p;
        unsigned cp = *p++;
        if (cp >= 0x80) {
            if (cp < 0xc2 || cp > 0xf4) return false;
            unsigned tails = cp < 0xe0 ? 1 : cp < 0xf0 ? 2 : 3;
            cp &= 0x7f >> (tails + 1);
            for (unsigned i = 0; i < tails; ++i) {
                if ((*p & 0xc0) != 0x80) return false;
                cp = (cp << 6) | (*p++ & 0x3f);
            }
            if ((tails == 2 && cp < 0x800) || (tails == 3 && cp < 0x10000) ||
                (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return false;
        }
        if (cp < 0x20 || (cp >= 0x7f && cp <= 0x9f) || cp == 0x2028 || cp == 0x2029 ||
            (cp < 128 && strchr(":/?#[]@!$&*+;=%\\\"<>", (int)cp))) return false;
        if (cp == ' ' || cp == 0xa0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200a) ||
            cp == 0x202f || cp == 0x205f || cp == 0x3000 || cp == 0xfeff) continue;
        if (!start) start = current;
        end = p;
        if (end - start >= 64) return false;
    }
    size_t n = start ? (size_t)(end - start) : 0;
    if (n) memmove(out, start, n);
    memset(out + n, 0, 64 - n);
    return true;
}

bool qr_custom_voice_valid(const char *value)
{
    if (!value) return false;
    if (!value[0]) return true;
    if (!((value[0] >= 'A' && value[0] <= 'Z') || (value[0] >= 'a' && value[0] <= 'z'))) return false;
    for (size_t i = 1; i < sizeof(((qr_config_t *)0)->custom_voice); ++i) {
        char c = value[i];
        if (!c) return i >= 8 && alphanumeric(value[i - 1]);
        if (!alphanumeric(c) && c != '-' && c != '_') return false;
    }
    return false;
}
#endif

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
    return !strncmp(model, QR_DEFAULT_MODEL, sizeof(QR_DEFAULT_MODEL));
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
    return equal_part(dot, end, QR_BEIJING_SUFFIX) ||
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

bool qr_config_needs_workspace(const qr_config_t *cfg)
{
    /* Only a Beijing business endpoint may be used for live sessions. Old
     * generic and overseas addresses remain readable for safe reconfiguration. */
    if (!cfg || !endpoint_end(cfg)) return true;
    const char *host = cfg->ws_url + sizeof("wss://") - 1;
    const char *dot = strchr(host, '.');
    if (!dot || !equal_part(dot, strchr(host, '/'), QR_BEIJING_SUFFIX)) return true;
    static const char *const placeholders[] = {
        "workspaceid", "workspace-id", "your-workspace-id", "yourworkspaceid",
        "workspace", "trial", "example", "ws-example", "your-workspaceid",
        "your-workspace", "workspace-id-here", "ws-trial",
    };
    size_t len = (size_t)(dot - host);
    for (size_t i = 0; i < sizeof(placeholders) / sizeof(*placeholders); ++i) {
        if (strlen(placeholders[i]) == len && !strncasecmp(host, placeholders[i], len)) return true;
    }
    return false;
}

static bool reserved_empty(const qr_config_t *cfg)
{
    for (size_t i = 0; i < sizeof(cfg->reserved); ++i) {
        if (cfg->reserved[i]) return false;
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
    if (!valid_token(cfg->vad_mode, sizeof(cfg->vad_mode))) {
        return "Invalid VAD mode";
    }
    return NULL;
}

static const char *validate_current(const qr_config_t *cfg)
{
    const char *err = validate_fields(cfg);
    if (err) return err;
    if (!omni38(cfg->model)) return "Unsupported realtime model";
    if (qr_voice_id(cfg->voice) == QR_VOICE_COUNT) return "Choose Momo, Tina or Cici";
    if (strcmp(cfg->vad_mode, "semantic_vad") && strcmp(cfg->vad_mode, "server_vad")) {
        return "Invalid VAD mode";
    }
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    char city[64];
    if (!memchr(cfg->default_city, '\0', sizeof(cfg->default_city)) ||
        !qr_city_normalize(cfg->default_city, city) ||
        memcmp(city, cfg->default_city, sizeof(city))) return "Invalid default city";
    if (!qr_custom_voice_valid(cfg->custom_voice)) return "Invalid custom voice ID";
    if (cfg->idle_seconds != 10 && cfg->idle_seconds != 15 && cfg->idle_seconds != 30) {
        return "Invalid idle seconds";
    }
#endif
    if (!reserved_empty(cfg)) return "Invalid reserved settings";
    return NULL;
}

static bool query_matches(const qr_config_t *cfg)
{
    const char *end = endpoint_end(cfg);
    return end && *end && !strcmp(end + sizeof(QR_QUERY) - 1, cfg->model);
}

bool qr_config_valid(const qr_config_t *cfg)
{
    return !validate_current(cfg) && query_matches(cfg);
}

static void set_model_query(qr_config_t *cfg, size_t base_len)
{
    memset(cfg->ws_url + base_len, 0, sizeof(cfg->ws_url) - base_len);
    strcpy(cfg->ws_url + base_len, QR_QUERY QR_DEFAULT_MODEL);
}

bool qr_config_decode_saved(qr_config_t *cfg)
{
    /* Validate the original address and model pair before normalizing it.
     * Never change the host associated with an existing key. */
    if (validate_fields(cfg) || !query_matches(cfg)) return false;
    size_t base_len = (size_t)(strchr(cfg->ws_url, '?') - cfg->ws_url);
    if (sizeof(QR_QUERY QR_DEFAULT_MODEL) > sizeof(cfg->ws_url) - base_len) return false;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    bool retired = !reserved_empty(cfg);
    if (!cfg->idle_seconds) {
        /* Before the idle setting existed, all 1024 tail bytes were reserved.
         * Never interpret private record bytes as voice or location data. */
        for (size_t i = 0; i < sizeof(cfg->default_city); ++i) {
            if (cfg->default_city[i]) retired = true;
        }
        for (size_t i = 0; i < sizeof(cfg->custom_voice); ++i) {
            if (cfg->custom_voice[i]) retired = true;
        }
    }
    if (!cfg->idle_seconds || retired) cfg->idle_seconds = 15;
    if (retired) {
#else
    if (!reserved_empty(cfg)) {
#endif
        /* A retired private mode must never silently start an ordinary session. */
        cfg->enabled = false;
        memset(cfg->reserved, 0, sizeof(cfg->reserved));
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        memset(cfg->default_city, 0, sizeof(cfg->default_city));
        memset(cfg->custom_voice, 0, sizeof(cfg->custom_voice));
#endif
        strcpy(cfg->vad_mode, "semantic_vad");
    }
    if (qr_voice_id(cfg->voice) == QR_VOICE_COUNT) strcpy(cfg->voice, QR_DEFAULT_VOICE);
    strcpy(cfg->model, QR_DEFAULT_MODEL);
    set_model_query(cfg, base_len);
    return !validate_current(cfg);
}

const char *qr_config_prepare(qr_config_t *next, const qr_config_t *saved, bool clear_key)
{
    if (!next || !qr_config_valid(saved) || saved == next) {
        return "Invalid previous configuration";
    }
    const char *end = endpoint_end(next);
    if (!end) {
        return "Use the Beijing workspace WSS endpoint with /api-ws/v1/realtime";
    }
    size_t base_len = (size_t)(end - next->ws_url);
    bool changed = strncmp(saved->ws_url, next->ws_url, base_len) || saved->ws_url[base_len] != '?';
    const char *err = validate_current(next);
    if (err) return err;
    if (*end && strcmp(end, QR_QUERY QR_DEFAULT_MODEL)) return "Unexpected endpoint model";
    /* Keep legacy records readable and allow disabling an incomplete setup. */
    if (qr_config_needs_workspace(next)) {
        bool default_template = equal_part(next->ws_url, end, "wss://dashscope.aliyuncs.com" QR_PATH);
        if (next->enabled || (changed && !default_template)) {
            return "Use the Beijing workspace-specific MaaS WSS endpoint for Qwen 3.8";
        }
    }
    if (sizeof(QR_QUERY QR_DEFAULT_MODEL) > sizeof(next->ws_url) - base_len) {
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
    set_model_query(next, base_len);
    size_t key_len = strlen(next->api_key);
    memset(next->api_key + key_len, 0, sizeof(next->api_key) - key_len);
    return NULL;
}

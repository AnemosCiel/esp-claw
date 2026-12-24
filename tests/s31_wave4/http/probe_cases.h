// SPDX-License-Identifier: Apache-2.0
// Exercise the real probe and handler with a scripted TCP/IP and TLS peer.
#define QR_PROBE_HOST 1
#define IPADDR_STRLEN_MAX 16
enum { ERR_OK, ERR_INPROGRESS, ESP_TLS_ERR_SSL_WANT_READ = -7, ESP_TLS_ERR_SSL_WANT_WRITE = -8 };
typedef int ip_addr_t, err_t, esp_tls_t;
typedef struct {
    int crt_bundle_attach;
    const char *common_name;
    bool non_block;
    int timeout_ms;
} esp_tls_cfg_t;
enum { esp_crt_bundle_attach = 1 };
static esp_tls_t socket_peer;
static const char *packet;
static int64_t now;
static int opens, closes, connects, sent;
static bool dns_fail, late, tls_fail, connecting, stall, takeover, partial;
static void (*pending)(void *);
static void *pending_arg;
static char wire[1024];

#define HOST "ws-test.cn-beijing.maas.aliyuncs.com"
#define ENDPOINT "wss://" HOST "/api-ws/v1/realtime?model=" QR_DEFAULT_MODEL
static int64_t esp_timer_get_time(void) { return now; }
static void vTaskDelay(int ticks) { now += ticks * 10000; }
static int tcpip_try_callback(void (*fn)(void *), void *arg)
{
    if (late) { pending = fn; pending_arg = arg; }
    else fn(arg);
    return ERR_OK;
}
static int dns_gethostbyname(const char *host, ip_addr_t *addr,
                             void (*done)(const char *, const ip_addr_t *, void *), void *arg)
{
    assert(!strcmp(host, HOST));
    *addr = 1;
    done(host, dns_fail ? NULL : addr, arg);
    return ERR_INPROGRESS;
}
static void ipaddr_ntoa_r(const ip_addr_t *addr, char *dst, int len)
{
    assert(*addr && len > 10);
    strcpy(dst, "127.0.0.1");
}
static void esp_fill_random(unsigned char *dst, size_t n) { memset(dst, 42, n); }
static int esp_crypto_sha1(const unsigned char *input, size_t n, unsigned char *output)
{
    assert(n == 60 && input[0] == 'k');
    memset(output, 42, 20);
    return 0;
}
static int esp_crypto_base64_encode(unsigned char *dst, size_t cap, size_t *n,
                                    const unsigned char *src, size_t len)
{
    *n = len == 16 ? 24 : 28;
    assert(*src == 42 && cap > *n);
    memset(dst, len == 16 ? 'k' : 'a', *n);
    dst[*n] = 0;
    return 0;
}
static esp_tls_t *esp_tls_init(void) { ++opens; sent = 0; return &socket_peer; }
static void esp_tls_conn_destroy(esp_tls_t *s) { assert(s == &socket_peer); ++closes; }
static int esp_tls_conn_new_async(const char *addr, size_t len, int port,
                                  const esp_tls_cfg_t *cfg, esp_tls_t *s)
{
    assert(len == strlen(addr) && !strcmp(addr,"127.0.0.1") && port == 443 && s == &socket_peer);
    assert(cfg->non_block && cfg->timeout_ms > 0 && cfg->timeout_ms <= 6000);
    assert(cfg->crt_bundle_attach && !strcmp(cfg->common_name, HOST));
    ++connects;
    return tls_fail ? -1 : connecting ? 0 : 1;
}
static int esp_tls_conn_write(esp_tls_t *s, const char *data, size_t n)
{
    assert(s == &socket_peer && sent + n < sizeof(wire));
    if (partial && n > 7) n = 7;
    memcpy(wire + sent, data, n);
    sent += (int)n;
    wire[sent] = 0;
    return (int)n;
}
static int esp_tls_conn_read(esp_tls_t *s, char *data, size_t n)
{
    assert(s == &socket_peer);
    if (takeover) {
        qr_probe_voice_active(true);
        qr_probe_voice_active(false);
        return ESP_TLS_ERR_SSL_WANT_READ;
    }
    if (stall) return ESP_TLS_ERR_SSL_WANT_READ;
    if (n > strlen(packet)) n = strlen(packet);
    if (partial && n > 1) n = 1;
    memcpy(data, packet, n);
    packet += n;
    return (int)n;
}

#include "../../../application/edge_agent/components/qwen_realtime/net/qr_probe.c"

#define FORM "{\"enabled\":true,\"clear_api_key\":false,\"api_key\":\"\",\"ws_url\":\"" ENDPOINT \
             "\",\"voice\":\"Momo\",\"model\":\"" QR_DEFAULT_MODEL "\",\"vad_mode\":\"semantic_vad\""
#define IDLE(v) FORM ",\"idle_seconds\":" v "}"
static void test_settings(void)
{
    qr_config_defaults(&saved);
    CHECK(sizeof(saved) == 2041 && saved.idle_seconds == 15);
    saved.idle_seconds = 0;
    CHECK(!qr_config_valid(&saved) && qr_config_decode_saved(&saved) && saved.idle_seconds == 15);
    saved.idle_seconds = 11;
    CHECK(!qr_config_decode_saved(&saved));
    saved.idle_seconds = 15;
    saved.enabled = true;
    strcpy(saved.ws_url, ENDPOINT);
    strcpy(saved.api_key, "fake-token");
    CHECK(request(0, "") == 200 && strstr(response, "\"idle_seconds\":15") &&
          strstr(response, "\"running_voice\":\"Momo\"") && !strstr(response, "fake-token"));
    CHECK(request(1, IDLE("10")) == 200 && saved.idle_seconds == 10 && strstr(response, "\"wake_pending\":true"));
    CHECK(request(1, FORM "}") == 200 && saved.idle_seconds == 10);
    CHECK(request(1, IDLE("15")) == 200 && saved.idle_seconds == 15 && strstr(response, "\"wake_pending\":false"));
    CHECK(request(1, IDLE("30")) == 200 && saved.idle_seconds == 30);
    const char *bad[] = {IDLE("11"), IDLE("0"), IDLE("-1"), IDLE("30.0"), IDLE("1e1"), IDLE("256"),
                         IDLE("\"10\""), IDLE("true"), IDLE("null"), IDLE("10,\"idle_seconds\":15")};
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); ++i) CHECK(request(1, bad[i]) == 400);
    CHECK(writes == 4 && saved.idle_seconds == 30);
}

#define CITY(value) FORM ",\"default_city\":\"" value "\"}"
static void test_city(void)
{
    qr_config_t decoded;
    char city[64];
    active_id[0] = 0;
    voice = "speaking";
    CHECK(request(1, CITY("　 杭州  ")) == 200 && !strcmp(saved.default_city, "杭州") &&
          strstr(response, "\"running_default_city\":\"\"") && strstr(response, "\"wake_pending\":true"));
    CHECK(request(1, FORM "}") == 200 && !strcmp(saved.default_city, "杭州"));
    CHECK(request(0, "") == 200 && strstr(response, "\"default_city\":\"杭州\""));
    CHECK(request(1, CITY("São Paulo")) == 200 && !strcmp(saved.default_city, "São Paulo"));
    CHECK(qr_city_normalize(" Xi'an ", city) && !strcmp(city, "Xi'an"));
    CHECK(qr_city_normalize(" St. Louis ", city) && !strcmp(city, "St. Louis"));
    char limit[65], body[512];
    memset(limit, 'x', 60);
    strcpy(limit + 60, "市");
    snprintf(body, sizeof(body), CITY("%s"), limit);
    CHECK(request(1, body) == 200 && !strcmp(saved.default_city, limit));
    CHECK(qr_config_load(&decoded) == ESP_OK && !strcmp(decoded.default_city, limit));
    strcat(limit, "X");
    snprintf(body, sizeof(body), CITY("%s"), limit);
    const unsigned before = writes;
    const char *bad[] = {
        body, CITY("a\\n"), CITY("\\tb"), CITY("x\\u0000y"), CITY("x\\u009fy"), CITY("x\\u2028y"),
        CITY("https://example.org"), CITY("a?b"), CITY("a&b"), CITY("a#b"), CITY("a%20"), CITY("a\\\\b"),
        FORM ",\"default_city\":null}", FORM ",\"default_city\":true}",
        FORM ",\"default_city\":\"A\",\"default_\\u0063ity\":\"B\"}"
    };
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); ++i) CHECK(request(1, bad[i]) == 400);
    CHECK(writes == before && !memcmp(&saved, &decoded, sizeof(saved)));
    CHECK(!qr_city_normalize("\xc0\x80", city) && !qr_city_normalize("\xe0\x80\x80", city) &&
          !qr_city_normalize("\xed\xa0\x80", city) && !qr_city_normalize("\xf4\x90\x80\x80", city) &&
          !qr_city_normalize("\xe5\xad", city));
    memset(saved.default_city, 'x', sizeof(saved.default_city));
    CHECK(qr_config_load(&decoded) == ESP_ERR_INVALID_RESPONSE && !decoded.enabled);
    saved.default_city[63] = 0;
    CHECK(request(1, CITY("")) == 200 && !memcmp(saved.default_city, (char[64]){0}, 64));
    CHECK(request(0, "") == 200 && strstr(response, "\"default_city\":\"\""));
    voice = "standby";
}

#define CUSTOM(id) FORM ",\"custom_voice\":\"" id "\"}"
static void test_custom_voice(void)
{
    qr_config_t decoded;
    memset((unsigned char *)&saved + 1017, 0, 1024); /* pre-Sprint-A V2 */
    CHECK(qr_config_load(&decoded) == ESP_OK && decoded.enabled && decoded.idle_seconds == 15 &&
          sizeof(decoded) == 2041 && !decoded.default_city[0] &&
          !decoded.custom_voice[0] && !strcmp(qr_effective_voice(&decoded), "Momo") && writes == 4);
    strcpy(saved.custom_voice, "Old-Mode");
    CHECK(qr_config_load(&decoded) == ESP_OK && !decoded.enabled && qr_config_valid(&decoded) &&
          !memcmp(decoded.custom_voice, (char[257]){0}, sizeof(decoded.custom_voice)));
    saved.reserved[0] = 1;
    saved.idle_seconds = 30;
    CHECK(qr_config_load(&decoded) == ESP_OK && !decoded.enabled && qr_config_valid(&decoded) &&
          !memcmp(decoded.custom_voice, (char[257]){0}, sizeof(decoded.custom_voice)) &&
          decoded.idle_seconds == 15 && writes == 4);
    saved.reserved[0] = 0;
    memset(saved.custom_voice, 0, sizeof(saved.custom_voice));
    saved.idle_seconds = 15;
    voice = "speaking";
    CHECK(request(1, CUSTOM("A1-b_cD9")) == 200 && !strcmp(saved.custom_voice, "A1-b_cD9") &&
          strstr(response, "\"running_custom_voice\":\"\"") && strstr(response, "\"wake_pending\":true"));
    CHECK(request(1, FORM "}") == 200 && !strcmp(saved.custom_voice, "A1-b_cD9"));
    CHECK(request(0, "") == 200 && strstr(response, "\"custom_voice\":\"A1-b_cD9\"") &&
          strstr(response, "\"voice\":\"Momo\"") && !strstr(response, "fake-token"));
    strcpy(active_id, saved.custom_voice);
    CHECK(request(1, CUSTOM("a1-b_cD9")) == 200 && strstr(response, "\"wake_pending\":true") &&
          strstr(response, "\"running_custom_voice\":\"A1-b_cD9\""));
    char id[258], body[1024];
    memset(id, 'x', 256);
    id[256] = 0;
    snprintf(body, sizeof(body), CUSTOM("%s"), id);
    CHECK(request(1, body) == 200 && !strcmp(saved.custom_voice, id) && strstr(response, id));
    CHECK(qr_config_load(&decoded) == ESP_OK && !strcmp(qr_effective_voice(&decoded), id));
    unsigned before = writes;
    id[256] = 'x';
    id[257] = 0;
    snprintf(body, sizeof(body), CUSTOM("%s"), id);
    const char *bad[] = {
        body, CUSTOM("Abcd123"), CUSTOM("1abcdefg"), CUSTOM("-abcdefg"), CUSTOM("_abcdefg"),
        CUSTOM("Abcdefg-"), CUSTOM("Abcdefg_"), CUSTOM("Abcd efgh"), CUSTOM("Abcdefgh "),
        CUSTOM(" Abcdefgh"), CUSTOM("Abcd\\\"efgh"), CUSTOM("Abcd\\u4e2defgh"), CUSTOM("Abcd\\nefgh"),
        CUSTOM("Abcdefgh\\u0000x"), FORM ",\"custom_voice\":null}", FORM ",\"custom_voice\":true}",
        FORM ",\"custom_voice\":\"Abcdefgh\",\"custom_\\u0076oice\":\"\"}", FORM ",\"Custom_voice\":\"\"}"
    };
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); ++i) CHECK(request(1, bad[i]) == 400);
    CHECK(writes == before && !memcmp(&decoded, &saved, sizeof(saved)));
    strcpy(decoded.voice, "Clone-01");
    CHECK(!qr_config_valid(&decoded));
    memset(saved.custom_voice, 'A', sizeof(saved.custom_voice));
    CHECK(qr_config_load(&decoded) == ESP_ERR_INVALID_RESPONSE && !decoded.enabled);
    CHECK(qr_config_save(&saved) == ESP_ERR_INVALID_ARG && writes == before);
    saved.custom_voice[256] = 0;
    CHECK(request(1, CUSTOM("")) == 200 && strstr(response, "\"wake_pending\":true") &&
          !memcmp(saved.custom_voice, (char[257]){0}, sizeof(saved.custom_voice)));

    unsigned prior_reads = reads;
    ctx.services.get_wifi_status = wifi_status;
    httpd_req_t req = {.method=HTTP_GET, .handle=&tls};
    CHECK(status_handler(&req) == ESP_OK && strstr(response, "\"qwen_voice\":\"Momo\"") &&
          strstr(response, "\"qwen_custom_voice\":\"A1-b_cD9\""));
    ctx.storage_readonly = true;
    CHECK(status_handler(&req) == ESP_OK && !strstr(response, "qwen_custom_voice"));
    ctx.storage_readonly = false;
    req.handle = &plain;
    CHECK(status_handler(&req) == ESP_OK && !strstr(response, "qwen_voice") && !strstr(response, "A1-b_cD9"));
    CHECK(reads == prior_reads);
    voice = "standby";
}

#define SWITCH "HTTP/1.1 101 Switching Protocols\r\nConnection: keep-alive, Upgrade\r\nUpgrade: websocket\r\n" \
               "Sec-WebSocket-Accept: aaaaaaaaaaaaaaaaaaaaaaaaaaaa\r\n\r\n"
#define OK SWITCH "\x81\x1a" "{\"type\":\"session.created\"}"
#define EXPECT(body,reason) CHECK(request(POST_PROBE, body) == 200 && !strcmp(response, "{\"result\":\"" reason "\"}"))
static void test_probe(void)
{
    EXPECT("{\"ws_url\":\"https://example.org\",\"api_key\":\"fake\"}", "invalid");
    EXPECT("{\"ws_url\":\"wss://other.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime\",\"api_key\":\"\"}", "invalid");
    EXPECT("{\"ws_url\":\"" ENDPOINT "\",\"api_key\":\"a\\r\\nInjected\"}", "invalid");
    EXPECT("{\"api_key\":\"fake\"}", "invalid");
    EXPECT("{\"unknown\":1}", "invalid");
    qr_probe_voice_active(true);
    EXPECT("{}", "busy");
    qr_probe_voice_active(false);
    CHECK(!opens);
    packet = OK;
    EXPECT("{}", "ok");
    CHECK(strstr(wire, "Authorization: Bearer fake-token\r\n") && strstr(wire, "Host: " HOST "\r\n"));
    partial = true;
    packet = SWITCH "\x01\x08" "{\"type\":" "\x80\x12" "\"session.created\"}";
    EXPECT("{\"ws_url\":\"" ENDPOINT "\",\"api_key\":\"temp-key\"}", "ok");
    CHECK(strstr(wire, "Authorization: Bearer temp-key\r\n") && !strcmp(saved.api_key, "fake-token"));
    partial = false;
    dns_fail = true;
    EXPECT("{}", "dns");
    dns_fail = false;
    tls_fail = true;
    EXPECT("{}", "tls");
    tls_fail = false;
    connecting = true;
    now = 0;
    EXPECT("{}", "network");
    CHECK(!sent && now > 0 && now <= 6000000);
    connecting = false;
    int before = connects;
    packet = "HTTP/1.1 302 Found\r\nLocation: https://example.org/fake-token\r\n\r\n";
    EXPECT("{}", "network");
    CHECK(connects == before + 1);
    packet = "HTTP/1.1 401 Unauthorized\r\n\r\nfake-token";
    EXPECT("{}", "auth");
    packet = "HTTP/1.1 429 Too Many Requests\r\n\r\n";
    EXPECT("{}", "quota");
    packet = "HTTP/1.1 101 Switching Protocols\r\nSec-WebSocket-Accept: invalid\r\n\r\n";
    EXPECT("{}", "network");
    packet = SWITCH "\x81\x81";
    EXPECT("{}", "network");
    packet = SWITCH "\x81\x0c" "{\"type\":\"x\"}";
    EXPECT("{}", "network");
    char remote[512];
    const char *auth = "{\"type\":\"error\",\"error\":{\"code\":\"InvalidApiKey\",\"message\":\"fake-token\"}}";
    const char *quota = "{\"type\":\"error\",\"error\":{\"code\":\"QuotaExceeded\",\"message\":\"fake-token\"}}";
    snprintf(remote, sizeof(remote), SWITCH "\x81%c%s", (int)strlen(auth), auth);
    packet = remote;
    EXPECT("{}", "auth");
    snprintf(remote, sizeof(remote), SWITCH "\x81%c%s", (int)strlen(quota), quota);
    packet = remote;
    EXPECT("{}", "quota");
    takeover = true;
    EXPECT("{}", "busy");
    takeover = false;
    stall = true;
    now = 0;
    EXPECT("{}", "network");
    CHECK(now > 0 && now <= 6000000);
    stall = false;
    late = true;
    now = 0;
    EXPECT("{}", "network");
    CHECK(now > 0 && now <= 6000000 && pending && pending_arg);
    pending(pending_arg);
    late = false;
    CHECK(opens == closes && writes == 4);
}

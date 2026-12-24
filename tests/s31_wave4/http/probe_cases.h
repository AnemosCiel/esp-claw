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

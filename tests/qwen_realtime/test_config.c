/* SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qr_config.h"

static unsigned checks;
#define CHECK(condition) do { \
        ++checks; \
        if (!(condition)) { \
            fprintf(stderr, "FAIL %s:%d (%s)\n", __FILE__, __LINE__, #condition); \
            exit(1); \
        } \
    } while (0)

#define WORKSPACE "wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime"
#define GLOBAL_WS "wss://ws-test.ap-southeast-1.maas.aliyuncs.com/api-ws/v1/realtime"

static void test_defaults_and_url(void)
{
    qr_config_t saved, next;
    qr_config_defaults(&saved);
    CHECK(qr_config_valid(&saved));
    CHECK(!saved.enabled && saved.api_key[0] == 0);
    CHECK(!strcmp(qr_config_masked_key(&saved), ""));
    CHECK(!strcmp(saved.voice, "Momo"));
    CHECK(!strcmp(saved.vad_mode, "semantic_vad"));
    CHECK(!strcmp(saved.model, "qwen3.8-omni-flash-realtime"));
    CHECK(!strcmp(saved.ws_url, "wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3.8-omni-flash-realtime"));
    CHECK(qr_config_needs_workspace(&saved));
    next = saved;
    next.enabled = true;
    CHECK(qr_config_prepare(&next, &saved, false, false));
    strcpy(next.api_key, "unit-test-placeholder");
    CHECK(qr_config_prepare(&next, &saved, false, false));
    strcpy(next.ws_url, "wss://dashscope-intl.aliyuncs.com/api-ws/v1/realtime");
    CHECK(qr_config_prepare(&next, &saved, false, false));
    CHECK(qr_config_needs_workspace(&next));
    strcpy(next.ws_url, WORKSPACE);
    CHECK(!qr_config_prepare(&next, &saved, false, false));
    CHECK(!strcmp(next.ws_url, WORKSPACE "?model=qwen3.8-omni-flash-realtime"));
    CHECK(qr_config_valid(&next) && !qr_config_needs_workspace(&next));
    strcpy(next.ws_url, GLOBAL_WS);
    strcpy(next.vad_mode, "semantic_vad");
    CHECK(!qr_config_prepare(&next, &saved, false, false));
    CHECK(!strcmp(next.ws_url, GLOBAL_WS "?model=qwen3.8-omni-flash-realtime"));
    strcpy(next.ws_url, GLOBAL_WS "?model=stale");
    strcpy(next.model, "qwen3.5-omni-flash-realtime");
    strcpy(next.vad_mode, "server_vad");
    CHECK(!qr_config_valid(&next));
    CHECK(!qr_config_prepare(&next, &saved, false, false));
    CHECK(!strcmp(next.ws_url, GLOBAL_WS "?model=qwen3.5-omni-flash-realtime"));
    CHECK(qr_config_valid(&next));
    CHECK(!qr_config_needs_workspace(&next));
    strcpy(next.ws_url, QR_DEFAULT_WS_URL);
    CHECK(!qr_config_prepare(&next, &saved, false, false));
    CHECK(!qr_config_needs_workspace(&next));
}

static void test_voice_choices(void)
{
    qr_config_t saved, next;
    qr_config_defaults(&saved);
    const char *voices[] = {"Momo", "Tina", "Cici"};
    for (size_t i = 0; i < sizeof(voices) / sizeof(*voices); ++i) {
        next = saved;
        next.enabled = true;
        strcpy(next.ws_url, WORKSPACE);
        strcpy(next.voice, voices[i]);
        CHECK(!qr_config_prepare(&next, &saved, false, false));
        CHECK(!strcmp(next.voice, voices[i]) && !strcmp(next.vad_mode, "semantic_vad"));
        strcpy(next.vad_mode, "server_vad");
        CHECK(!qr_config_prepare(&next, &saved, false, false));
        strcpy(next.model, "qwen3.5-omni-flash-realtime");
        CHECK(!!qr_config_prepare(&next, &saved, false, false) == !strcmp(voices[i], "Cici"));
    }
    const char *rejected[] = {"Serena", "custom", "momo", "CiCi", "tina", QR_VOICEPRINT_VOICE};
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); ++i) {
        next = saved;
        strcpy(next.voice, rejected[i]);
        CHECK(qr_config_prepare(&next, &saved, false, false));
    }
    // A pre-existing old voice can be retained, but cannot be copied to another model.
    strcpy(saved.voice, "Serena");
    CHECK(qr_config_valid(&saved));
    next = saved;
    strcpy(next.vad_mode, "server_vad");
    CHECK(!qr_config_prepare(&next, &saved, false, false));
    CHECK(!strcmp(next.voice, "Serena") && !strcmp(next.vad_mode, "server_vad"));
    strcpy(next.model, "qwen3.5-omni-flash-realtime");
    CHECK(qr_config_prepare(&next, &saved, false, false));
    strcpy(next.voice, "Tina");
    CHECK(!qr_config_prepare(&next, &saved, false, false));
}

static void test_secret(void)
{
    qr_config_t saved, next;
    qr_config_defaults(&saved);
    strcpy(saved.api_key, "unit-test-placeholder");
    CHECK(!strcmp(qr_config_masked_key(&saved), "sk-****"));
    qr_config_defaults(&next);
    strcpy(next.model, "alternate");
    CHECK(!qr_config_prepare(&next, &saved, false, false));
    CHECK(!strcmp(next.api_key, saved.api_key));
    next.api_key[0] = 0;
    strcpy(next.ws_url, WORKSPACE);
    CHECK(qr_config_prepare(&next, &saved, false, false));
    CHECK(!next.api_key[0]);
    CHECK(!qr_config_prepare(&next, &saved, true, false));
    for (size_t i = 0; i < sizeof(next.api_key); ++i) {
        if (next.api_key[i]) {
            CHECK(false);
        }
    }
    strcpy(next.api_key, "replacement");
    CHECK(qr_config_prepare(&next, &saved, true, false));
    CHECK(!qr_config_prepare(&next, &saved, false, false));
    CHECK(!strcmp(next.api_key, "replacement"));
    saved = next;
    next.api_key[0] = 0;
    strcpy(next.ws_url, GLOBAL_WS);
    CHECK(qr_config_prepare(&next, &saved, false, false));
    strcpy(next.ws_url, "wss://ws-other.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime");
    CHECK(qr_config_prepare(&next, &saved, false, false));
    strcpy(next.api_key, qr_config_masked_key(&saved));
    CHECK(qr_config_prepare(&next, &saved, false, false));
    strcpy(next.api_key, "prefix\r\nheader");
    CHECK(qr_config_prepare(&next, &saved, false, false));
    memset(next.api_key, 'a', sizeof(next.api_key));
    CHECK(qr_config_prepare(&next, &saved, false, false));
    next.api_key[sizeof(next.api_key) - 1] = 0;
    CHECK(!qr_config_prepare(&next, &saved, false, false));
}

static void test_rejections(void)
{
    const char *bad[] = {
        "", "ws://dashscope.aliyuncs.com/api-ws/v1/realtime",
        "wss://example.org/api-ws/v1/realtime",
        "wss://dashscope.aliyuncs.com@host/api-ws/v1/realtime",
        "wss://dashscope.aliyuncs.com.evil/api-ws/v1/realtime",
        "wss://dashscope.aliyuncs.com:443/api-ws/v1/realtime",
        "wss://dashscope.aliyuncs.com/api-ws/v1/realtime/extra",
        "wss://.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime",
        "wss://ws-.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime",
        "wss://-ws.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime",
        "wss://a.b.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime",
        "wss://%00.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime",
        "wss://u@ws.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime",
        WORKSPACE "#foo", WORKSPACE "?model=", WORKSPACE "?model=a&model=b",
        WORKSPACE "?other=a", WORKSPACE "?model=a\r\n", WORKSPACE "?model=a#fragment",
    };
    qr_config_t saved, next;
    qr_config_defaults(&saved);
    next = saved;
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        strcpy(next.ws_url, bad[i]);
        CHECK(qr_config_prepare(&next, &saved, false, false));
        CHECK(!qr_config_valid(&next));
    }
    memset(next.ws_url, 'x', sizeof(next.ws_url));
    CHECK(qr_config_prepare(&next, &saved, false, false));
    next = saved;
    strcpy(next.vad_mode, "unknown");
    CHECK(qr_config_prepare(&next, &saved, false, false));
    next = saved;
    strcpy(next.model, "model&token=test");
    CHECK(qr_config_prepare(&next, &saved, false, false));
    next = saved;
    next.voice[0] = 0;
    CHECK(qr_config_prepare(&next, &saved, false, false));
    next = saved;
    memset(next.voice, 'a', sizeof(next.voice));
    CHECK(!qr_config_valid(&next));
    next = saved;
    memset(next.model, 'a', sizeof(next.model));
    CHECK(!qr_config_valid(&next));
    next = saved;
    memset(next.vad_mode, 'a', sizeof(next.vad_mode));
    CHECK(!qr_config_valid(&next));
    next = saved;
    *(unsigned char *)&next.enabled = 2;
    CHECK(!qr_config_valid(&next));
    CHECK(!qr_config_valid(NULL));
}

static void test_voiceprint(void)
{
    qr_config_t saved, next;
    qr_config_defaults(&saved);
    CHECK(!saved.voiceprint_url[0]);
    next = saved;
    strcpy(next.model, QR_VOICEPRINT_MODEL);
    CHECK(qr_config_prepare(&next, &saved, false, false));
    strcpy(next.vad_mode, QR_VOICEPRINT_VAD);
    CHECK(qr_config_prepare(&next, &saved, false, false));
    const char *bad[] = {
        "http://cdn.example.org/s.wav", "https://localhost/s.wav", "https://a.LOCAL/s.wav",
        "https://10.1.2.3/s.wav", "https://127.1/s.wav", "https://[::1]/s.wav",
        "https://169.254.169.254/s.wav", "https://a.lan/s.wav", "https://host.internal/s.wav",
        "https://.cdn.org/s.wav", "https://a..cn/s.wav", "https://cdn-.org/s.wav",
        "https://a.cn:xyz/s.wav", "https://u:p@a.cn/s.wav", "https://user@cdn.org/s.wav",
        "https://cdn.example.org", "https://cdn.example.org/", "https://cdn.example.org/?sig=x",
        "https://cdn.org/a b", "https://cdn.org/a\nb", "https://cdn.org/a\"b",
        "https://cdn.org/p\\dir", "https://cdn.org/a#frag", "https://cdn.org/a%", "https://cdn.org/%0D",
        "https://cdn.org/b%00", "https://cdn.org/a%xy", "https://cdn.org/b%7f",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        strcpy(next.voiceprint_url, bad[i]);
        CHECK(qr_config_prepare(&next, &saved, false, false));
    }
    memset(next.voiceprint_url, 'a', sizeof(next.voiceprint_url));
    CHECK(qr_config_prepare(&next, &saved, false, false));
    strcpy(next.voiceprint_url, "https://bucket.oss-cn-beijing.aliyuncs.com:443/a%20b.wav?sig=AB%2Fcd+EF%3D&expires=1");
    strcpy(next.voice, "custom");
    CHECK(qr_config_prepare(&next, &saved, false, false));
    strcpy(next.voice, "longwan_v3.1");
    CHECK(!qr_config_prepare(&next, &saved, false, false));
    strcpy(next.voice, "longanlingxi_v3.1");
    CHECK(!qr_config_prepare(&next, &saved, false, false));
    next.voice[0] = 0;
    CHECK(!qr_config_prepare(&next, &saved, false, false));
    CHECK(!strcmp(next.voice, "xuxiaoqiao_v3.1") && qr_config_valid(&next));
    memset(next.voice, 'v', 127);
    next.voice[127] = 0;
    CHECK(qr_config_valid(&next));
    saved = next;
    strcpy(next.vad_mode, "server_vad");
    CHECK(qr_config_prepare(&next, &saved, false, false));
    next = saved;
    strcpy(next.model, QR_DEFAULT_MODEL);
    CHECK(qr_config_prepare(&next, &saved, false, false));
    next = saved;
    CHECK(qr_config_prepare(&next, &saved, false, true));
    next.voiceprint_url[0] = 0;
    CHECK(qr_config_prepare(&next, &saved, false, true));
    strcpy(next.ws_url, WORKSPACE);
    CHECK(qr_config_prepare(&next, &saved, false, false));
    CHECK(!next.voiceprint_url[0]);
    strcpy(next.voiceprint_url, "https://cdn.example.org/new.wav");
    CHECK(!qr_config_prepare(&next, &saved, false, false));
    qr_config_defaults(&next);
    memset(next.voiceprint_url + 1, 'z', sizeof(next.voiceprint_url) - 1);
    CHECK(!qr_config_prepare(&next, &saved, false, true));
    CHECK(!memcmp(next.voiceprint_url, (char[1024]){0}, 1024));
}

int main(void)
{
    test_defaults_and_url();
    test_voice_choices();
    test_secret();
    test_rejections();
    test_voiceprint();
    printf("Qwen config: %u/%u checks PASS\n", checks, checks);
    return 0;
}

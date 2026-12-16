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
    CHECK(qr_config_prepare(&next, &saved, false));
    strcpy(next.api_key, "unit-test-placeholder");
    CHECK(qr_config_prepare(&next, &saved, false));
    strcpy(next.ws_url, "wss://dashscope-intl.aliyuncs.com/api-ws/v1/realtime");
    CHECK(qr_config_prepare(&next, &saved, false));
    CHECK(qr_config_needs_workspace(&next));
    strcpy(next.ws_url, WORKSPACE);
    CHECK(!qr_config_prepare(&next, &saved, false));
    CHECK(!strcmp(next.ws_url, WORKSPACE "?model=qwen3.8-omni-flash-realtime"));
    CHECK(qr_config_valid(&next) && !qr_config_needs_workspace(&next));
    strcpy(next.ws_url, GLOBAL_WS "?model=" QR_DEFAULT_MODEL);
    CHECK(qr_config_valid(&next) && qr_config_needs_workspace(&next));
    CHECK(qr_config_prepare(&next, &saved, false));
    qr_config_t overseas = next;
    next.enabled = false;
    CHECK(!qr_config_prepare(&next, &overseas, false));
    CHECK(!strcmp(next.ws_url, GLOBAL_WS "?model=" QR_DEFAULT_MODEL));
    next.enabled = true;
    strcpy(next.ws_url, WORKSPACE "?model=stale");
    CHECK(!qr_config_valid(&next) && qr_config_prepare(&next, &saved, false));
    const char *placeholders[] = {"WorkspaceId", "tRiAl", "EXAMPLE", "workspace-id", "ws-example", "your-workspace-id"};
    for (size_t i = 0; i < sizeof(placeholders) / sizeof(*placeholders); ++i) {
        snprintf(next.ws_url, sizeof(next.ws_url), "wss://%s.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime",
                 placeholders[i]);
        CHECK(qr_config_needs_workspace(&next) && qr_config_prepare(&next, &saved, false));
    }
    strcpy(next.ws_url, QR_DEFAULT_WS_URL);
    CHECK(qr_config_prepare(&next, &saved, false));
    CHECK(qr_config_needs_workspace(&next));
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
        CHECK(!qr_config_prepare(&next, &saved, false));
        CHECK(!strcmp(next.voice, voices[i]) && !strcmp(next.vad_mode, "semantic_vad"));
        strcpy(next.vad_mode, "server_vad");
        CHECK(!qr_config_prepare(&next, &saved, false));
        strcpy(next.model, "unsupported-model");
        CHECK(qr_config_prepare(&next, &saved, false));
    }
    const char *rejected[] = {"Serena", "custom", "momo", "CiCi", "tina"};
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); ++i) {
        next = saved;
        strcpy(next.voice, rejected[i]);
        CHECK(qr_config_prepare(&next, &saved, false));
    }
    strcpy(saved.voice, "Serena");
    CHECK(!qr_config_valid(&saved));
    CHECK(qr_config_decode_saved(&saved) && !strcmp(saved.voice, QR_DEFAULT_VOICE));
    CHECK(qr_config_valid(&saved));
}

static void test_secret(void)
{
    qr_config_t saved, next;
    qr_config_defaults(&saved);
    strcpy(saved.api_key, "unit-test-placeholder");
    CHECK(!strcmp(qr_config_masked_key(&saved), "sk-****"));
    qr_config_defaults(&next);
    strcpy(next.model, "alternate");
    CHECK(qr_config_prepare(&next, &saved, false));
    strcpy(next.model, QR_DEFAULT_MODEL);
    CHECK(!qr_config_prepare(&next, &saved, false));
    CHECK(!strcmp(next.api_key, saved.api_key));
    next.api_key[0] = 0;
    strcpy(next.ws_url, WORKSPACE);
    CHECK(qr_config_prepare(&next, &saved, false));
    CHECK(!next.api_key[0]);
    CHECK(!qr_config_prepare(&next, &saved, true));
    for (size_t i = 0; i < sizeof(next.api_key); ++i) {
        if (next.api_key[i]) {
            CHECK(false);
        }
    }
    strcpy(next.api_key, "replacement");
    CHECK(qr_config_prepare(&next, &saved, true));
    CHECK(!qr_config_prepare(&next, &saved, false));
    CHECK(!strcmp(next.api_key, "replacement"));
    saved = next;
    next.api_key[0] = 0;
    strcpy(next.ws_url, GLOBAL_WS);
    CHECK(qr_config_prepare(&next, &saved, false));
    strcpy(next.ws_url, "wss://ws-other.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime");
    CHECK(qr_config_prepare(&next, &saved, false));
    strcpy(next.api_key, qr_config_masked_key(&saved));
    CHECK(qr_config_prepare(&next, &saved, false));
    strcpy(next.api_key, "prefix\r\nheader");
    CHECK(qr_config_prepare(&next, &saved, false));
    memset(next.api_key, 'a', sizeof(next.api_key));
    CHECK(qr_config_prepare(&next, &saved, false));
    next.api_key[sizeof(next.api_key) - 1] = 0;
    CHECK(!qr_config_prepare(&next, &saved, false));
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
        CHECK(qr_config_prepare(&next, &saved, false));
        CHECK(!qr_config_valid(&next));
    }
    memset(next.ws_url, 'x', sizeof(next.ws_url));
    CHECK(qr_config_prepare(&next, &saved, false));
    next = saved;
    strcpy(next.vad_mode, "unknown");
    CHECK(qr_config_prepare(&next, &saved, false));
    next = saved;
    strcpy(next.model, "model&token=test");
    CHECK(qr_config_prepare(&next, &saved, false));
    next = saved;
    next.voice[0] = 0;
    CHECK(qr_config_prepare(&next, &saved, false));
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

static void test_reserved_settings(void)
{
    qr_config_t saved, next;
    qr_config_defaults(&saved);
    next = saved;
    next.enabled = true;
    strcpy(next.ws_url, WORKSPACE "?model=" QR_DEFAULT_MODEL);
    strcpy(next.api_key, "unit-test-placeholder");
    memset(next.reserved, 0xad, sizeof(next.reserved));
    CHECK(!qr_config_valid(&next));
    CHECK(qr_config_prepare(&next, &saved, false));
    strcpy(next.vad_mode, "retired-mode");
    CHECK(qr_config_decode_saved(&next));
    CHECK(!next.enabled && qr_config_valid(&next));
    CHECK(!strcmp(next.api_key, "unit-test-placeholder") && !strcmp(next.vad_mode, "semantic_vad"));
    CHECK(!memcmp(next.reserved, (unsigned char[1024]){0}, sizeof(next.reserved)));
    next.enabled = true;
    strcpy(next.vad_mode, "retired-mode");
    CHECK(!qr_config_decode_saved(&next));
    CHECK(qr_config_prepare(&next, &saved, false));
}

int main(void)
{
    test_defaults_and_url();
    test_voice_choices();
    test_secret();
    test_rejections();
    test_reserved_settings();
    printf("Qwen config: %u/%u checks PASS\n", checks, checks);
    return 0;
}

/* SPDX-License-Identifier: Apache-2.0 */
// Link the production boot service and endpoint policy with synchronous IDF adapters.
// Keep successful startup last. The service owns its configuration until reboot.
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "qr_net.h"
#include "qwen_realtime.h"

#ifdef NDEBUG
#error "Service integration tests require assertions"
#endif

#define CHECK(expr) do { ++checks; assert(expr); } while (0)

struct qr_audio {
    bool open;
    bool faulted;
};

static struct qr_audio audio;
static qr_config_t persisted;
static const qr_config_t *borrowed;
static esp_err_t load_result, audio_result, net_result;
static unsigned checks, loads, starts, stops, connections, health_queries;
static portMUX_TYPE *held;

void portENTER_CRITICAL(portMUX_TYPE *lock)
{
    assert(!held && !*lock);
    *lock = 1;
    held = lock;
}

void portEXIT_CRITICAL(portMUX_TYPE *lock)
{
    assert(held == lock && *lock);
    *lock = 0;
    held = NULL;
}

size_t test_strlcpy(char *dest, const char *src, size_t size)
{
    const size_t len = strlen(src);
    if (size) {
        const size_t n = len < size ? len : size - 1;
        memcpy(dest, src, n);
        dest[n] = '\0';
    }
    return len;
}

void test_log_info(const char *tag, const char *format, ...)
{
    char line[256];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    CHECK(tag && n >= 0 && (size_t)n < sizeof(line));
    CHECK(!strstr(line, persisted.api_key));
    CHECK(!persisted.voiceprint_url[0] || !strstr(line, persisted.voiceprint_url));
}

esp_err_t qr_config_load(qr_config_t *out)
{
    CHECK(!held && out);
    ++loads;
    *out = persisted;
    return load_result;
}

esp_err_t qr_audio_start(qr_audio_handle_t *out, const char *voice)
{
    CHECK(!held && out && !audio.open);
    CHECK(voice && !strcmp(voice, persisted.voice));
    ++starts;
    if (audio_result == ESP_OK) {
        audio.open = true;
        *out = &audio;
    }
    return audio_result;
}

void qr_audio_stop(qr_audio_handle_t handle)
{
    CHECK(!held && handle == &audio && audio.open);
    ++stops;
    audio.open = false;
}

bool qr_audio_faulted(qr_audio_handle_t handle)
{
    CHECK(!held && handle == &audio && audio.open);
    ++health_queries;
    return audio.faulted;
}

esp_err_t qr_net_start(const qr_config_t *cfg, qr_audio_handle_t handle)
{
    CHECK(!held && handle == &audio && audio.open);
    CHECK(cfg && cfg->enabled && qr_config_valid(cfg) && !qr_config_needs_workspace(cfg));
    CHECK(!strcmp(cfg->api_key, persisted.api_key));
    CHECK(!strcmp(cfg->voiceprint_url, persisted.voiceprint_url));
    if (cfg->voiceprint_url[0]) {
        CHECK(!strcmp(QR_VOICEPRINT_VOICE, "xuxiaoqiao_v3.1"));
        CHECK(!strcmp(cfg->model, QR_VOICEPRINT_MODEL) && !strcmp(cfg->voice, QR_VOICEPRINT_VOICE));
        CHECK(!strcmp(cfg->vad_mode, QR_VOICEPRINT_VAD));
    }
    ++connections;
    if (net_result == ESP_OK) {
        borrowed = cfg;
        qr_status_set("ready", "Listening");
    }
    return net_result;
}

static void expect_status(const char *expected, const char *detail)
{
    char state[20], reason[112];
    qr_status_get(state, sizeof(state), reason, sizeof(reason));
    CHECK(!held && !strcmp(state, expected));
    CHECK(*detail ? strstr(reason, detail) != NULL : !*reason);
    CHECK(!*persisted.api_key || !strstr(reason, persisted.api_key));
    CHECK(!*persisted.voiceprint_url || !strstr(reason, persisted.voiceprint_url));
}

int main(void)
{
    qr_config_defaults(&persisted);
    CHECK(qwen_realtime_start() == ESP_OK);
    expect_status("unconfigured", "Missing API key");

    // A marker lets us detect accidental disclosure without using a credential.
    memset(persisted.api_key, 'X', 12);
    CHECK(qwen_realtime_start() == ESP_OK);
    expect_status("disabled", "");

    persisted.enabled = true;
    qr_config_t quick_start = persisted;
    strcpy(persisted.model, "qwen3.8-omni-flash-realtime");
    strcpy(persisted.vad_mode, "semantic_vad");
    strcpy(persisted.ws_url, "wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=qwen3.8-omni-flash-realtime");
    CHECK(qr_config_valid(&persisted));
    CHECK(qwen_realtime_start() == ESP_OK);
    expect_status("error", "workspace");
    load_result = ESP_FAIL;
    CHECK(qwen_realtime_start() == ESP_FAIL);
    expect_status("error", "NVS");
    CHECK(loads == 4 && !starts && !connections && !stops);

    load_result = ESP_OK;
    strcpy(persisted.ws_url, "wss://example.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=qwen3.8-omni-flash-realtime");
    audio_result = ESP_ERR_NO_MEM;
    CHECK(qwen_realtime_start() == ESP_ERR_NO_MEM);
    expect_status("error", "ES8311");
    expect_status("error", "wake model");
    expect_status("error", "PSRAM");
    CHECK(starts == 1 && !connections && !stops);

    audio_result = ESP_ERR_INVALID_CRC;
    CHECK(qwen_realtime_start() == ESP_ERR_INVALID_CRC);
    expect_status("error", "wake model decompression");
    CHECK(starts == 2 && !connections && !stops);

    audio_result = ESP_OK;
    net_result = ESP_FAIL;
    CHECK(qwen_realtime_start() == ESP_FAIL);
    expect_status("error", "WebSocket");
    CHECK(starts == 3 && connections == 1 && stops == 1 && !audio.open);

    // A failed speaker-specific session must never retry as regular Omni.
    persisted = quick_start;
    strcpy(persisted.model, QR_VOICEPRINT_MODEL);
    strcpy(persisted.vad_mode, QR_VOICEPRINT_VAD);
    strcpy(persisted.voice, QR_VOICEPRINT_VOICE);
    strcpy(persisted.ws_url, "wss://dashscope.aliyuncs.com/api-ws/v1/realtime?model=" QR_VOICEPRINT_MODEL);
    strcpy(persisted.voiceprint_url, "https://audio.example.com/me.wav?sig=test-only");
    CHECK(qwen_realtime_start() == ESP_FAIL);
    expect_status("error", "WebSocket");
    CHECK(starts == 4 && connections == 2 && stops == 2 && !audio.open);

    // The first-run path changes only the key and enable flag.
    persisted = quick_start;
    net_result = ESP_OK;
    CHECK(qwen_realtime_start() == ESP_OK);
    CHECK(borrowed && !strcmp(borrowed->ws_url, QR_DEFAULT_WS_URL));
    CHECK(!strcmp(borrowed->voice, quick_start.voice) && !strcmp(borrowed->vad_mode, "server_vad"));
    CHECK(starts == 5 && connections == 3 && stops == 2 && audio.open && !health_queries);
    expect_status("ready", "Listening");
    audio.faulted = true;
    expect_status("error", "Audio I/O or AEC");
    audio.faulted = false;
    expect_status("ready", "Listening");
    CHECK(health_queries == 3);

    audio.faulted = true;
    qr_status_set("error", "Disconnected");
    expect_status("error", "Disconnected");
    CHECK(health_queries == 3);
    qr_status_set("sleeping", "Waiting for wake word");
    expect_status("error", "microphone");
    audio.faulted = false;
    expect_status("sleeping", "Waiting for wake word");
    CHECK(health_queries == 5);
    qr_status_set("ready", "Listening");
    expect_status("ready", "Listening");

    // A saved edit cannot replace the live session's borrowed memory before reboot.
    persisted.enabled = false;
    CHECK(qwen_realtime_start() == ESP_ERR_INVALID_STATE);
    CHECK(loads == 9 && starts == 5 && connections == 3 && stops == 2);
    CHECK(borrowed && borrowed != &persisted && borrowed->enabled);
    expect_status("ready", "Listening");
    printf("service: %u/%u checks PASS\n", checks, checks);
    return 0;
}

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
#include "qr_diag.h"
#include "qwen_realtime.h"
#ifdef QR_WAKE_PROBE
#include "qr_wake.h"
#endif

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

#ifdef QR_WAKE_PROBE
static struct qr_wake { bool open; } wake;
static unsigned probe_opens, probe_closes, probe_errors;
static esp_err_t probe_result;

esp_err_t qr_wake_open(qr_wake_handle_t *out, size_t *chunk)
{
    CHECK(!held && out && chunk && !wake.open && !audio.open);
    CHECK(load_result == ESP_OK && persisted.enabled && persisted.api_key[0] && qr_config_needs_workspace(&persisted));
    ++probe_opens;
    if (probe_result == ESP_OK) {
        wake.open = true;
        *out = &wake;
        *chunk = 512;
    }
    return probe_result;
}

void qr_wake_close(qr_wake_handle_t handle)
{
    CHECK(!held && handle == &wake && wake.open);
    ++probe_closes;
    wake.open = false;
}
#endif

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
#ifdef QR_WAKE_PROBE
    if (strstr(line, "Offline wake probe initialization failed")) {
        CHECK(probe_result != ESP_OK);
        ++probe_errors;
    }
#endif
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
    CHECK(!strcmp(cfg->model, QR_DEFAULT_MODEL));
    CHECK(!strcmp(cfg->voice, persisted.voice) && !strcmp(cfg->vad_mode, persisted.vad_mode));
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
    const char *model = qr_status_get(state, sizeof(state), reason, sizeof(reason));
    CHECK(model && !strcmp(model, borrowed ? borrowed->model : ""));
    CHECK(!held && !strcmp(state, expected));
    CHECK(*detail ? strstr(reason, detail) != NULL : !*reason);
    CHECK(!*persisted.api_key || !strstr(reason, persisted.api_key));
}

static void test_diagnostics(void)
{
    qr_diag_t snap;
    const qr_diag_t empty = {0};
    const qr_diag_t pending = {.wake_state = QR_WAKE_PENDING};
    CHECK(sizeof(snap) == 16 * sizeof(uint32_t));
    qr_diag_get(NULL);
    qr_diag_end(true);
    qr_diag_issue(QR_ISSUE_LINK);
    qr_diag_connected(16000);
    qr_diag_timing(QR_TIMING_CUE, 10);
    qr_diag_timing(QR_TIMING_STOP, 20);
    qr_diag_get(&snap);
    CHECK(!held && !memcmp(&snap, &empty, sizeof(snap)));
    for (unsigned i = 1; i <= 13; ++i) {
        qr_diag_wake();
        qr_diag_issue((qr_issue_t)i);
        qr_diag_get(&snap);
        unsigned expected = i == QR_ISSUE_RESERVED ? QR_ISSUE_NONE : i;
        CHECK(snap.wake_state == 1 && snap.last_issue == expected && !snap.output_hz);
        qr_diag_end(false); // Retry window expired without a ready session.
        qr_diag_get(&snap);
        CHECK(snap.wake_state == 5 && snap.last_issue == expected && !snap.connections);
        qr_diag_issue(QR_ISSUE_DNS);
        qr_diag_connected(24000);
        qr_diag_end(true);
        qr_diag_t done;
        qr_diag_get(&done);
        CHECK(!memcmp(&snap, &done, sizeof(done)));
    }
    qr_diag_wake();
    qr_diag_issue(QR_ISSUE_CLOCK);
    qr_diag_end(true); // A stale tool flag cannot create a successful connection.
    qr_diag_get(&snap);
    CHECK(snap.wake_state == 5 && snap.last_issue == 2 && !snap.connections);
    qr_diag_wake();
    qr_diag_issue(QR_ISSUE_NONE);
    qr_diag_issue((qr_issue_t)14);
    qr_diag_connected(0);
    qr_diag_connected(44100);
    qr_diag_turn(999, true);
    qr_diag_audio(1, 1, 1, 1, 1);
    qr_diag_get(&snap);
    CHECK(!held && !memcmp(&snap, &pending, sizeof(snap)));
    qr_diag_issue(QR_ISSUE_WIFI);
    qr_diag_issue(QR_ISSUE_CLOCK);
    qr_diag_connected(16000);
    qr_diag_get(&snap);
    CHECK(snap.wake_state == 2 && snap.last_issue == 2);
    qr_diag_audio(5, 2, 96, 64, 1);
    qr_diag_turn(710, true);
    qr_diag_server_stop(false);
    qr_diag_server_stop(true);
    qr_diag_get(&snap);
    CHECK(snap.output_hz == 16000 && snap.connections == 1 && snap.vad_interrupts == 1);
    CHECK(snap.max_gap_ms == 710 && snap.stalls == 2 && snap.stall_ms == 96);
    CHECK(snap.dropped_frames == 5 && snap.worst_stall_ms == 64 && snap.overflows == 1);
    qr_diag_turn(0, false); // disconnect after a completed turn
    qr_status_set("error", "Disconnected");
    qr_diag_t retained;
    qr_diag_get(&retained);
    CHECK(!memcmp(&snap, &retained, sizeof(snap)));
    qr_diag_issue(QR_ISSUE_DNS);
    qr_diag_get(&snap);
    CHECK(snap.wake_state == 1 && snap.last_issue == 3 && snap.output_hz == 16000);
    qr_diag_connected(24000);
    qr_diag_turn(130, true);
    qr_diag_audio(7, 1, 32, 32, 0);
    qr_status_set("sleeping", "Waiting");
    qr_diag_get(&snap);
    CHECK(snap.output_hz == 24000 && snap.connections == 2 && snap.vad_interrupts == 2);
    CHECK(snap.max_gap_ms == 710 && snap.stalls == 3 && snap.stall_ms == 128);
    CHECK(snap.dropped_frames == 12 && snap.worst_stall_ms == 64 && snap.overflows == 1);
    qr_diag_end(false);
    qr_diag_get(&snap);
    CHECK(snap.wake_state == 3 && snap.last_issue == 3);

    qr_diag_wake();
    qr_diag_get(&snap);
    CHECK(!held && !memcmp(&snap, &pending, sizeof(snap)));
    qr_interrupt_totals_t totals;
    qr_diag_server_stop(false); // No ready connection yet.
    qr_diag_snapshot(&snap, &totals);
    CHECK(totals.server_cancelled == 1 && totals.server_incomplete == 1 && totals.link_errors == 1);
    CHECK(totals.vad_interrupts == 2 && totals.stalls == 3 && totals.overflows == 1 && !snap.stalls);
    qr_diag_issue(QR_ISSUE_AUTH);
    qr_diag_connected(16000);
    qr_diag_end(true);
    qr_diag_get(&snap);
    CHECK(snap.wake_state == 4 && snap.last_issue == 5);
    qr_diag_wake();
    qr_diag_connected(16000);
    qr_diag_issue(QR_ISSUE_LINK);
    qr_diag_end(false);
    qr_diag_get(&snap);
    CHECK(snap.wake_state == 5 && snap.last_issue == 4 && snap.output_hz == 16000);
    qr_diag_wake();
    qr_diag_connected(16000);
    qr_diag_audio(UINT32_MAX - 1, UINT32_MAX, UINT32_MAX - 1, 500, UINT32_MAX);
    qr_diag_audio(2, 2, 2, 1, 2);
    qr_diag_turn(UINT32_MAX, false);
    qr_diag_get(&snap);
    CHECK(snap.dropped_frames == UINT32_MAX && snap.stalls == UINT32_MAX && snap.stall_ms == UINT32_MAX);
    CHECK(snap.overflows == UINT32_MAX && snap.worst_stall_ms == 500 && snap.max_gap_ms == UINT32_MAX);
    CHECK(snap.connections == 1 && !snap.vad_interrupts && !held);
    qr_diag_snapshot(NULL, &totals);
    CHECK(totals.stalls == UINT32_MAX && totals.overflows == UINT32_MAX && totals.link_errors == 2);
}

static void test_timing(void)
{
    qr_diag_t snap, retained;
    qr_diag_wake();
    qr_diag_timing(QR_TIMING_CUE, 0);
    qr_diag_timing(QR_TIMING_CUE, 41);
    qr_diag_timing(QR_TIMING_REPLY, 99);
    qr_diag_timing(QR_TIMING_BUFFER, 99);
    qr_diag_timing(QR_TIMING_STOP, 99);
    qr_diag_get(&snap);
    CHECK(snap.wake_cue_ms == 1 && !snap.max_reply_ms && !snap.max_buffer_ms);
    CHECK(!snap.local_interrupts && !snap.max_stop_ms && !held);

    qr_diag_connected(24000);
    qr_diag_timing(QR_TIMING_CUE, 42);
    qr_diag_timing(QR_TIMING_REPLY, 71);
    qr_diag_timing(QR_TIMING_BUFFER, 12);
    qr_diag_timing(QR_TIMING_STOP, 0);
    qr_diag_timing((qr_timing_t)99, UINT32_MAX);
    qr_diag_get(&snap);
    CHECK(snap.wake_cue_ms == 1 && !snap.vad_interrupts);
    CHECK(snap.max_reply_ms == 71 && snap.max_buffer_ms == 12);
    CHECK(snap.local_interrupts == 1 && snap.max_stop_ms == 1);

    // output_hz is retained across retries, but a disconnected session cannot report a new turn.
    qr_diag_issue(QR_ISSUE_RX);
    qr_diag_timing(QR_TIMING_STOP, 30);
    qr_diag_timing(QR_TIMING_REPLY, 200);
    qr_diag_connected(16000);
    qr_diag_timing(QR_TIMING_REPLY, 22);
    qr_diag_timing(QR_TIMING_BUFFER, UINT32_MAX);
    qr_diag_timing(QR_TIMING_BUFFER, 0);
    qr_diag_timing(QR_TIMING_STOP, 4);
    qr_diag_timing(QR_TIMING_STOP, 2);
    qr_diag_turn(1, true);
    qr_diag_end(false);
    qr_diag_get(&snap);
    CHECK(snap.max_reply_ms == 71 && snap.max_buffer_ms == UINT32_MAX);
    CHECK(snap.vad_interrupts == 1 && snap.local_interrupts == 3 && snap.max_stop_ms == 4);
    qr_diag_timing(QR_TIMING_STOP, 999);
    qr_diag_timing(QR_TIMING_REPLY, 999);
    qr_diag_get(&retained);
    CHECK(!memcmp(&snap, &retained, sizeof(snap)));

    qr_diag_wake();
    qr_diag_get(&snap);
    const qr_diag_t pending = {.wake_state = QR_WAKE_PENDING};
    CHECK(!memcmp(&snap, &pending, sizeof(snap)));
    qr_diag_connected(16000);
    qr_diag_timing(QR_TIMING_CUE, 64);
    qr_diag_end(true);
    qr_diag_get(&snap);
    CHECK(snap.wake_cue_ms == 64 && !held);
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
    CHECK(!strcmp(persisted.model, "qwen3.8-omni-flash-realtime"));
    CHECK(qr_config_valid(&persisted));
    CHECK(qwen_realtime_start() == ESP_OK);
    expect_status("error", "workspace");
    load_result = ESP_FAIL;
    CHECK(qwen_realtime_start() == ESP_FAIL);
    expect_status("error", "NVS");
    CHECK(loads == 4 && !starts && !connections && !stops);
#ifdef QR_WAKE_PROBE
    CHECK(probe_opens == 1 && probe_closes == 1 && !wake.open && !probe_errors);
    load_result = ESP_OK;
    probe_result = ESP_ERR_NO_MEM;
    CHECK(qwen_realtime_start() == ESP_OK);
    expect_status("error", "workspace");
    CHECK(probe_opens == 2 && probe_closes == 1 && !wake.open && probe_errors == 1);
    CHECK(loads == 5 && !starts && !connections && !stops);
#endif
    unsigned before_audio = loads;

    load_result = ESP_OK;
    strcpy(persisted.ws_url, "wss://ws-test.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime?model=qwen3.8-omni-flash-realtime");
    qr_config_t quick_start = persisted;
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

    // Failed sessions must not retry with different voice or VAD settings.
    persisted = quick_start;
    strcpy(persisted.vad_mode, "server_vad");
    strcpy(persisted.voice, "Cici");
    CHECK(qwen_realtime_start() == ESP_FAIL);
    expect_status("error", "WebSocket");
    CHECK(starts == 4 && connections == 2 && stops == 2 && !audio.open);

    // A fresh installation must use its own workspace, even on first start.
    persisted = quick_start;
    net_result = ESP_OK;
    CHECK(qwen_realtime_start() == ESP_OK);
    CHECK(borrowed && !strcmp(borrowed->ws_url, quick_start.ws_url));
    CHECK(!strcmp(borrowed->model, "qwen3.8-omni-flash-realtime"));
    CHECK(!strcmp(borrowed->voice, "Momo") && !strcmp(borrowed->vad_mode, "semantic_vad"));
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
    strcpy(persisted.vad_mode, "server_vad");
    strcpy(persisted.voice, "Cici");
    CHECK(qr_config_valid(&persisted));
    CHECK(!strcmp(qr_status_get(NULL, 0, NULL, 0), "qwen3.8-omni-flash-realtime"));
    CHECK(qwen_realtime_start() == ESP_ERR_INVALID_STATE);
    CHECK(loads == before_audio + 5 && starts == 5 && connections == 3 && stops == 2);
#ifdef QR_WAKE_PROBE
    CHECK(probe_opens == 2 && probe_closes == 1 && !wake.open && probe_errors == 1);
#endif
    CHECK(borrowed && borrowed != &persisted && borrowed->enabled);
    CHECK(!strcmp(borrowed->voice, "Momo") && !strcmp(borrowed->vad_mode, "semantic_vad"));
    expect_status("ready", "Listening");
    test_diagnostics();
    test_timing();
    printf("service: %u/%u checks PASS\n", checks, checks);
    return 0;
}

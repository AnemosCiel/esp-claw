// SPDX-License-Identifier: Apache-2.0
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "qr_protocol.h"

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static unsigned checks;
static char message[QR_MESSAGE_MAX + 1];
static char source[QR_MESSAGE_MAX + 1];

// Exercise the production gate with a virtual socket clock. The net suite
// runs on Windows in CI. Use a real second thread during a blocked read.
#include <stdatomic.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

typedef struct socket_mock {
    void *context;
    int (*connect)(struct socket_mock *, const char *, int, int);
    int (*read)(struct socket_mock *, char *, int, int);
    int (*write)(struct socket_mock *, const char *, int, int);
    int (*close)(struct socket_mock *);
    int (*poll_read)(struct socket_mock *, int);
    int (*poll_write)(struct socket_mock *, int);
} *esp_transport_handle_t;
typedef atomic_bool *SemaphoreHandle_t;
#define pdTRUE 1
#define ESP_OK 0
#define ESP_TLS_ERR_SSL_WANT_READ (-0x6900)
#define ESP_TLS_ERR_SSL_WANT_WRITE (-0x6880)
#define ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME 0x8001
typedef struct esp_mock_tls_error { int last_error; } *esp_tls_error_handle_t;
#define pdMS_TO_TICKS(ms) (ms)
#define portMAX_DELAY UINT_MAX

static struct socket_mock tls, gate;
static atomic_int session_fault;
static int connect_error;
static bool missing_error;
static esp_tls_error_handle_t esp_transport_get_error_handle(esp_transport_handle_t t)
{
    static struct esp_mock_tls_error error;
    CHECK(t == &tls);
    error.last_error = connect_error;
    return missing_error ? NULL : &error;
}
static int native_context;
static atomic_bool io;
static int64_t now_us;
static int connects, writes, available, next_chunk_ms;
static bool send_while_waiting;
static struct {
    const char *base;
    int length, accepted, calls, waits, read_waits;
    int result[8];
    int wait_ms, poll_ms, cost_ms;
    bool cancel, probe_rx;
} tx;

static void vTaskDelay(unsigned ticks)
{
    CHECK(!atomic_load(&io) && ticks == 1);
    now_us += ticks * 1000;
}
static int qr_wait_socket(int fd, int ms, bool write);

static int xSemaphoreTake(SemaphoreHandle_t lock, unsigned ticks)
{
    (void)ticks;
    return !atomic_exchange(lock, true);
}

static void xSemaphoreGive(SemaphoreHandle_t lock)
{
    atomic_store(lock, false);
}

static int64_t esp_timer_get_time(void) { return now_us; }
static bool qr_nonblock(int fd) { return fd == 7; }
static int esp_transport_get_socket(esp_transport_handle_t t) { return t == &tls ? 7 : -1; }
static void *esp_transport_get_context_data(esp_transport_handle_t t) { return t->context; }
static int esp_transport_set_context_data(esp_transport_handle_t t, void *ctx)
{
    t->context = ctx;
    return ESP_OK;
}

#define esp_transport_set_func(t, c, r, w, end, pr, pw, destroy) \
    (*(t) = (struct socket_mock){(t)->context, c, r, w, end, pr, pw}, ESP_OK)

static int esp_transport_connect(esp_transport_handle_t t, const char *host, int port, int ms)
{
    ++connects;
    if (connect_error) {
        return -1;
    }
    return t == &tls && !strcmp(host, "workspace") && port == 443 && ms > 0 ? 0 : -1;
}

static int esp_transport_poll_read(esp_transport_handle_t t, int ms)
{
    return t == &tls && atomic_load(&io) && !ms ? available : -1;
}

static int esp_transport_read(esp_transport_handle_t t, char *buf, int len, int ms)
{
    int ready = esp_transport_poll_read(t, ms);
    if (ready <= 0) {
        return ready;
    }
    int n = available < len ? available : len;
    memset(buf, 'x', n);
    available -= n;
    return n;
}

static int esp_transport_write(esp_transport_handle_t t, const char *buf, int len, int ms)
{
    if (t != &tls || !atomic_load(&io) || ms || !buf) {
        return -1;
    }
    if (tx.base) {
        CHECK(tx.calls < 8 && buf == tx.base + tx.accepted);
        CHECK(len == tx.length - tx.accepted);
        int n = tx.result[tx.calls++];
        if (n > 0) {
            tx.accepted += n;
        }
        now_us += tx.cost_ms * 1000LL;
        return n;
    }
    ++writes;
    return len;
}

#include "qr_transport.h"

#ifdef _WIN32
static DWORD WINAPI tx_worker(void *arg)
#else
static void *tx_worker(void *arg)
#endif
{
    (void)arg;
    if (gate.poll_write(&gate, 1500) > 0) {
        gate.write(&gate, "mic", 3, 1500);
    }
    return 0;
}

static int qr_wait_socket(int fd, int ms, bool write)
{
    if (tx.base) {
        CHECK(fd == 7 && !atomic_load(&io) && ms > 0);
        int delay = tx.poll_ms;
        if (atomic_load(&qr_link.tx_pending)) {
            CHECK(tx.calls > 0 && write == (tx.result[tx.calls - 1] != ESP_TLS_ERR_SSL_WANT_READ));
            ++tx.waits;
            tx.read_waits += !write;
            delay = tx.wait_ms;
            if (tx.probe_rx) {
                tx.probe_rx = false;
                // A pending write owns TLS but does not hold the mutex.
                available = 1;
                CHECK(gate.poll_read(&gate, 0) == 0);
                CHECK(gate.read(&gate, message, 1, 2) < 0 && available == 1);
                qr_link.deadline_us = 0;
                available = 0;
            }
            if (tx.cancel) {
                CHECK(gate.close(&gate) == 0);
            }
        } else {
            CHECK(write);
        }
        now_us += (delay > ms ? ms : delay) * 1000LL;
        return delay < ms ? 1 : 0;
    }
    if (write) {
        return fd == 7 && ms == 1500 && !atomic_load(&io) ? 1 : -1;
    }
    CHECK(fd == 7 && ms > 0 && !atomic_load(&io));
    if (send_while_waiting) {
        send_while_waiting = false;
#ifdef _WIN32
        HANDLE tx = CreateThread(NULL, 0, tx_worker, NULL, 0, NULL);
        CHECK(tx && WaitForSingleObject(tx, 1500) == WAIT_OBJECT_0);
        CloseHandle(tx);
#else
        pthread_t tx;
        CHECK(!pthread_create(&tx, NULL, tx_worker, NULL));
        CHECK(!pthread_join(tx, NULL));
#endif
        CHECK(writes == 1);
    }
    if (!next_chunk_ms || next_chunk_ms > ms) {
        now_us += ms * 1000LL;
        return 0;
    }
    now_us += next_chunk_ms * 1000LL;
    available = 4096;
    return 1;
}

static void transport(void)
{
    qr_link.io = &io;
    qr_link.tls = &tls;
    qr_link.gate = &gate;
    CHECK(!qr_tls_bind(&session_fault));
    tls.context = &native_context;
    CHECK(qr_tls_bind(&session_fault));
    CHECK(gate.context == tls.context);
    CHECK(gate.connect(&gate, "workspace", 443, 8000) == 0);
    CHECK(gate.connect(&gate, "redirect", 443, 8000) < 0);
    CHECK(qr_link.redirected && connects == 1 && writes == 0);
    CHECK(gate.close(&gate) == 0);
    CHECK(gate.context == &native_context && gate.write(&gate, "x", 1, 1500) < 0);

    CHECK(qr_tls_bind(&session_fault));
    CHECK(!qr_link.redirected && gate.connect(&gate, "workspace", 443, 8000) == 0);
    CHECK(gate.poll_read(&gate, 1000) == 0); // healthy idle
    CHECK(!qr_link.deadline_us);
    available = 4096;
    int64_t start = now_us;
    CHECK(gate.read(&gate, message, 4096, 8000) == 4096);
    CHECK(gate.read(&gate, message, 4096, 8000) < 0); // stalled payload, never zero
    CHECK(now_us - start == 8000000);
    CHECK(gate.close(&gate) == 0 && gate.read(&gate, message, 1, 8000) < 0);

    CHECK(qr_tls_bind(&session_fault) && gate.connect(&gate, "workspace", 443, 8000) == 0);
    next_chunk_ms = 200;
    start = now_us;
    qr_fragment_t f = {0};
    for (int offset = 0; offset < 61440; offset += 4096) {
        if (offset == 32768) {
            send_while_waiting = true;
        }
        int n = gate.read(&gate, source, 4096, 8000);
        CHECK(n == 4096);
        qr_tls_frame_progress(offset, 61440, n);
        CHECK(qr_fragment_push(&f, message, 1, true, offset, 61440, source, n) ==
              (offset + n == 61440 ? QR_COMPLETE : QR_MORE));
    }
    CHECK(now_us - start == 3000000 && writes == 1 && f.used == 61440);
    CHECK(!qr_link.deadline_us && gate.write(&gate, "mic", 3, 1500) == 3);
    // An unfinished frame cannot extend the deadline by trickling bytes.
    start = now_us;
    next_chunk_ms = 3000;
    CHECK(gate.read(&gate, source, 4096, 8000) == 4096);
    qr_tls_frame_progress(0, 61440, 4096);
    next_chunk_ms = 5100;
    CHECK(gate.read(&gate, source, 4096, 8000) < 0);
    CHECK(now_us - start == 8000000 && connects == 3);
    CHECK(gate.close(&gate) == 0 && !atomic_load(&io));
}

static void dns_recovery(void)
{
    connect_error = ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME;
    CHECK(qr_tls_bind(&session_fault));
    CHECK(gate.connect(&gate, "workspace", 443, 8000) < 0);
    qr_first_fault(&session_fault, NET_LINK); // subsequent generic WS event
    CHECK(atomic_load(&session_fault) == NET_DNS);
    atomic_store(&session_fault, NET_HANDSHAKE); // deadline won the race
    CHECK(qr_tls_bind(&session_fault));
    CHECK(gate.connect(&gate, "workspace", 443, 8000) < 0);
    CHECK(atomic_load(&session_fault) == NET_HANDSHAKE);
    atomic_store(&session_fault, NET_OK);
    missing_error = true;
    CHECK(qr_tls_bind(&session_fault));
    CHECK(gate.connect(&gate, "workspace", 443, 8000) < 0);
    CHECK(atomic_load(&session_fault) == NET_OK);
    missing_error = false;
    connect_error = 42;
    CHECK(qr_tls_bind(&session_fault));
    CHECK(gate.connect(&gate, "workspace", 443, 8000) < 0);
    qr_first_fault(&session_fault, NET_LINK);
    CHECK(atomic_load(&session_fault) == NET_LINK);
    atomic_store(&session_fault, NET_OK);
    connect_error = 0;
    CHECK(qr_tls_bind(&session_fault) && gate.connect(&gate, "workspace", 443, 8000) == 0);
    CHECK(atomic_load(&session_fault) == NET_OK);

    qr_retry_t retry = {0};
    const unsigned normal[] = {2, 4, 8, 16, 32, 60, 60};
    for (size_t i = 0; i < sizeof(normal) / sizeof(normal[0]); ++i) {
        CHECK(qr_retry_delay(&retry, NET_LINK, false) == normal[i]);
    }
    CHECK(qr_retry_delay(&retry, NET_DNS, false) == 2);
    CHECK(qr_retry_delay(&retry, NET_DNS, false) == 4);
    CHECK(qr_retry_delay(&retry, NET_DNS, false) == 8);
    CHECK(qr_retry_delay(&retry, NET_DNS, false) == 8);
    CHECK(qr_retry_delay(&retry, NET_AUTH, false) == 60);
    CHECK(qr_retry_delay(&retry, NET_DNS, false) == 2);
    CHECK(qr_retry_delay(&retry, NET_LINK, false) == 60);
    CHECK(qr_retry_delay(&retry, NET_LINK, true) == 2);
    CHECK(qr_retry_delay(&retry, NET_LIMIT, true) == 60);
    CHECK(qr_retry_delay(&retry, NET_REPLY, false) == 60);
    CHECK(qr_retry_delay(&retry, NET_REDIRECT, false) == 60);
}

static void begin_write(const char *text)
{
    CHECK(qr_tls_bind(&session_fault) && gate.connect(&gate, "workspace", 443, 8000) == 0);
    memset(&tx, 0, sizeof(tx));
    tx.base = text;
    tx.length = (int)strlen(text);
}

static void write_retries(void)
{
    // Upgrade has no preceding poll. WANT must preserve the pointer and length.
    begin_write("upgrade");
    tx.result[0] = 2;
    tx.result[1] = ESP_TLS_ERR_SSL_WANT_READ;
    tx.result[2] = ESP_TLS_ERR_SSL_WANT_WRITE;
    tx.result[3] = 0;
    tx.result[4] = 5;
    tx.wait_ms = 15;
    tx.probe_rx = true;
    CHECK(gate.write(&gate, tx.base, tx.length, 8000) == 7);
    CHECK(tx.calls == 5 && tx.accepted == 7 && tx.waits == 4 && tx.read_waits == 1);
    CHECK(!atomic_load(&qr_link.tx_pending) && !atomic_load(&qr_link.stopped));

    // The poll, WS header and payload share one deadline. No second header.
    begin_write("header");
    tx.poll_ms = 600;
    tx.cost_ms = 300;
    tx.wait_ms = 400;
    tx.result[0] = 6;
    tx.result[1] = 1;
    int64_t start = now_us;
    CHECK(gate.poll_write(&gate, 1500) == 1);
    CHECK(gate.write(&gate, tx.base, 6, 1500) == 6);
    tx.base = "payload";
    tx.length = 7;
    tx.accepted = 0;
    CHECK(gate.write(&gate, tx.base, 7, 1500) < 0);
    CHECK(tx.calls == 2 && tx.accepted == 1 && now_us - start == 1500000);
    CHECK(atomic_load(&qr_link.stopped) && !atomic_load(&qr_link.tx_pending));

    begin_write("ping");
    tx.result[0] = 4;
    CHECK(gate.poll_write(&gate, 1500) == 1);
    CHECK(gate.write(&gate, tx.base, 4, 1500) == 4);
    CHECK(gate.write(&gate, NULL, 0, 1500) == 0 && tx.calls == 1);
    now_us += 2000000;
    CHECK(gate.poll_write(&gate, 1500) == 1);
    tx.accepted = 0;
    tx.result[1] = 4;
    CHECK(gate.write(&gate, tx.base, 4, 1500) == 4);

    begin_write("no progress");
    start = now_us;
    tx.wait_ms = 400;
    CHECK(gate.write(&gate, tx.base, tx.length, 1500) < 0);
    CHECK(tx.calls == 4 && now_us - start == 1500000 && !atomic_load(&qr_link.tx_pending));

    begin_write("spurious readiness");
    start = now_us;
    CHECK(gate.write(&gate, tx.base, tx.length, 3) < 0);
    CHECK(tx.calls == 3 && now_us - start == 3000 && !atomic_load(&qr_link.tx_pending));

    begin_write("stopped");
    tx.cancel = true;
    tx.result[0] = ESP_TLS_ERR_SSL_WANT_WRITE;
    CHECK(gate.write(&gate, tx.base, tx.length, 1500) < 0);
    CHECK(tx.calls == 1 && !atomic_load(&qr_link.tx_pending) && !atomic_load(&io));

    begin_write("fatal");
    tx.result[0] = -123;
    CHECK(gate.write(&gate, tx.base, tx.length, 1500) < 0);
    CHECK(tx.calls == 1 && !tx.waits && !atomic_load(&qr_link.tx_pending));
    begin_write("late");
    tx.result[0] = 4;
    tx.cost_ms = 1501;
    CHECK(gate.write(&gate, tx.base, tx.length, 1500) < 0 && tx.calls == 1);
    CHECK(gate.close(&gate) == 0 && !atomic_load(&io));
    tx.base = NULL;
}

static void fragments(void)
{
    qr_fragment_t frame = {0};
    memset(source, 'a', sizeof(source));
    for (int i = 0; i < QR_MESSAGE_MAX; i += 4096) {
        qr_piece_result_t result = qr_fragment_push(&frame, message, 1, true, i, QR_MESSAGE_MAX,
                                                    source + i, 4096);
        CHECK(result == (i + 4096 == QR_MESSAGE_MAX ? QR_COMPLETE : QR_MORE));
    }
    CHECK(frame.used == QR_MESSAGE_MAX && !message[QR_MESSAGE_MAX]);
    CHECK(!memcmp(message, source, QR_MESSAGE_MAX));
    CHECK(qr_fragment_push(&frame, message, 1, false, 0, 7, "abc", 3) == QR_MORE);
    CHECK(qr_fragment_push(&frame, message, 1, false, 3, 7, "defg", 4) == QR_MORE);
    CHECK(qr_fragment_push(&frame, message, 9, true, 0, 1, "?", 1) == QR_MORE);
    CHECK(qr_fragment_push(&frame, message, 0, false, 0, 1, "h", 1) == QR_MORE);
    CHECK(qr_fragment_push(&frame, message, 0, true, 0, 3, "ij", 2) == QR_MORE);
    CHECK(qr_fragment_push(&frame, message, 0, true, 2, 3, "k", 1) == QR_COMPLETE);
    CHECK(!strcmp(message, "abcdefghijk"));
    CHECK(qr_fragment_push(&frame, message, 0, true, 0, 2, "{}", 2) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 1, false, 0, 2, "{}", 2) == QR_MORE);
    CHECK(qr_fragment_push(&frame, message, 0, true, 0, 0, NULL, 0) == QR_COMPLETE);
    CHECK(!strcmp(message, "{}"));
    CHECK(qr_fragment_push(&frame, message, 1, true, 0, QR_MESSAGE_MAX + 1, source, 1) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 1, true, 1, QR_MESSAGE_MAX + 1, source, QR_MESSAGE_MAX) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 1, false, 0, QR_MESSAGE_MAX, source, QR_MESSAGE_MAX) == QR_MORE);
    CHECK(qr_fragment_push(&frame, message, 0, true, 0, 1, "x", 1) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 0, true, 0, 2, "{}", 2) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 1, true, 0, 4, "a", 1) == QR_MORE);
    CHECK(qr_fragment_push(&frame, message, 1, true, 2, 4, "bc", 2) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 1, true, 0, 4, "a", 1) == QR_MORE);
    CHECK(qr_fragment_push(&frame, message, 1, false, 1, 4, "bcd", 3) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 1, true, 0, 4, "a", 1) == QR_MORE);
    CHECK(qr_fragment_push(&frame, message, 1, true, 1, 3, "bc", 2) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 1, true, -1, 1, NULL, 0) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 1, true, 0, 1, NULL, 1) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 1, true, INT_MAX, INT_MAX, "!", 1) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 2, true, 0, 2, "{}", 2) == QR_DROP);
    CHECK(qr_fragment_push(&frame, message, 1, true, 0, 2, "{}", 2) == QR_COMPLETE);
    CHECK(!strcmp(message, "{}"));
}

#define ITEM(x, key) cJSON_GetObjectItemCaseSensitive((x), (key))
#define ASSERT_STR(x, key, expected) CHECK(cJSON_IsString(ITEM(x, key)) && \
                                            !strcmp(cJSON_GetStringValue(ITEM(x, key)), expected))

static void update(void)
{
    const char *advanced = "qwen3.8-omni-flash-realtime";
    const char *standard = "qwen3.5-omni-flash-realtime";
    CHECK(!qr_session_update(message, 10, advanced, "Tina", "semantic_vad"));
    CHECK(!qr_session_update(message, sizeof(message), advanced, "Tina\"", "semantic_vad"));
    CHECK(!qr_session_update(message, sizeof(message), advanced, "Tina", "manual"));
    CHECK(!qr_session_update(message, sizeof(message), NULL, "Tina", "server_vad"));
    CHECK(qr_session_update(message, sizeof(message), advanced, "Tina", "semantic_vad"));
    cJSON *root = cJSON_Parse(message);
    ASSERT_STR(root, "type", "session.update");
    cJSON *session = ITEM(root, "session");
    ASSERT_STR(session, "voice", "Tina");
    ASSERT_STR(ITEM(session, "turn_detection"), "type", "semantic_vad");
    ASSERT_STR(ITEM(session, "input_audio_transcription"), "model", "qwen3-asr-flash-realtime");
    cJSON *modes = ITEM(session, "modalities");
    CHECK(cJSON_GetArraySize(modes) == 2);
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(modes, 0)), "text"));
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(modes, 1)), "audio"));
    cJSON *audio = ITEM(session, "audio");
    cJSON *in = ITEM(ITEM(audio, "input"), "format");
    cJSON *out = ITEM(ITEM(audio, "output"), "format");
    ASSERT_STR(in, "type", "pcm");
    ASSERT_STR(in, "sample_format", "s16le");
    ASSERT_STR(in, "channel_layout", "mono");
    CHECK(cJSON_GetNumberValue(ITEM(in, "channels")) == 1);
    CHECK(cJSON_GetNumberValue(ITEM(in, "sample_rate")) == 16000);
    ASSERT_STR(ITEM(audio, "output"), "voice", "Tina");
    ASSERT_STR(out, "type", "pcm");
    CHECK(cJSON_GetNumberValue(ITEM(out, "sample_rate")) == 24000);
    cJSON_Delete(root);
    CHECK(qr_session_update(message, sizeof(message), standard, "Tina", "server_vad"));
    root = cJSON_Parse(message);
    session = ITEM(root, "session");
    ASSERT_STR(session, "voice", "Tina");
    ASSERT_STR(ITEM(session, "turn_detection"), "type", "server_vad");
    modes = ITEM(session, "modalities");
    CHECK(cJSON_GetArraySize(modes) == 2 && !strcmp(cJSON_GetStringValue(cJSON_GetArrayItem(modes, 1)), "audio"));
    audio = ITEM(session, "audio");
    in = ITEM(ITEM(audio, "input"), "format");
    out = ITEM(ITEM(audio, "output"), "format");
    CHECK(cJSON_GetArraySize(in) == 2 && !ITEM(ITEM(audio, "output"), "voice"));
    ASSERT_STR(in, "type", "pcm");
    CHECK(cJSON_GetNumberValue(ITEM(in, "sample_rate")) == 16000);
    ASSERT_STR(out, "type", "pcm");
    CHECK(cJSON_GetNumberValue(ITEM(out, "sample_rate")) == 24000);
    cJSON_Delete(root);
    CHECK(qr_session_update(message, sizeof(message), standard, "test_voice-1", "server_vad"));
}

static void receive(qr_session_t *s, const char *json, qr_action_t action, const char *value)
{
    qr_event_t e;
    CHECK(qr_session_receive(s, json, strlen(json), &e) == action);
    CHECK(!value || (e.value && !strcmp(e.value, value)));
    qr_event_free(&e);
}

static void protocol(void)
{
    qr_session_t s = {0};
    const char *created = "{\"type\":\"session.created\"}";
    const char *updated = "{\"type\":\"session.updated\"}";
    const char *begin = "{\"type\":\"response.created\",\"response\":{\"id\":\"r1\"}}";
    const char *delta = "{\"type\":\"response.audio.delta\",\"response_id\":\"r1\",\"delta\":\"AQA=\"}";
    const char *barge = "{\"type\":\"input_audio_buffer.speech_started\"}";
    const char *done = "{\"type\":\"response.done\",\"response\":{\"id\":\"r1\",\"status\":\"completed\"}}";
    receive(&s, updated, QR_IGNORE, NULL);
    receive(&s, delta, QR_IGNORE, NULL);
    qr_session_update_sent(&s);
    CHECK(s.phase == QR_WAIT_CREATED);
    receive(&s, created, QR_UPDATE, NULL);
    receive(&s, created, QR_IGNORE, NULL);
    receive(&s, updated, QR_IGNORE, NULL);
    CHECK(s.phase == QR_SEND_UPDATE);
    qr_session_update_sent(&s);
    CHECK(s.phase == QR_WAIT_UPDATED);
    receive(&s, begin, QR_IGNORE, NULL);
    receive(&s, updated, QR_ENABLE, NULL);
    CHECK(s.phase == QR_READY);
    receive(&s, updated, QR_IGNORE, NULL);
    receive(&s, barge, QR_MUTE, NULL);
    receive(&s, delta, QR_IGNORE, NULL);
    receive(&s, begin, QR_BEGIN, NULL);
    receive(&s, delta, QR_AUDIO, "AQA=");
    receive(&s, "{\"type\":\"response.audio.delta\",\"response_id\":\"r1\",\"delta\":\"AQ\"}", QR_INVALID, NULL);
    receive(&s, "{\"type\":\"response.audio.delta\",\"response_id\":\"r1\",\"delta\":\"AQA=\\u0000xx\"}", QR_INVALID, NULL);
    receive(&s, barge, QR_CANCEL, NULL);
    receive(&s, barge, QR_MUTE, NULL);
    receive(&s, begin, QR_IGNORE, NULL);
    receive(&s, delta, QR_IGNORE, NULL);
    receive(&s, "{\"type\":\"response.created\",\"response\":{\"id\":\"r2\"}}", QR_BEGIN, NULL);
    receive(&s, delta, QR_IGNORE, NULL);
    receive(&s, done, QR_IGNORE, NULL);
    receive(&s, "{\"type\":\"response.audio.delta\",\"response_id\":\"r2\",\"delta\":\"AQI=\"}", QR_AUDIO, "AQI=");
    receive(&s, "{\"type\":\"response.audio.done\",\"response_id\":\"r2\"}", QR_FINISH, NULL);
    receive(&s, "{\"type\":\"response.audio.delta\",\"response_id\":\"r2\",\"delta\":\"AQI=\"}", QR_IGNORE, NULL);
    receive(&s, "{\"type\":\"response.audio_transcript.done\",\"response_id\":\"r2\",\"transcript\":\"ok\"}", QR_ASSISTANT_TEXT, "ok");
    receive(&s, "{\"type\":\"response.done\",\"response\":{\"id\":\"r2\"}}", QR_IGNORE, NULL);
    receive(&s, "{\"type\":\"conversation.item.input_audio_transcription.completed\",\"transcript\":\"hi\"}", QR_USER_TEXT, "hi");
    receive(&s, "{\"type\":\"conversation.item.input_audio_transcription.failed\"}", QR_TRANSCRIPTION_ERROR, NULL);
    receive(&s, "{\"type\":\"error\",\"error\":{\"code\":\"InvalidApiKey\"}}", QR_AUTH_ERROR, NULL);
    receive(&s, "{\"type\":\"error\",\"error\":{\"code\":\"Throttling\"}}", QR_LIMIT_ERROR, NULL);
    receive(&s, "{\"type\":\"error\",\"error\":{\"event_id\":\"qr_cancel_33\"}}", QR_IGNORE, NULL);
    receive(&s, "{\"type\":\"error\"}", QR_SERVER_ERROR, NULL);
    receive(&s, "{\"type\":\"error\"} trailing", QR_INVALID, NULL);
    receive(&s, "{\"type\":\"error\"", QR_INVALID, NULL);
    receive(&s, "{\"type\":\"error\",\"x\":[[[[[[[[[[[[[[[[[[[[0]]]]]]]]]]]]]]]]]]]]}", QR_INVALID, NULL);
    receive(&s, begin, QR_BEGIN, NULL);
    receive(&s, done, QR_FINISH, NULL);
    receive(&s, barge, QR_MUTE, NULL);
    receive(&s, "{\"type\":\"response.created\",\"response\":{\"id\":\"r3\"}}", QR_BEGIN, NULL);
    receive(&s, "{\"type\":\"response.done\",\"response\":{\"id\":\"r3\",\"status\":\"cancelled\"}}", QR_MUTE, NULL);
}

static void large_event(void)
{
    qr_session_t s = {.phase = QR_READY};
    qr_fragment_t f = {0};
    receive(&s, "{\"type\":\"response.created\",\"response\":{\"id\":\"r1\"}}", QR_BEGIN, NULL);
    int prefix = snprintf(source, sizeof(source), "{\"type\":\"response.audio.delta\",\"response_id\":\"r1\",\"delta\":\"");
    const int n = 64000;
    memset(source + prefix, 'A', n);
    strcpy(source + prefix + n, "\"}");
    const int size = prefix + n + 2;
    for (int i = 0; i < size; i += 4096) {
        int len = size - i < 4096 ? size - i : 4096;
        CHECK(qr_fragment_push(&f, message, 1, true, i, size, source + i, len) ==
              (i + len == size ? QR_COMPLETE : QR_MORE));
    }
    qr_event_t e;
    CHECK(qr_session_receive(&s, message, f.used, &e) == QR_AUDIO);
    CHECK(strlen(e.value) == (size_t)n);
    qr_event_free(&e);
}

int main(void)
{
    transport();
    dns_recovery();
    write_retries();
    fragments();
    update();
    protocol();
    large_event();
    printf("net: %u/%u checks PASS\n", checks, checks);
    return 0;
}

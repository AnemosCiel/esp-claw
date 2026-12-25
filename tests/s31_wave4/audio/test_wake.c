// SPDX-License-Identifier: Apache-2.0
// Exercise the production detector with the S31 ESP-SR interfaces, without
// loading model assets or requiring signal processing hardware.
#include "host.h"
#include <assert.h>
#include <limits.h>
#define asm __asm__
#define DL_LIB_CONVQ_QUEUE_H
typedef void dl_convq_queue_t;
typedef void srmodel_list_t;
typedef unsigned long uLongf;
enum { ESP_ERR_INVALID_CRC = 100, ESP_ERR_INVALID_STATE, ESP_ERR_NOT_FOUND, Z_OK = 0 };
int uncompress(void *, uLongf *, const uint8_t *, unsigned);
srmodel_list_t *get_static_srmodels(void);
srmodel_list_t *srmodel_load(void *);
void esp_srmodel_deinit(srmodel_list_t *);
char *esp_srmodel_filter(srmodel_list_t *, const char *, const char *);
typedef bool portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED false
#define portENTER_CRITICAL(lock) do { assert(!*(lock)); *(lock) = true; } while (0)
#define portEXIT_CRITICAL(lock) do { assert(*(lock)); *(lock) = false; } while (0)
#include "qr_wake.c"

static unsigned checks, pulses, raises, restores, frames, stops;
static bool reject_raise;
static int64_t now;
static float threshold = 0.61f;
static int16_t received[64];
static size_t count, samples;
static wakenet_state_t event;
#define CHECK(expr) do { ++checks; assert(expr); } while (0)

int64_t esp_timer_get_time(void) { return now; }
void qr_indicator_guard_pulse(void) { CHECK(!guard_lock); ++pulses; }
static void clean(model_iface_data_t *data) { (void)data; }
static int raise_threshold(model_iface_data_t *data, float value, int index)
{
    (void)data;
    CHECK(!guard_lock && index == 1 && value > threshold);
    ++raises;
    if (reject_raise) return 0;
    threshold = value;
    return 1;
}
static int restore(model_iface_data_t *data)
{
    (void)data;
    CHECK(!guard_lock);
    ++restores;
    threshold = 0.61f;
    return 1;
}
static float get_threshold(model_iface_data_t *data, int index)
{
    (void)data;
    CHECK(index == 1);
    return threshold;
}
static wakenet_state_t wake(model_iface_data_t *data, int16_t *pcm)
{
    (void)data;
    CHECK(!guard_lock && count + samples <= 64);
    memcpy(received + count, pcm, samples * sizeof(*pcm));
    count += samples;
    ++frames;
    return event;
}
static esp_mn_state_t stop(model_iface_data_t *data, int16_t *pcm)
{
    (void)data;
    (void)pcm;
    ++stops;
    return ESP_MN_STATE_DETECTED;
}
static esp_mn_results_t *result(model_iface_data_t *data)
{
    (void)data;
    static esp_mn_results_t r = {.num = 1, .command_id = {2}};
    return &r;
}

__attribute__((externally_visible)) unsigned test_wake(void)
{
    const esp_wn_iface_t wn = {.clean = clean, .detect = wake, .get_det_threshold = get_threshold,
                              .set_det_threshold = raise_threshold, .reset_det_threshold = restore};
    const esp_mn_iface_t mn = {.clean = clean, .detect = stop, .get_results = result};
    int16_t pcm[16], frame[8];
    for (int i = 0; i < 16; ++i) pcm[i] = i + 1;
    struct qr_wake w = {.wn = &wn, .iface = &mn, .base = threshold, .frame = frame};
    now = INT64_C(9000000000);
    CHECK(qr_guard_threshold(0.61f) == 0.85f);
    CHECK(qr_guard_threshold(0.86f) > 0.93f && qr_guard_threshold(0.99f) == 0.9999f);
    // Non-integral ratios in both directions. Only complete frames run.
    w.frame_size = samples = 5;
    w.chunk = 3;
    for (int i = 0; i < 5; ++i) CHECK(qr_wake_detect(&w, pcm + 3*i, !i, false) == QR_MN_LISTENING);
    CHECK(!w.filled && frames == 3 && count == 15 && !memcmp(pcm, received, 15*sizeof(*pcm)));
    w.frame_size = samples = 3;
    w.chunk = 5;
    count = frames = 0;
    for (int i = 0; i < 3; ++i) CHECK(qr_wake_detect(&w, pcm + 5*i, !i, false) == QR_MN_LISTENING);
    CHECK(!w.filled && frames == 5 && count == 15 && !memcmp(pcm, received, 15*sizeof(*pcm)));
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_LISTENING && w.filled == 2);
    CHECK(!stops && qr_wake_detect(&w, pcm, false, true) == QR_MN_MATCH);
    CHECK(stops == 1 && frames == 6 && !w.filled);

    w.frame_size = samples = w.chunk = 1;
    event = WAKENET_CHANNEL_VERIFIED;
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_LISTENING);
    event = WAKENET_DETECTED;
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_MATCH && !pulses);
    CHECK(qr_wake_guard_set(true, INT_MAX) == 480 && guard_deadline == now + INT64_C(28800000000));
    CHECK(qr_wake_guard_set(true, INT_MIN) == 5 && guard_deadline == now + 300000000);
    CHECK(!raises && qr_wake_detect(&w, pcm, false, false) == QR_MN_LISTENING);
    CHECK(pulses == 1 && raises == 1 && threshold == 0.85f);
    now += 499999;
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_LISTENING && pulses == 1);
    ++now;
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_MATCH && !w.guard.pending);
    CHECK(qr_wake_detect(&w, pcm, true, true) == QR_MN_MATCH && stops == 2);
    CHECK(qr_wake_detect(&w, pcm, true, false) == QR_MN_LISTENING && pulses == 2);
    now += 6000000;
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_MATCH);
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_LISTENING && pulses == 3);
    now += 6000001;
    event = WAKENET_NO_DETECT;
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_LISTENING && !w.guard.pending);
    event = WAKENET_DETECTED;
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_LISTENING && pulses == 4);
    now += 500000;
    CHECK(qr_wake_detect(&w, pcm, true, false) == QR_MN_LISTENING && pulses == 5);
    CHECK(qr_wake_guard_set(true, 30) == 30);
    now += 500000;
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_LISTENING && pulses == 6);
    now = guard_deadline;
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_MATCH && !w.guard.pending);
    CHECK(restores == 1 && raises == 1 && threshold == w.base);
    CHECK(qr_wake_guard_set(true, 60) == 60);
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_LISTENING && pulses == 7);
    CHECK(!qr_wake_guard_set(false, INT_MAX) && !guard_deadline);
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_MATCH && !w.guard.pending);
    CHECK(restores == 2 && raises == 2 && threshold == w.base);
    reject_raise = true;
    CHECK(qr_wake_guard_set(true, 5) == 5);
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_LISTENING && pulses == 8);
    CHECK(raises == 3 && threshold == w.base);
    reject_raise = false;
    now += 500000;
    CHECK(qr_wake_detect(&w, pcm, false, false) == QR_MN_MATCH && raises == 3);
    now += 500000;
    event = WAKENET_NO_DETECT;
    CHECK(qr_wake_detect(&w, pcm, true, false) == QR_MN_LISTENING);
    CHECK(raises == 4 && threshold == 0.85f);
    return checks;
}

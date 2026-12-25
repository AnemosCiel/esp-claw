// SPDX-License-Identifier: Apache-2.0
#include "qr_wake.h"
#include "qr_wake_filter.h"
#include "qr_wake_words.h"

#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "model_path.h"
#include "zlib.h"
#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include "esp_timer.h"
#include "esp_wn_models.h"
#include "freertos/FreeRTOS.h"
#include "qr_indicator.h"
#include "qr_wake_guard.h"
#endif

static const char *TAG = "qr_wake";
extern const uint8_t wake_start[] asm("_binary_qr_mn7_z_start");
extern const uint8_t wake_end[] asm("_binary_qr_mn7_z_end");

#if defined(S31_WAVE4) && S31_WAVE4 == 1
enum { MAX_MODEL_BYTES = 4 * 1024 * 1024 };
#else
enum { MAX_MODEL_BYTES = 3 * 1024 * 1024 };
#endif

struct qr_wake {
    void *image;
    srmodel_list_t *models;
    const esp_mn_iface_t *iface;
    model_iface_data_t *data;
    size_t chunk;
    qr_wake_filter_t filter;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    const esp_wn_iface_t *wn;
    model_iface_data_t *wn_data;
    int16_t *frame;
    size_t frame_size, filled;
    bool interrupt, raised;
    float base;
    int64_t log_at, retry_at;
    qr_wake_guard_t guard;
#endif
};

#if defined(S31_WAVE4) && S31_WAVE4 == 1
static portMUX_TYPE guard_lock = portMUX_INITIALIZER_UNLOCKED;
static int64_t guard_deadline;

int qr_wake_guard_set(bool strict, int minutes)
{
    int duration = qr_guard_minutes(strict, minutes);
    int64_t until = strict ? esp_timer_get_time() + duration * INT64_C(60000000) : 0;
    portENTER_CRITICAL(&guard_lock);
    guard_deadline = until;
    portEXIT_CRITICAL(&guard_lock);
    return duration;
}

static esp_err_t load_sophia(qr_wake_handle_t w)
{
    char *name = esp_srmodel_filter(w->models, "wn10_sophia", NULL);
    w->wn = name ? esp_wn_handle_from_name(name) : NULL;
    ESP_RETURN_ON_FALSE(w->wn, ESP_ERR_NOT_FOUND, TAG, "WakeNet10 Sophia");
    // Single-channel PSRAM mode per the ESP32-S31 esp_wn_iface.h contract.
    w->wn_data = w->wn->create(name, DET_MODE_95);
    ESP_RETURN_ON_FALSE(w->wn_data, ESP_ERR_NO_MEM, TAG, "WakeNet10 instance");
    int n = w->wn->get_samp_chunksize(w->wn_data);
    ESP_RETURN_ON_FALSE(w->wn->get_samp_rate(w->wn_data) == 16000 &&
                        w->wn->get_channel_num(w->wn_data) == 1 && n > 0 && n <= 1024,
                        ESP_ERR_INVALID_SIZE, TAG, "WakeNet10 PCM format");
    w->frame_size = n;
    w->frame = heap_caps_aligned_alloc(16, n * sizeof(*w->frame), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(w->frame, ESP_ERR_NO_MEM, TAG, "WakeNet10 frame");
    w->base = w->wn->get_det_threshold(w->wn_data, 1);
    ESP_LOGI(TAG, "offline %s frame=%d threshold=%.4f; MN7 frame=%u stop: %s / %s / %s",
             name, n, (double)w->base, (unsigned)w->chunk, qr_wake_words[0].syllables,
             qr_wake_words[1].syllables, qr_wake_words[2].syllables);
    return ESP_OK;
}

static void sync_guard(qr_wake_handle_t w, int64_t now, bool reset)
{
    portENTER_CRITICAL(&guard_lock);
    int64_t deadline = guard_deadline;
    portEXIT_CRITICAL(&guard_lock);
    qr_guard_sync(&w->guard, deadline, now, reset);
    bool strict = w->guard.until_us != 0;
    if (strict == w->raised) {
        w->retry_at = 0;
        return;
    }
    if (now < w->retry_at) return;
    int ok = strict ? w->wn->set_det_threshold(w->wn_data, qr_guard_threshold(w->base), 1)
                    : w->wn->reset_det_threshold(w->wn_data);
    if (ok) w->raised = strict;
    // Keep the confirmation window live even if an SDK call fails, without
    // retrying and printing errors at the PCM frame rate.
    w->retry_at = ok ? 0 : now + 1000000;
    ESP_LOGI(TAG, "Sophia guard=%s threshold=%.4f applied=%d", strict ? "strict" : "normal",
             (double)w->wn->get_det_threshold(w->wn_data, 1), ok);
}

static qr_mn_result_t standby(qr_wake_handle_t w, const int16_t *mono, int64_t now)
{
    qr_wake_filter_feed(&w->filter, mono, w->chunk);
    if (now >= w->log_at) {
        qr_wake_decision_t levels = qr_wake_decide(&w->filter, 0.0f);
        ESP_LOGI(TAG, "standby_timeout bg=%u recent=%u guard=%s threshold=%.4f",
                 levels.background, levels.recent, w->guard.until_us ? "strict" : "normal",
                 (double)w->wn->get_det_threshold(w->wn_data, 1));
        w->log_at = now + 6000000;
    }
    // Keep the capture ring on MN7's native cadence. The two model frame
    // sizes need not divide each other, and the worker never waits for PCM.
    for (size_t left = w->chunk; left;) {
        size_t take = w->frame_size - w->filled;
        if (take > left) take = left;
        memcpy(w->frame + w->filled, mono, take * sizeof(*mono));
        w->filled += take;
        left -= take;
        mono += take;
        if (w->filled != w->frame_size) break;
        w->filled = 0;
        if (w->wn->detect(w->wn_data, w->frame) != WAKENET_DETECTED) continue;
        now = esp_timer_get_time();
        sync_guard(w, now, false);
        qr_guard_hit_t hit = qr_guard_hit(&w->guard, now);
        static const char *const events[] = {"single", "first", "debounce", "confirmed"};
        ESP_LOGI(TAG, "Sophia hit=%s guard=%s threshold=%.4f", events[hit],
                 w->guard.until_us ? "strict" : "normal",
                 (double)w->wn->get_det_threshold(w->wn_data, 1));
        if (hit == QR_GUARD_NORMAL || hit == QR_GUARD_CONFIRMED) return QR_MN_MATCH;
        if (hit == QR_GUARD_FIRST) qr_indicator_guard_pulse();
    }
    return QR_MN_LISTENING;
}
#endif

static esp_err_t load_model(qr_wake_handle_t w, size_t *chunk)
{
    uint32_t sizes[2];
    size_t bytes = wake_end - wake_start;
    ESP_RETURN_ON_FALSE(bytes > sizeof(sizes), ESP_ERR_INVALID_SIZE, TAG, "model header");
    memcpy(sizes, wake_start, sizeof(sizes));
    ESP_RETURN_ON_FALSE(sizes[0] && sizes[0] <= MAX_MODEL_BYTES && sizes[1] &&
                        sizes[1] <= bytes - sizeof(sizes), ESP_ERR_INVALID_SIZE, TAG, "model size");
    w->image = heap_caps_aligned_alloc(16, sizes[0], MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(w->image, ESP_ERR_NO_MEM, TAG, "model PSRAM");
    uLongf length = sizes[0];
    int status = uncompress(w->image, &length, wake_start + sizeof(sizes), sizes[1]);
    ESP_RETURN_ON_FALSE(status == Z_OK && length == sizes[0], ESP_ERR_INVALID_CRC, TAG, "model inflate");

    // srmodel_load borrows the decompressed image and owns the singleton registry.
    ESP_RETURN_ON_FALSE(!get_static_srmodels(), ESP_ERR_INVALID_STATE, TAG, "ESP-SR already in use");
    w->models = srmodel_load(w->image);
    char *name = w->models ? esp_srmodel_filter(w->models, "mn7_cn", NULL) : NULL;
    w->iface = name ? esp_mn_handle_from_name(name) : NULL;
    ESP_RETURN_ON_FALSE(w->iface, ESP_ERR_NOT_FOUND, TAG, "MultiNet7 Chinese");
    w->data = w->iface->create(name, 6000);
    ESP_RETURN_ON_FALSE(w->data, ESP_ERR_NO_MEM, TAG, "MultiNet7 instance");
    int samples = w->iface->get_samp_chunksize(w->data);
    ESP_RETURN_ON_FALSE(w->iface->get_samp_rate(w->data) == 16000 && samples > 0 && samples <= 1024,
                        ESP_ERR_INVALID_SIZE, TAG, "MultiNet7 PCM format");
    // MN7 create/destroy own the global registry used to resolve recognition
    // results. Updating a private phrase list leaves those lookups stale.
    ESP_RETURN_ON_ERROR(esp_mn_commands_clear(), TAG, "wake registry");
    for (int i = 0; i < QR_WAKE_WORD_COUNT; ++i) {
        ESP_RETURN_ON_ERROR(esp_mn_commands_add(qr_wake_words[i].id, qr_wake_words[i].syllables),
                            TAG, "wake syllables");
    }
    for (int i = 0; i < QR_WAKE_WORD_COUNT; ++i) {
        esp_mn_phrase_t *phrase = esp_mn_commands_get_from_string(qr_wake_words[i].syllables);
        ESP_RETURN_ON_FALSE(phrase && phrase->command_id == qr_wake_words[i].id &&
                            esp_mn_commands_get_from_index(i) == phrase,
                            ESP_ERR_INVALID_STATE, TAG, "wake phrase or ID mismatch");
    }
    ESP_RETURN_ON_FALSE(!esp_mn_commands_get_from_index(QR_WAKE_WORD_COUNT),
                        ESP_ERR_INVALID_STATE, TAG, "unexpected wake phrase");
    // Unlike the raw model method, the registry API returns NULL on success.
    ESP_RETURN_ON_FALSE(!esp_mn_commands_update(), ESP_ERR_INVALID_STATE, TAG, "wake grammar");
    *chunk = samples;
    w->chunk = samples;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    return load_sophia(w);
#else
    ESP_LOGI(TAG, "offline MultiNet7 wake: %s; stop: %s / %s / %s, 16kHz frame=%d",
             qr_wake_words[0].syllables, qr_wake_words[1].syllables,
             qr_wake_words[2].syllables, qr_wake_words[3].syllables, samples);
    return ESP_OK;
#endif
}

esp_err_t qr_wake_open(qr_wake_handle_t *out, size_t *chunk)
{
    qr_wake_handle_t w = calloc(1, sizeof(*w));
    if (!w) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = load_model(w, chunk);
    if (err != ESP_OK) {
        qr_wake_close(w);
        return err;
    }
    *out = w;
    return ESP_OK;
}

qr_mn_result_t qr_wake_detect(qr_wake_handle_t w, int16_t *mono, bool reset, bool interrupt)
{
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    int64_t now = esp_timer_get_time();
    reset = reset || interrupt != w->interrupt;
    if (reset) {
        w->interrupt = interrupt;
        w->filled = 0;
        w->log_at = now + 6000000;
        w->filter = (qr_wake_filter_t){0};
        if (interrupt) w->iface->clean(w->data);
        else w->wn->clean(w->wn_data);
    }
    sync_guard(w, now, reset);
    if (!interrupt) return standby(w, mono, now);
#else
    if (reset) {
        w->iface->clean(w->data);
        w->filter = (qr_wake_filter_t){0};
    }
    // Keep acoustic history across periodic MN timeouts, never across epochs.
    if (!interrupt) qr_wake_filter_feed(&w->filter, mono, w->chunk);
#endif
    esp_mn_state_t state = w->iface->detect(w->data, mono);
    if (state == ESP_MN_STATE_DETECTING) {
        return QR_MN_LISTENING;
    }
    esp_mn_results_t *result = state == ESP_MN_STATE_DETECTED ? w->iface->get_results(w->data) : NULL;
    qr_mn_result_t outcome = state == ESP_MN_STATE_TIMEOUT ? QR_MN_TIMEOUT : QR_MN_EMPTY;
    if (result && result->num > 0) {
        outcome = qr_wake_matches(result->num, result->command_id, interrupt) ? QR_MN_MATCH : QR_MN_OTHER;
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        if (outcome == QR_MN_OTHER) {
            ESP_LOGI(TAG, "mn_other command_id=%d score=%.4f interrupt=%u",
                     result->command_id[0], (double)result->prob[0], (unsigned)interrupt);
        }
#else
        if (!interrupt && outcome == QR_MN_MATCH) {
            float score = result->prob[0];
            qr_wake_decision_t d = qr_wake_decide(&w->filter, score);
            if (!d.accepted) outcome = QR_MN_OTHER;
            ESP_LOGI(TAG, "candidate score=%.4f bg=%u recent=%u threshold_pct=%u accepted=%u",
                     (double)score, d.background, d.recent, d.threshold_pct, (unsigned)d.accepted);
        }
#endif
    }
    w->iface->clean(w->data);
    return outcome;
}

void qr_wake_close(qr_wake_handle_t w)
{
    if (w) {
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        if (w->wn_data) w->wn->destroy(w->wn_data);
        heap_caps_free(w->frame);
#endif
        if (w->data) {
            w->iface->destroy(w->data);
        }
        if (w->models) {
            esp_srmodel_deinit(w->models);
        }
        heap_caps_free(w->image);
        free(w);
    }
}

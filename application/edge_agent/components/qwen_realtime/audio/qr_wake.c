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

static const char *TAG = "qr_wake";
extern const uint8_t wake_start[] asm("_binary_qr_mn7_z_start");
extern const uint8_t wake_end[] asm("_binary_qr_mn7_z_end");

enum { MAX_MODEL_BYTES = 3 * 1024 * 1024 };

struct qr_wake {
    void *image;
    srmodel_list_t *models;
    const esp_mn_iface_t *iface;
    model_iface_data_t *data;
    size_t chunk;
    qr_wake_filter_t filter;
};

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
    ESP_LOGI(TAG, "offline MultiNet7 wake: %s; stop: %s / %s / %s, 16kHz frame=%d",
             qr_wake_words[0].syllables, qr_wake_words[1].syllables,
             qr_wake_words[2].syllables, qr_wake_words[3].syllables, samples);
    return ESP_OK;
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
    if (reset) {
        w->iface->clean(w->data);
        w->filter = (qr_wake_filter_t){0};
    }
    // Keep acoustic history across periodic MN timeouts, never across epochs.
    if (!interrupt) qr_wake_filter_feed(&w->filter, mono, w->chunk);
    esp_mn_state_t state = w->iface->detect(w->data, mono);
    if (state == ESP_MN_STATE_DETECTING) {
        return QR_MN_LISTENING;
    }
    esp_mn_results_t *result = state == ESP_MN_STATE_DETECTED ? w->iface->get_results(w->data) : NULL;
    qr_mn_result_t outcome = state == ESP_MN_STATE_TIMEOUT ? QR_MN_TIMEOUT : QR_MN_EMPTY;
    if (result && result->num > 0) {
        outcome = qr_wake_matches(result->num, result->command_id, interrupt) ? QR_MN_MATCH : QR_MN_OTHER;
        if (!interrupt && outcome == QR_MN_MATCH) {
            float score = result->prob[0];
            qr_wake_decision_t d = qr_wake_decide(&w->filter, score);
            if (!d.accepted) outcome = QR_MN_OTHER;
            ESP_LOGI(TAG, "candidate score=%.4f bg=%u recent=%u threshold_pct=%u accepted=%u",
                     (double)score, d.background, d.recent, d.threshold_pct, (unsigned)d.accepted);
        }
#if defined(S31_WAVE4) && S31_WAVE4 == 1
        if (outcome == QR_MN_OTHER) {
            ESP_LOGI(TAG, "mn_other command_id=%d score=%.4f interrupt=%u",
                     result->command_id[0], (double)result->prob[0], (unsigned)interrupt);
        }
#endif
    }
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    if (!interrupt && outcome == QR_MN_TIMEOUT) {
        // Read the existing amplitude windows without resetting their history.
        qr_wake_decision_t levels = qr_wake_decide(&w->filter, 0.0f);
        ESP_LOGI(TAG, "standby_timeout bg=%u recent=%u", levels.background, levels.recent);
    }
#endif
    w->iface->clean(w->data);
    return outcome;
}

void qr_wake_close(qr_wake_handle_t w)
{
    if (w) {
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

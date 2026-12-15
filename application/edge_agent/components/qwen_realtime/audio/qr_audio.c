// SPDX-License-Identifier: Apache-2.0
#include "qr_audio.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include "esp_afe_aec.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "qr_audio_board.h"
#include "qr_audio_dsp.h"
#include "sdkconfig.h"

static const char *TAG = "qr_audio";

enum {
    CLOUD_BLOCK = QR_DMA_FRAMES * 3 / 2,
    PLAYBACK_CAPACITY = QR_CLOUD_RATE * 12,
    REFERENCE_DELAY = QR_CODEC_RATE * CONFIG_QR_AEC_DELAY_MS / 1000,
    UPLINK_CAPACITY = QR_AUDIO_FRAME_SAMPLES * 8,
    AFE_MAX_CHUNK = 1024,
    DRAIN_BLOCKS = QR_DMA_DESCRIPTORS + 1,
    ECHO_HOLD_US = 160000,
    MIC_PRIORITY = 15,
    PLAY_PRIORITY = 16,
};

_Static_assert(QR_PREBUFFER_SAMPLES % CLOUD_BLOCK == 0 && (size_t)QR_PREBUFFER_SAMPLES <= PLAYBACK_CAPACITY,
               "Playback prebuffer must fit the ring and contain whole DMA blocks");

struct qr_audio {
    qr_audio_board_t board;
    afe_aec_handle_t *aec;
    size_t feed_frames;
    int16_t *mr;       // Only the capture worker touches interleaved microphone/reference PCM.
    int16_t *clean;    // One aligned AEC output block, in internal RAM.
    int16_t *capture;  // The capture worker assembles 32 ms frames.
    int16_t *cloud;    // The playback worker owns these three staging buffers.
    int16_t *mono;
    int16_t *stereo;

    // This mutex protects all queues, PA control, epochs, readiness and counters.
    // Never hold it over I2S, AFE, network I/O or waits for another task.
    SemaphoreHandle_t lock;
    SemaphoreHandle_t available;
    qr_pcm_ring_t uplink;
    qr_pcm_ring_t ref;
    qr_jitter_t jitter;
    bool ready;
    uint32_t session;
    uint32_t playback_epoch;
    uint32_t dropped;
    uint32_t overflows;
    unsigned mute_blocks;
    unsigned pa_tail;
    int64_t far_until;
    int64_t last_delta_us;
    int64_t max_gap_us;
    int64_t last_uplink_read_us;
    int64_t max_uplink_read_gap_us;

    qr_audio_health_t health;
    atomic_bool stopping;
    atomic_uint workers;
};

bool qr_audio_faulted(qr_audio_handle_t a)
{
    return !a || atomic_load(&a->health.faults) != 0;
}

static void record_health(qr_audio_handle_t a, qr_health_path_t path, esp_err_t result)
{
    static const char *const paths[QR_HEALTH_PATHS] = {"I2S read", "AEC output", "I2S write"};
    if (qr_health_update(&a->health, path, result == ESP_OK)) {
        if (result == ESP_OK) {
            ESP_LOGI(TAG, "%s recovered", paths[path]);
        } else {
            ESP_LOGE(TAG, "%s failed repeatedly: %s", paths[path], esp_err_to_name(result));
        }
    }
}

static void reset_reference(qr_audio_handle_t a)
{
    qr_pcm_clear(&a->ref);
    memset(a->ref.pcm, 0, REFERENCE_DELAY * sizeof(int16_t));
    a->ref.count = REFERENCE_DELAY;
    a->far_until = 0;
}

// Muting the physical output is immediate. A silenced DMA revolution also prevents
// a late write, already in flight at interruption, from leaking into the next turn.
static void interrupt_locked(qr_audio_handle_t a)
{
    ++a->playback_epoch;
    a->mute_blocks = DRAIN_BLOCKS;
    a->pa_tail = 0;
    a->last_delta_us = 0;
    qr_audio_board_amp(&a->board, false);
    qr_jitter_reset(&a->jitter);
    reset_reference(a);
}

void qr_audio_interrupt(qr_audio_handle_t a)
{
    if (!a) {
        return;
    }
    xSemaphoreTake(a->lock, portMAX_DELAY);
    interrupt_locked(a);
    xSemaphoreGive(a->lock);
}

void qr_audio_set_ready(qr_audio_handle_t a, bool ready)
{
    if (!a) {
        return;
    }
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (a->ready != ready) {
        a->ready = ready;
        ++a->session;
        a->last_uplink_read_us = 0;
        qr_pcm_clear(&a->uplink);
        if (!ready) {
            interrupt_locked(a);
        }
    }
    xSemaphoreGive(a->lock);
    if (!ready) {
        xSemaphoreGive(a->available);
    }
}

bool qr_audio_read(qr_audio_handle_t a, int16_t *pcm, size_t samples, uint32_t timeout_ms)
{
    if (!a || !pcm || samples != QR_AUDIO_FRAME_SAMPLES) {
        return false;
    }
    TickType_t start = xTaskGetTickCount();
    TickType_t limit = pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        xSemaphoreTake(a->lock, portMAX_DELAY);
        bool ready = a->ready;
        bool got = ready && a->uplink.count >= samples &&
                   qr_pcm_read(&a->uplink, pcm, samples) == samples;
        if (got) {
            int64_t now = esp_timer_get_time();
            if (a->last_uplink_read_us && now - a->last_uplink_read_us > a->max_uplink_read_gap_us) {
                a->max_uplink_read_gap_us = now - a->last_uplink_read_us;
            }
            a->last_uplink_read_us = now;
        }
        xSemaphoreGive(a->lock);
        if (got || !ready) {
            return got;
        }
        TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= limit || xSemaphoreTake(a->available, limit - elapsed) != pdTRUE) {
            return false;
        }
    }
}

bool qr_audio_write(qr_audio_handle_t a, const int16_t *pcm, size_t samples)
{
    if (!a || !pcm || !samples) {
        return false;
    }
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(a->lock, portMAX_DELAY);
    bool accepted = a->ready && qr_jitter_push(&a->jitter, pcm, samples);
    if (accepted) {
        if (a->last_delta_us && now - a->last_delta_us > a->max_gap_us) {
            a->max_gap_us = now - a->last_delta_us;
        }
        a->last_delta_us = now;
    } else if (a->ready) {
        ++a->overflows;
    }
    xSemaphoreGive(a->lock);
    return accepted;
}

void qr_audio_finish(qr_audio_handle_t a)
{
    if (!a) {
        return;
    }
    xSemaphoreTake(a->lock, portMAX_DELAY);
    a->jitter.finished = true;
    a->last_delta_us = 0;
    uint32_t underflow = a->jitter.underflows;
    uint32_t overflows = a->overflows;
    uint32_t dropped = a->dropped;
    int64_t gap = a->max_gap_us;
    int64_t read_gap = a->max_uplink_read_gap_us;
    xSemaphoreGive(a->lock);
    ESP_LOGI(TAG, "max audio delta gap=%" PRId64 "ms playback underflow=%" PRIu32
             " overflow=%" PRIu32 " uplink dropped=%" PRIu32 " max uplink read gap=%" PRId64 "ms",
             gap / 1000, underflow, overflows, dropped, read_gap / 1000);
}

static void worker_exit(qr_audio_handle_t a)
{
    // Last use of a. The owner may free it as soon as all worker counts reach zero.
    atomic_fetch_sub(&a->workers, 1);
    vTaskDelete(NULL);
}

static void mic_task(void *arg)
{
    qr_audio_handle_t a = arg;
    size_t pending = 0;
    uint32_t session = 0;
    while (!atomic_load(&a->stopping)) {
        xSemaphoreTake(a->lock, portMAX_DELAY);
        if (session != a->session) {
            session = a->session;
            pending = 0;
        }
        xSemaphoreGive(a->lock);

        esp_err_t err = qr_audio_board_read(&a->board, a->mr, a->feed_frames);
        record_health(a, QR_HEALTH_MIC, err);
        if (err != ESP_OK) {
            pending = 0;
            vTaskDelay(pdMS_TO_TICKS(20) + 1);
            continue;
        }
        xSemaphoreTake(a->lock, portMAX_DELAY);
        if (!a->ready || session != a->session) {
            xSemaphoreGive(a->lock);
            continue;
        }
        // Keep the physical mic in the left slot. Replace only the unused right slot.
        qr_ref_read(&a->ref, a->mr, a->feed_frames);
        xSemaphoreGive(a->lock);

        // The standalone FD AEC processes exactly one frame, without model loading
        // or a second asynchronous feed/fetch queue.
        size_t bytes = afe_aec_process(a->aec, a->mr, a->clean);
        bool valid = bytes == a->feed_frames * sizeof(*a->clean);
        record_health(a, QR_HEALTH_AEC, valid ? ESP_OK : ESP_ERR_INVALID_SIZE);
        if (!valid) {
            pending = 0;
            vTaskDelay(1);
            continue;
        }
        const int64_t now = esp_timer_get_time();
        xSemaphoreTake(a->lock, portMAX_DELAY);
        if (!a->ready || session != a->session) {
            xSemaphoreGive(a->lock);
            continue;
        }
        size_t src = 0;
        size_t count = a->feed_frames;
        while (src < count) {
            size_t part = QR_AUDIO_FRAME_SAMPLES - pending;
            if (part > count - src) {
                part = count - src;
            }
            memcpy(a->capture + pending, a->clean + src, part * sizeof(int16_t));
            pending += part;
            src += part;
            if (pending == QR_AUDIO_FRAME_SAMPLES) {
                // Suppress only low-level residuals during far-end activity. Preserve
                // frame cadence and loud near-end speech for server VAD / barge-in.
                if (now < a->far_until &&
                    !qr_above_threshold(a->capture, pending, CONFIG_QR_AEC_RESIDUAL_THRESHOLD)) {
                    memset(a->capture, 0, pending * sizeof(int16_t));
                }
                if (qr_frame_push(&a->uplink, a->capture, pending, &a->dropped)) {
                    xSemaphoreGive(a->available);
                }
                pending = 0;
            }
        }
        xSemaphoreGive(a->lock);
    }
    worker_exit(a);
}

typedef struct {
    qr_resampler_t filter;
    uint32_t epoch;
    bool flush;
    bool active;
} playback_t;

static bool prepare_playback(qr_audio_handle_t a, playback_t *p)
{
    size_t count = 0;
    bool end = false;
    xSemaphoreTake(a->lock, portMAX_DELAY);
    if (p->epoch != a->playback_epoch) {
        memset(p, 0, sizeof(*p));
        p->epoch = a->playback_epoch;
    }
    if (a->ready && !a->mute_blocks && !p->flush) {
        count = qr_jitter_pull(&a->jitter, a->cloud, CLOUD_BLOCK, &end);
    }
    xSemaphoreGive(a->lock);

    bool sound = count || p->flush || (p->active && end);
    if (sound) {
        // One final block of zeros flushes a full or nearly full FIR tail.
        memset(a->cloud + count, 0, (CLOUD_BLOCK - count) * sizeof(int16_t));
        qr_resample_24_to_16(&p->filter, a->cloud, CLOUD_BLOCK, a->mono, CONFIG_QR_PLAYBACK_GAIN_PERCENT);
        p->flush = end && CLOUD_BLOCK - count < QR_FIR_TAPS;
        p->active = count && !end;
    } else {
        memset(a->mono, 0, QR_DMA_FRAMES * sizeof(int16_t));
    }
    for (size_t i = 0; i < QR_DMA_FRAMES; ++i) {
        a->stereo[2 * i] = a->stereo[2 * i + 1] = a->mono[i];
    }
    return sound;
}

static void playback_task(void *arg)
{
    qr_audio_handle_t a = arg;
    playback_t state = {0};
    while (!atomic_load(&a->stopping)) {
        bool sound = prepare_playback(a, &state);
        // I2S, including continuous silence, is the only playback clock.
        esp_err_t err = qr_audio_board_write(&a->board, a->stereo);
        xSemaphoreTake(a->lock, portMAX_DELAY);
        if (err != ESP_OK) {
            interrupt_locked(a);
        } else if (state.epoch == a->playback_epoch) {
            if (a->mute_blocks) {
                --a->mute_blocks;
            }
            if (sound && !a->pa_tail && qr_audio_board_amp(&a->board, true) != ESP_OK) {
                interrupt_locked(a);
            } else {
                if (sound) {
                    a->pa_tail = DRAIN_BLOCKS;
                } else if (a->pa_tail && !--a->pa_tail) {
                    qr_audio_board_amp(&a->board, false);
                }
                if (a->ready) {
                    // The reference is exactly the scaled mono PCM duplicated to the DAC.
                    qr_ref_write(&a->ref, a->mono, QR_DMA_FRAMES, a->ref.capacity);
                    if (qr_above_threshold(a->mono, QR_DMA_FRAMES, 32)) {
                        a->far_until = esp_timer_get_time() + ECHO_HOLD_US + CONFIG_QR_AEC_DELAY_MS * 1000;
                    }
                }
            }
        }
        xSemaphoreGive(a->lock);
        record_health(a, QR_HEALTH_PLAYBACK, err);
        if (err != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(20) + 1);
        }
    }
    worker_exit(a);
}

static esp_err_t create_afe(qr_audio_handle_t a)
{
    a->aec = afe_aec_create("MR", 4, AFE_TYPE_FD, AFE_MODE_LOW_COST);
    ESP_RETURN_ON_FALSE(a->aec && a->aec->handle && a->aec->data, ESP_ERR_NO_MEM, TAG, "AFE AEC");
    int feed = afe_aec_get_chunksize(a->aec);
    ESP_RETURN_ON_FALSE(a->aec->mode == AEC_MODE_FD_LOW_COST && feed > 0 && feed <= AFE_MAX_CHUNK,
                        ESP_ERR_INVALID_SIZE, TAG, "AFE AEC format");
    a->feed_frames = feed;
    ESP_LOGI(TAG, "MR FD AEC frame=%d delay=%dms", feed, CONFIG_QR_AEC_DELAY_MS);
    return ESP_OK;
}

static int16_t *internal_pcm(size_t samples)
{
    return heap_caps_aligned_alloc(16, samples * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static bool allocate_ring(qr_pcm_ring_t *ring, size_t samples)
{
    ring->capacity = samples;
    ring->pcm = heap_caps_malloc(samples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return ring->pcm != NULL;
}

static bool launch(qr_audio_handle_t a, TaskFunction_t fn, const char *name, uint32_t stack, unsigned priority)
{
    atomic_fetch_add(&a->workers, 1);
    if (xTaskCreate(fn, name, stack, a, priority, NULL) != pdPASS) {
        atomic_fetch_sub(&a->workers, 1);
        return false;
    }
    return true;
}

static esp_err_t initialize(qr_audio_handle_t a)
{
    a->lock = xSemaphoreCreateMutex();
    a->available = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(a->lock && a->available, ESP_ERR_NO_MEM, TAG, "audio semaphores");
    ESP_RETURN_ON_ERROR(create_afe(a), TAG, "AFE");
    a->mr = internal_pcm(a->feed_frames * 2);
    a->clean = internal_pcm(a->feed_frames);
    a->capture = internal_pcm(QR_AUDIO_FRAME_SAMPLES);
    a->cloud = internal_pcm(CLOUD_BLOCK);
    a->mono = internal_pcm(QR_DMA_FRAMES);
    a->stereo = internal_pcm(QR_DMA_FRAMES * 2);
    ESP_RETURN_ON_FALSE(a->mr && a->clean && a->capture && a->cloud && a->mono && a->stereo &&
                        allocate_ring(&a->uplink, UPLINK_CAPACITY) &&
                        allocate_ring(&a->ref, REFERENCE_DELAY + a->feed_frames + QR_DMA_FRAMES) &&
                        allocate_ring(&a->jitter.ring, PLAYBACK_CAPACITY), ESP_ERR_NO_MEM, TAG, "PCM buffers");
    a->jitter.prebuffer = QR_PREBUFFER_SAMPLES;
    reset_reference(a);
    ESP_RETURN_ON_ERROR(qr_audio_board_open(&a->board, a->stereo), TAG, "board");
    a->mute_blocks = DRAIN_BLOCKS;
    ESP_RETURN_ON_FALSE(launch(a, playback_task, "qr_play", 4096, PLAY_PRIORITY) &&
                        launch(a, mic_task, "qr_mic", 6144, MIC_PRIORITY), ESP_ERR_NO_MEM, TAG, "audio tasks");
    return ESP_OK;
}

esp_err_t qr_audio_start(qr_audio_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    qr_audio_handle_t a = heap_caps_calloc(1, sizeof(*a), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!a) {
        return ESP_ERR_NO_MEM;
    }
    atomic_init(&a->health.faults, 0);
    atomic_init(&a->workers, 0);
    atomic_init(&a->stopping, false);
    esp_err_t err = initialize(a);
    if (err != ESP_OK) {
        qr_audio_stop(a);
        return err;
    }
    *out = a;
    return ESP_OK;
}

void qr_audio_stop(qr_audio_handle_t a)
{
    if (!a) {
        return;
    }
    atomic_store(&a->stopping, true);
    if (a->lock && a->available) {
        qr_audio_set_ready(a, false);
    }
    while (atomic_load(&a->workers)) {
        vTaskDelay(1);
    }
    qr_audio_board_close(&a->board);
    if (a->aec) {
        afe_aec_destroy(a->aec);
    }
    heap_caps_free(a->mr);
    heap_caps_free(a->clean);
    heap_caps_free(a->capture);
    heap_caps_free(a->cloud);
    heap_caps_free(a->mono);
    heap_caps_free(a->stereo);
    heap_caps_free(a->uplink.pcm);
    heap_caps_free(a->ref.pcm);
    heap_caps_free(a->jitter.ring.pcm);
    if (a->available) {
        vSemaphoreDelete(a->available);
    }
    if (a->lock) {
        vSemaphoreDelete(a->lock);
    }
    heap_caps_free(a);
}

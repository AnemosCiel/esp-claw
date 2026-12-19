// SPDX-License-Identifier: Apache-2.0
#include "w1_audio.h"

#include <string.h>
#include "esp_attr.h"
#include "esp_bit_defs.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "qr_audio_board.h"
#include "qr_audio_dsp.h"
#include "w1_log.h"

enum {
    TX = 0, RX = 1,
    BLOCK_MS = 1000 * QR_DMA_FRAMES / QR_CODEC_RATE,
    QUEUE = QR_DMA_DESCRIPTORS - 1, // IDF 6.1.1 i2s_common.c, DMA message queue
    REF_BLOCKS = 80 / BLOCK_MS,      // production CONFIG_QR_AEC_DELAY_MS
    MAX_GAP_US = 32000,
    RUN = BIT0, STOP = BIT1, DONE = BIT2, TX_EXIT = BIT3, RX_EXIT = BIT4,
};
_Static_assert(BLOCK_MS == 16 && QUEUE == 5 && REF_BLOCKS == 5, "recheck timing model");

typedef struct {
    unsigned eof, serviced, irq_gap, task_gap, peak_pending, overflow;
} interval_t;

typedef struct {
    interval_t side[2];
    unsigned start, tx_zero, tx_bad, ref_bad, io_bad, desc_bad, ref_blk, dma_blk, skew;
} sample_t;

typedef struct {
    unsigned last_irq, last_service, pending, sequence;
    const void *desc[QR_DMA_DESCRIPTORS];
} stream_t;

static qr_audio_board_t board;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
// Internal RAM only. The callback never touches the worker stacks or the reference ring.
static DRAM_ATTR stream_t stream[2];
static DRAM_ATTR sample_t window;
static DRAM_ATTR bool measuring;
static bool failed;
static esp_err_t startup;
static StaticEventGroup_t event_storage;
static EventGroupHandle_t events;
static StaticSemaphore_t ref_storage;
static SemaphoreHandle_t ref_lock;
static int16_t delay[(REF_BLOCKS + 2) * QR_DMA_FRAMES];
static qr_pcm_ring_t ref = {
    .pcm = delay,
    .capacity = sizeof(delay) / sizeof(delay[0]),
    .count = REF_BLOCKS * QR_DMA_FRAMES,
};
static int16_t mono[QR_DMA_FRAMES], playback[2 * QR_DMA_FRAMES], capture[2 * QR_DMA_FRAMES];

static inline __attribute__((always_inline)) unsigned maximum(unsigned a, unsigned b)
{
    return a > b ? a : b;
}

// Nonzero, block-specific and deterministic even if an entire DMA ring is skipped.
static inline __attribute__((always_inline)) int16_t stimulus(unsigned block, unsigned i)
{
    unsigned x = (block * QR_DMA_FRAMES + i) * 2654435761u;
    return (int16_t)(1 + ((x ^ (x >> 16)) & 0x1fffu));
}

static bool IRAM_ATTR eof_callback(i2s_chan_handle_t chan, i2s_event_data_t *event, void *ctx)
{
    (void)chan;
    stream_t *s = ctx;
    unsigned dir = s == &stream[TX] ? TX : RX;
    portENTER_CRITICAL_ISR(&mux);
    unsigned now = (unsigned)esp_timer_get_time();
    interval_t *d = &window.side[dir];
    d->irq_gap = maximum(d->irq_gap, now - s->last_irq);
    s->last_irq = now;
    ++d->eof;
    if (measuring) {
        // One event per descriptor, counted until the task finishes copying the
        // whole block. Includes in-flight copies, so free slots are a lower bound.
        d->peak_pending = maximum(d->peak_pending, ++s->pending);
        unsigned slot = s->sequence % QR_DMA_DESCRIPTORS;
        unsigned block = ++s->sequence;
        unsigned a = stream[TX].sequence, b = stream[RX].sequence;
        window.skew = maximum(window.skew, a > b ? a - b : b - a);
        bool valid = event->dma_buf && event->size == sizeof(playback);
        if (!valid || (s->desc[slot] && s->desc[slot] != event->dma_buf)) {
            ++window.desc_bad;
        }
        s->desc[slot] = event->dma_buf;
        if (valid && dir == TX && block > QR_DMA_DESCRIPTORS) {
            // on_sent runs before auto_clear_after_cb. Compare both slots, not
            // just a frame tag. This observes DMA memory, not the external pins.
            const int16_t *pcm = event->dma_buf;
            unsigned nonzero = 0, diff = 0;
            for (unsigned i = 0; i < QR_DMA_FRAMES; ++i) {
                int16_t expected = stimulus(block - QR_DMA_DESCRIPTORS, i);
                nonzero |= (uint16_t)pcm[2 * i] | (uint16_t)pcm[2 * i + 1];
                diff |= (pcm[2 * i] != expected) | (pcm[2 * i + 1] != expected);
            }
            window.tx_zero += !nonzero;
            window.tx_bad += diff != 0;
            ++window.dma_blk;
        }
    }
    portEXIT_CRITICAL_ISR(&mux);
    return false;
}

static bool IRAM_ATTR overflow_callback(i2s_chan_handle_t chan, i2s_event_data_t *event, void *ctx)
{
    (void)chan;
    (void)event;
    stream_t *s = ctx;
    portENTER_CRITICAL_ISR(&mux);
    ++window.side[s == &stream[TX] ? TX : RX].overflow;
    if (s->pending) {
        --s->pending; // IDF discarded the oldest queued pointer.
    }
    portEXIT_CRITICAL_ISR(&mux);
    return false;
}

// This test executable alone links with --wrap=i2s_channel_enable. Install the
// probes before first enable, preserving the production MCLK/reset/settle order.
esp_err_t __real_i2s_channel_enable(i2s_chan_handle_t chan);
esp_err_t __wrap_i2s_channel_enable(i2s_chan_handle_t chan);
esp_err_t __wrap_i2s_channel_enable(i2s_chan_handle_t chan)
{
    if (chan != board.tx && chan != board.rx) {
        return ESP_ERR_INVALID_ARG;
    }
    const i2s_event_callbacks_t tx = {.on_sent = eof_callback, .on_send_q_ovf = overflow_callback};
    const i2s_event_callbacks_t rx = {.on_recv = eof_callback, .on_recv_q_ovf = overflow_callback};
    esp_err_t err = i2s_channel_register_event_callback(chan, chan == board.tx ? &tx : &rx,
                                                       &stream[chan == board.tx ? TX : RX]);
    return err == ESP_OK ? __real_i2s_channel_enable(chan) : err;
}

static esp_err_t prime(void)
{
    // The production one-second settle reads RX, and intentionally leaves the
    // TX queue full of silent buffers. Synchronize to a fresh RX completion.
    unsigned before = (unsigned)esp_timer_get_time();
    esp_err_t err = qr_audio_board_read(&board, capture, QR_DMA_FRAMES);
    if (err != ESP_OK || (unsigned)esp_timer_get_time() - before < 8000) {
        return err != ESP_OK ? err : ESP_ERR_INVALID_STATE;
    }
    for (unsigned i = 0; i < QUEUE; ++i) {
        err = qr_audio_board_write(&board, playback);
        if (err != ESP_OK) {
            return err;
        }
    }
    portENTER_CRITICAL(&mux);
    unsigned now = (unsigned)esp_timer_get_time();
    // Both queues must be drained in the same sample period. A missing wrapper
    // or a failed callback registration must never produce a zero-error result.
    if (!window.side[TX].eof || !window.side[RX].eof ||
        now - stream[TX].last_irq > 4000 || now - stream[RX].last_irq > 4000) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        window = (sample_t){.start = now};
        stream[TX].last_service = stream[RX].last_service = now;
        measuring = true;
    }
    portEXIT_CRITICAL(&mux);
    return err;
}

static void worker(void *arg)
{
    unsigned dir = arg == &stream[TX] ? TX : RX;
    xEventGroupWaitBits(events, RUN, pdFALSE, pdTRUE, portMAX_DELAY);
    for (unsigned block = 1; !(xEventGroupGetBits(events) & STOP); ++block) {
        esp_err_t err;
        if (dir == TX) {
            for (unsigned i = 0; i < QR_DMA_FRAMES; ++i) {
                playback[2 * i] = playback[2 * i + 1] = mono[i] = stimulus(block, i);
            }
            err = qr_audio_board_write(&board, playback);
        } else {
            err = qr_audio_board_read(&board, capture, QR_DMA_FRAMES);
        }
        bool bad_ref = false;
        if (err == ESP_OK) {
            xSemaphoreTake(ref_lock, portMAX_DELAY);
            if (dir == TX) {
                qr_ref_write(&ref, mono, QR_DMA_FRAMES, ref.capacity);
            } else {
                qr_ref_read(&ref, capture, QR_DMA_FRAMES);
            }
            xSemaphoreGive(ref_lock);
            if (dir == RX) {
                for (unsigned i = 0; i < QR_DMA_FRAMES; ++i) {
                    int16_t expected = block > REF_BLOCKS ? stimulus(block - REF_BLOCKS, i) : 0;
                    bad_ref |= capture[2 * i + 1] != expected;
                }
            }
        }
        portENTER_CRITICAL(&mux);
        stream_t *s = &stream[dir];
        if (measuring) {
            if (err != ESP_OK || !s->pending) {
                ++window.io_bad;
            } else {
                unsigned now = (unsigned)esp_timer_get_time();
                interval_t *d = &window.side[dir];
                d->task_gap = maximum(d->task_gap, now - s->last_service);
                s->last_service = now;
                --s->pending;
                ++d->serviced;
                window.ref_bad += bad_ref;
                window.ref_blk += dir == RX && block > REF_BLOCKS;
            }
        }
        portEXIT_CRITICAL(&mux);
        if (err != ESP_OK) {
            vTaskDelay(1);
        }
    }
    xEventGroupSetBits(events, dir == TX ? TX_EXIT : RX_EXIT);
    vTaskSuspend(NULL);
}

#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
#define STACK_CAPS MALLOC_CAP_SPIRAM
#define STACK_LOCATION "psram"
#else
#define STACK_CAPS MALLOC_CAP_INTERNAL
#define STACK_LOCATION "internal"
#endif

static void supervisor(void *arg)
{
    (void)arg;
    TaskHandle_t tx = NULL, rx = NULL;
    startup = qr_audio_board_open(&board, capture);
    if (startup == ESP_OK) {
        if (xTaskCreatePinnedToCoreWithCaps(worker, "w1_tx", 4096, &stream[TX], 16, &tx, 1,
                                            STACK_CAPS | MALLOC_CAP_8BIT) != pdPASS ||
            xTaskCreatePinnedToCoreWithCaps(worker, "w1_rx", 6144, &stream[RX], 15, &rx, 1,
                                            STACK_CAPS | MALLOC_CAP_8BIT) != pdPASS) {
            startup = ESP_ERR_NO_MEM;
        } else {
            startup = prime();
        }
    }
    if (startup == ESP_OK) {
        xEventGroupSetBits(events, RUN);
        xEventGroupWaitBits(events, STOP, pdFALSE, pdTRUE, portMAX_DELAY);
    } else {
        xEventGroupSetBits(events, STOP | RUN);
    }
    // All three tasks are pinned to core 1. Workers have higher priority and
    // suspend after their last I/O before this task can reclaim their stacks.
    if (tx) {
        xEventGroupWaitBits(events, TX_EXIT, pdFALSE, pdTRUE, portMAX_DELAY);
        vTaskDeleteWithCaps(tx);
    }
    if (rx) {
        xEventGroupWaitBits(events, RX_EXIT, pdFALSE, pdTRUE, portMAX_DELAY);
        vTaskDeleteWithCaps(rx);
    }
    qr_audio_board_close(&board);
    memset(capture, 0, sizeof(capture));
    xEventGroupSetBits(events, DONE);
    vTaskDelete(NULL);
}

esp_err_t w1_audio_start(void)
{
    if (events) {
        return ESP_ERR_INVALID_STATE;
    }
    events = xEventGroupCreateStatic(&event_storage);
    ref_lock = xSemaphoreCreateMutexStatic(&ref_storage);
    if (xTaskCreatePinnedToCore(supervisor, "w1_audio", 6144, NULL, 14, NULL, 1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (!(xEventGroupWaitBits(events, RUN, pdFALSE, pdTRUE, pdMS_TO_TICKS(5000)) & RUN)) {
        xEventGroupSetBits(events, STOP);
        return ESP_ERR_TIMEOUT;
    }
    if (startup != ESP_OK) {
        xEventGroupWaitBits(events, DONE, pdFALSE, pdTRUE, pdMS_TO_TICKS(1500));
        return startup;
    }
    w1_log("W1 AUDIO_CFG rate=16000 frames=256 desc=6 queue=5 ref_ms=80 tx_lag_blk=6 "
           "ref_lag_blk=5 pa=0 stack=" STACK_LOCATION);
    return ESP_OK;
}

static unsigned free_ms(interval_t d)
{
    return d.peak_pending < QUEUE ? (QUEUE - d.peak_pending) * BLOCK_MS : 0;
}

static bool bad_interval(const sample_t *s)
{
    for (unsigned i = 0; i < 2; ++i) {
        const interval_t *d = &s->side[i];
        if (d->overflow || d->irq_gap > MAX_GAP_US || d->task_gap > MAX_GAP_US) {
            return true;
        }
    }
    return s->tx_bad || s->ref_bad || s->io_bad || s->desc_bad;
}

esp_err_t w1_audio_report(const char *phase)
{
    if (!phase || !events || (xEventGroupGetBits(events) & STOP)) {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&mux);
    unsigned now = (unsigned)esp_timer_get_time();
    sample_t s = window;
    window = (sample_t){.start = now};
    for (unsigned i = 0; i < 2; ++i) {
        interval_t *d = &s.side[i];
        d->irq_gap = maximum(d->irq_gap, now - stream[i].last_irq);
        d->task_gap = maximum(d->task_gap, now - stream[i].last_service);
        window.side[i].peak_pending = stream[i].pending;
    }
    portEXIT_CRITICAL(&mux);
    interval_t t = s.side[TX], r = s.side[RX];
    failed |= bad_interval(&s) || !s.dma_blk || !s.ref_blk || !t.serviced || !r.serviced ||
              !t.eof || !r.eof;
    unsigned internal = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    unsigned psram = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    w1_log("W1 AUDIO phase=%.24s dt_us=%u tx_blk=%u rx_blk=%u tx_eof=%u rx_eof=%u "
           "tx_gap_us=%u rx_gap_us=%u tx_isr_us=%u rx_isr_us=%u tx_free_ms=%u rx_free_ms=%u "
           "tx_ovf=%u rx_ovf=%u tx_zero=%u tx_bad=%u ref_bad=%u io_bad=%u desc_bad=%u "
           "ref_blk=%u dma_blk=%u skew_blk=%u int_min=%u ps_min=%u ok=%u",
           phase, now - s.start, t.serviced, r.serviced, t.eof, r.eof,
           t.task_gap, r.task_gap, t.irq_gap, r.irq_gap, free_ms(t), free_ms(r),
           t.overflow, r.overflow, s.tx_zero, s.tx_bad, s.ref_bad, s.io_bad, s.desc_bad,
           s.ref_blk, s.dma_blk, s.skew, internal, psram, (unsigned)!failed);
    return failed ? ESP_FAIL : ESP_OK;
}

esp_err_t w1_audio_stop(void)
{
    if (!events || (xEventGroupGetBits(events) & STOP)) {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&mux);
    measuring = false;
    sample_t tail = window;
    portEXIT_CRITICAL(&mux);
    xEventGroupSetBits(events, STOP);
    if (!(xEventGroupWaitBits(events, DONE, pdFALSE, pdTRUE, pdMS_TO_TICKS(1500)) & DONE)) {
        return ESP_ERR_TIMEOUT;
    }
    return failed || bad_interval(&tail) ? ESP_FAIL : ESP_OK;
}

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

// Only one worker updates each path. The fault mask is shared with status readers.
typedef enum {
    QR_HEALTH_MIC,
    QR_HEALTH_AEC,
    QR_HEALTH_PLAYBACK,
    QR_HEALTH_PATHS
} qr_health_path_t;

typedef struct {
    atomic_uint faults;
    uint8_t streak[QR_HEALTH_PATHS];
} qr_audio_health_t;

// Return true only when a path enters or leaves the faulted state.
bool qr_health_update(qr_audio_health_t *health, qr_health_path_t path, bool success);

// All ring storage is owned by the audio service. Cross-task access is serialized by the caller.
typedef struct {
    int16_t *pcm;
    size_t capacity;
    size_t head;
    size_t count;
} qr_pcm_ring_t;

bool qr_pcm_write(qr_pcm_ring_t *ring, const int16_t *src, size_t n);
size_t qr_pcm_read(qr_pcm_ring_t *ring, int16_t *dst, size_t n);
void qr_pcm_clear(qr_pcm_ring_t *ring);

// Capacity and every push/pop must be in whole frames. Returns false on invalid alignment.
bool qr_frame_push(qr_pcm_ring_t *ring, const int16_t *frame, size_t n, uint32_t *dropped);

enum {
    QR_CLOUD_RATE = 24000,
    // Buffer 80 playback blocks at start and after starvation. Finished replies bypass this gate.
    QR_PREBUFFER_SAMPLES = QR_CLOUD_RATE * 1280 / 1000,
};

typedef struct {
    qr_pcm_ring_t ring;
    size_t prebuffer;
    bool playing;
    bool finished;
    uint32_t underflows;
} qr_jitter_t;

bool qr_jitter_push(qr_jitter_t *jitter, const int16_t *pcm, size_t n);
size_t qr_jitter_pull(qr_jitter_t *jitter, int16_t *pcm, size_t n, bool *end);
void qr_jitter_reset(qr_jitter_t *jitter);

enum { QR_FIR_TAPS = 31 };
typedef struct {
    int16_t history[QR_FIR_TAPS];
    unsigned phase;
} qr_resampler_t;

// Output space must hold ceil(2*n/3) samples. The filter retains history across chunks.
size_t qr_resample_24_to_16(qr_resampler_t *state, const int16_t *src, size_t n, int16_t *dst,
                            unsigned gain_percent);

// Write delayed reference into the right slot, leaving ES8311 microphone samples in the left.
void qr_ref_read(qr_pcm_ring_t *ref, int16_t *mr, size_t frames);
void qr_ref_write(qr_pcm_ring_t *ref, const int16_t *played, size_t n, size_t max_backlog);
bool qr_above_threshold(const int16_t *pcm, size_t n, unsigned threshold);

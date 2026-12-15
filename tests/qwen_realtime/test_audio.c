// SPDX-License-Identifier: Apache-2.0
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qr_audio_dsp.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
static unsigned checks;
#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static void check_stream_resampling(void)
{
    int16_t src[24000], expected[16000], actual[16001];
    uint32_t seed = 3;
    for (size_t i = 0; i < COUNT(src); ++i) {
        seed = 1664525u * seed + 1013904223u;
        src[i] = (int16_t)(seed >> 16);
    }
    qr_resampler_t all = {0};
    CHECK(qr_resample_24_to_16(&all, src, COUNT(src), expected, 100) == COUNT(expected));
    static const size_t chunks[] = {1, 2, 3, 4, 5, 127, 256, 383, 384, 511, 1025};
    for (size_t i = 0; i < COUNT(chunks); ++i) {
        size_t consumed = 0, written = 0;
        qr_resampler_t part = {0};
        actual[16000] = 0x1234;
        while (consumed < COUNT(src)) {
            size_t n = chunks[i] < COUNT(src) - consumed ? chunks[i] : COUNT(src) - consumed;
            written += qr_resample_24_to_16(&part, src + consumed, n, actual + written, 100);
            consumed += n;
        }
        CHECK(written == COUNT(expected) && actual[16000] == 0x1234);
        CHECK(!memcmp(actual, expected, sizeof(expected)));
    }
    CHECK(qr_resample_24_to_16(&all, src, 3, actual, 101) == 0);
    CHECK(qr_resample_24_to_16(&all, src, 0, actual, 100) == 0);
}

static void check_gain_and_filter(void)
{
    int16_t input[384], output[256];
    qr_resampler_t state = {0};
    for (size_t i = 0; i < COUNT(input); ++i) {
        input[i] = -20000;
    }
    CHECK(qr_resample_24_to_16(&state, input, COUNT(input), output, 35) == COUNT(output));
    for (size_t i = 32; i < COUNT(output); ++i) {
        CHECK(output[i] == -7000);
    }
    // A signal at the input Nyquist frequency must not alias loudly into the voice band.
    for (size_t i = 0; i < COUNT(input); ++i) {
        input[i] = i % 2 ? INT16_MIN : INT16_MAX;
    }
    CHECK(qr_resample_24_to_16(&state, input, COUNT(input), output, 100) == COUNT(output));
    for (size_t i = 32; i < COUNT(output); ++i) {
        CHECK(abs(output[i]) < 10);
    }
    CHECK(qr_resample_24_to_16(&state, input, COUNT(input), output, 0) == COUNT(output));
    for (size_t i = 32; i < COUNT(output); ++i) {
        CHECK(!output[i]);
    }
}

static void check_jitter(void)
{
    int16_t storage[12], out[4];
    const int16_t data[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}, .prebuffer = 8};
    bool end;
    CHECK(qr_jitter_push(&j, data, 7));
    CHECK(!qr_jitter_pull(&j, out, 4, &end) && !end && !j.underflows);
    CHECK(qr_jitter_push(&j, data + 7, 2));
    CHECK(!qr_jitter_push(&j, data, 4) && j.ring.count == 9);
    CHECK(qr_jitter_pull(&j, out, 4, &end) == 4 && !end && !memcmp(out, data, sizeof(out)));
    CHECK(qr_jitter_pull(&j, out, 4, &end) == 4 && !memcmp(out, data + 4, sizeof(out)));
    CHECK(!qr_jitter_pull(&j, out, 4, &end) && j.underflows == 1 && j.ring.count == 1);
    CHECK(!qr_jitter_pull(&j, out, 4, &end) && j.underflows == 1);
    CHECK(qr_jitter_push(&j, data, 8));
    CHECK(qr_jitter_pull(&j, out, 4, &end) == 4 && out[0] == 8 && out[3] == 2);
    j.finished = true;
    CHECK(qr_jitter_pull(&j, out, 4, &end) == 4 && !end && !memcmp(out, data + 3, sizeof(out)));
    CHECK(qr_jitter_pull(&j, out, 4, &end) == 1 && end && out[0] == 7 && !j.playing);
    CHECK(qr_jitter_push(&j, data, 2));
    j.finished = true;
    CHECK(qr_jitter_pull(&j, out, 4, &end) == 2 && end && out[1] == 1);
    CHECK(qr_jitter_push(&j, data, 12));
    qr_jitter_reset(&j);
    CHECK(!j.ring.count && !j.playing && !j.finished && j.underflows == 1);
    CHECK(!qr_jitter_pull(&j, out, 4, &end) && !end);
    CHECK(!qr_jitter_push(&j, data, SIZE_MAX) && !qr_jitter_push(&j, NULL, 1));
}

static void check_full_size_buffer(void)
{
    static int16_t storage[24000 * 12], data[QR_PREBUFFER_SAMPLES], out[384];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}, .prebuffer = QR_PREBUFFER_SAMPLES};
    bool end;
    CHECK(qr_jitter_push(&j, data, QR_PREBUFFER_SAMPLES - 1));
    CHECK(!qr_jitter_pull(&j, out, COUNT(out), &end));
    CHECK(qr_jitter_push(&j, data, 1));
    CHECK(qr_jitter_pull(&j, out, COUNT(out), &end) == COUNT(out));
    CHECK(qr_jitter_push(&j, data, COUNT(data)));
    CHECK(j.ring.count == QR_PREBUFFER_SAMPLES - COUNT(out) + COUNT(data));
}

// The speaker consumes a 16 ms block even while waiting for the next delta.
static void check_bursty_reply(const unsigned arrivals[4], size_t prebuffer, unsigned expected_silent_blocks)
{
    enum { BLOCK = QR_CLOUD_RATE * 16 / 1000, DELTA = QR_CLOUD_RATE * 320 / 1000, PACKETS = 4 };
    static int16_t storage[QR_CLOUD_RATE * 12], data[PACKETS * DELTA], out[BLOCK];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}, .prebuffer = prebuffer};
    for (size_t i = 0; i < COUNT(data); ++i) {
        data[i] = (int16_t)(i + 1);
    }
    size_t packet = 0, played = 0;
    unsigned silent_blocks = 0;
    bool end = false;
    for (unsigned ms = 0; ms < 2500 && !end; ms += 16) {
        if (packet < PACKETS && ms == arrivals[packet]) {
            CHECK(qr_jitter_push(&j, data + packet * DELTA, DELTA));
            ++packet;
        } else if (ms == arrivals[PACKETS - 1] + 16) {
            // Send done one tick later so the final delta must open the production gate itself.
            j.finished = true;
        }
        size_t got = qr_jitter_pull(&j, out, BLOCK, &end);
        if (prebuffer == QR_PREBUFFER_SAMPLES && ms == arrivals[PACKETS - 1]) {
            CHECK(got == BLOCK && played == 0);
        }
        if (got) {
            CHECK(got == BLOCK && played + got <= COUNT(data));
            CHECK(!memcmp(out, data + played, sizeof(out)));
            played += got;
        } else if (played) {
            ++silent_blocks;
        }
    }
    CHECK(end && played == COUNT(data));
    CHECK(silent_blocks == expected_silent_blocks);
    CHECK(j.underflows == (expected_silent_blocks ? 1u : 0u));
}

static void check_playback_boundaries(void)
{
    enum { BLOCK = QR_CLOUD_RATE * 16 / 1000 };
    static int16_t storage[QR_CLOUD_RATE * 12], data[QR_PREBUFFER_SAMPLES + 1], out[BLOCK];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}, .prebuffer = QR_PREBUFFER_SAMPLES};
    bool end;
    CHECK(QR_PREBUFFER_SAMPLES == 80 * BLOCK);
    // A stalled stream retains its partial block and waits for a full prebuffer again.
    data[QR_PREBUFFER_SAMPLES] = 1234;
    CHECK(qr_jitter_push(&j, data, COUNT(data)));
    for (size_t i = 0; i < QR_PREBUFFER_SAMPLES; i += BLOCK) {
        CHECK(qr_jitter_pull(&j, out, BLOCK, &end) == BLOCK && !end);
    }
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end) && !end && j.underflows == 1 && j.ring.count == 1);
    CHECK(qr_jitter_push(&j, data, QR_PREBUFFER_SAMPLES - 2));
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end) && !end && j.underflows == 1);
    CHECK(qr_jitter_push(&j, data, 1));
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end) == BLOCK && !end && out[0] == 1234);

    // Interrupt during playback, then deliver a short reply with a one-sample tail.
    qr_jitter_reset(&j);
    CHECK(!j.playing && !j.finished && !j.ring.count);
    data[0] = 55;
    data[BLOCK] = -8;
    CHECK(qr_jitter_push(&j, data, BLOCK + 1));
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end) && !end);
    j.finished = true;
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end) == BLOCK && !end && out[0] == 55);
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end) == 1 && end && out[0] == -8);
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end) && !end && j.underflows == 1);
}

static void check_uplink(void)
{
    int16_t pcm[512] = {0}, storage[512 * 8];
    qr_pcm_ring_t q = {.pcm = storage, .capacity = COUNT(storage)};
    uint32_t drops = 0;
    CHECK(!qr_frame_push(&q, pcm, 0, &drops));
    CHECK(!qr_frame_push(&q, pcm, 511, &drops));
    for (int frame = 0; frame < 19; ++frame) {
        for (size_t i = 0; i < COUNT(pcm); ++i) {
            pcm[i] = frame;
        }
        CHECK(qr_frame_push(&q, pcm, COUNT(pcm), &drops));
    }
    CHECK(q.count == COUNT(storage) && drops == 11);
    for (int frame = 11; frame < 19; ++frame) {
        CHECK(qr_pcm_read(&q, pcm, COUNT(pcm)) == COUNT(pcm));
        CHECK(pcm[0] == frame && pcm[511] == frame);
    }
    CHECK(!qr_pcm_read(&q, pcm, COUNT(pcm)));
    CHECK(qr_frame_push(&q, pcm, COUNT(pcm), &drops));
    qr_pcm_clear(&q);
    CHECK(!qr_pcm_read(&q, pcm, COUNT(pcm)));
}

static void check_reference(void)
{
    int16_t delayed[10] = {0}, played[] = {1, 2, 3, 4};
    int16_t mr[] = {101, -1, 102, -1, 103, -1, 104, -1};
    qr_pcm_ring_t ref = {.pcm = delayed, .capacity = COUNT(delayed), .count = 4};
    qr_ref_write(&ref, played, 4, 10);
    qr_ref_read(&ref, mr, 4);
    CHECK(!mr[1] && !mr[3] && !mr[5] && !mr[7]);
    qr_ref_read(&ref, mr, 4);
    CHECK(mr[0] == 101 && mr[2] == 102 && mr[4] == 103 && mr[6] == 104);
    CHECK(mr[1] == 1 && mr[3] == 2 && mr[5] == 3 && mr[7] == 4);
    qr_ref_read(&ref, mr, 4);
    CHECK(!mr[1] && !mr[7]);
    qr_ref_write(&ref, played, 4, 6);
    qr_ref_write(&ref, played, 4, 6);
    qr_ref_read(&ref, mr, 4);
    CHECK(mr[1] == 3 && mr[3] == 4 && mr[5] == 1 && mr[7] == 2);
    CHECK(qr_above_threshold(played, 4, 2));
    CHECK(!qr_above_threshold(played, 4, 3));
    const int16_t extrema[] = {INT16_MIN, INT16_MAX};
    CHECK(qr_above_threshold(extrema, 2, 32767));
    CHECK(!qr_above_threshold(extrema, 0, 0));
}

static void check_audio_health(void)
{
    qr_audio_health_t health = {0};
    atomic_init(&health.faults, 0);
    const unsigned playback = 1u << QR_HEALTH_PLAYBACK;
    const unsigned mic = 1u << QR_HEALTH_MIC;
    const unsigned aec = 1u << QR_HEALTH_AEC;

    // One or two bad blocks between good ones must never raise an alarm.
    for (int i = 0; i < 4; ++i) {
        CHECK(!qr_health_update(&health, QR_HEALTH_MIC, false));
        CHECK(!qr_health_update(&health, QR_HEALTH_MIC, false));
        CHECK(!qr_health_update(&health, QR_HEALTH_MIC, true));
    }
    CHECK(!atomic_load(&health.faults));

    for (int i = 0; i < 3; ++i) {
        CHECK(qr_health_update(&health, QR_HEALTH_PLAYBACK, false) == (i == 2));
        CHECK(qr_health_update(&health, QR_HEALTH_AEC, false) == (i == 2));
        CHECK(qr_health_update(&health, QR_HEALTH_MIC, false) == (i == 2));
    }
    CHECK(atomic_load(&health.faults) == (playback | aec | mic));
    unsigned repeated_alarms = 0;
    for (int i = 0; i < 512; ++i) {
        repeated_alarms += qr_health_update(&health, QR_HEALTH_PLAYBACK, false);
    }
    CHECK(!repeated_alarms && !health.streak[QR_HEALTH_PLAYBACK]);
    for (int i = 0; i < 8; ++i) {
        CHECK(qr_health_update(&health, QR_HEALTH_MIC, true) == (i == 7));
        CHECK(!qr_health_update(&health, QR_HEALTH_AEC, i < 7));
    }
    // Seven AEC successes followed by one failure restart the recovery window.
    CHECK(atomic_load(&health.faults) == (playback | aec));
    for (int i = 0; i < 8; ++i) {
        CHECK(qr_health_update(&health, QR_HEALTH_AEC, true) == (i == 7));
    }
    CHECK(atomic_load(&health.faults) == playback);
    for (int i = 0; i < 8; ++i) {
        CHECK(qr_health_update(&health, QR_HEALTH_PLAYBACK, true) == (i == 7));
    }
    CHECK(!atomic_load(&health.faults));
}

int main(void)
{
    check_audio_health();
    check_stream_resampling();
    check_gain_and_filter();
    check_jitter();
    check_full_size_buffer();
    const unsigned early_gap[] = {0, 448, 480, 512};
    const unsigned long_gap[] = {0, 16, 32, 1104}; // 1072 ms between the last two deltas.
    check_bursty_reply(early_gap, QR_CLOUD_RATE * 300 / 1000, 8);
    check_bursty_reply(early_gap, QR_PREBUFFER_SAMPLES, 0);
    check_bursty_reply(long_gap, QR_CLOUD_RATE * 960 / 1000, 8);
    check_bursty_reply(long_gap, QR_PREBUFFER_SAMPLES, 0);
    check_playback_boundaries();
    check_uplink();
    check_reference();
    printf("audio: %u/%u PASS\n", checks, checks);
    return 0;
}

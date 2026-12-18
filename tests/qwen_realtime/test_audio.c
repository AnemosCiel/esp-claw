// SPDX-License-Identifier: Apache-2.0
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qr_audio_dsp.h"
#include "qr_pcm_layout.h"
#include "qr_turn.h"
#include "qr_wake_words.h"
#include "qr_wake_filter.h"
#include "qr_wake_stats.h"
#include "qr_wake_probe.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
static unsigned checks;
#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static void check_wake_probe(void)
{
    qr_wake_stats_t stats = {0};
    CHECK(!qr_wake_probe_pass(NULL, false));
    CHECK(!qr_wake_probe_pass(&stats, false));
    stats.matches = 1;
    CHECK(!qr_wake_probe_pass(&stats, true));
    for (unsigned expected = 0; expected <= 1; ++expected) {
        stats = (qr_wake_stats_t){.frames = 10, .matches = expected};
        CHECK(qr_wake_probe_pass(&stats, expected));
        CHECK(!qr_wake_probe_pass(&stats, !expected));
        const qr_mn_result_t faults[] = {QR_MN_OTHER, QR_MN_EMPTY, QR_MN_TIMEOUT, QR_MN_MATCH};
        for (size_t i = 0; i < COUNT(faults); ++i) {
            qr_wake_stats_t bad = stats;
            qr_wake_stats_result(&bad, faults[i]);
            CHECK(!qr_wake_probe_pass(&bad, expected));
        }
    }
}

static void check_wake_stats(void)
{
    qr_wake_stats_t s = {0};
    CHECK(!qr_wake_stats_due(&s, true, 0, UINT32_MAX));
    CHECK(!qr_wake_stats_due(&s, true, 4999999, 0));
    const int16_t pcm[] = {INT16_MIN, -1, 0, INT16_MAX};
    qr_wake_stats_feed(&s, pcm, COUNT(pcm));
    qr_wake_stats_feed(&s, (int16_t[]){0}, 1);
    qr_wake_stats_result(&s, QR_MN_LISTENING);
    qr_wake_stats_result(&s, QR_MN_TIMEOUT);
    qr_wake_stats_result(&s, QR_MN_OTHER);
    qr_wake_stats_result(&s, QR_MN_EMPTY);
    qr_wake_stats_result(&s, QR_MN_MATCH);
    CHECK(s.frames == 2 && s.peak == 32768 && s.clipped == 2);
    CHECK(qr_wake_stats_mean(&s) == 65536 / 5);
    CHECK(s.timeouts == 1 && s.other == 1 && s.empty == 1 && s.matches == 1);
    CHECK(qr_wake_stats_due(&s, true, 5000000, 1));
    CHECK((uint32_t)(1 - s.reset_base) == 2);
    qr_wake_stats_begin(&s, 5000000, 1);
    CHECK(!s.frames && !s.matches && !s.clipped && !qr_wake_stats_mean(&s));
    CHECK(!qr_wake_stats_due(&s, true, 5000001, 1));
    CHECK(qr_wake_stats_due(&s, true, 10000000, 1)); // Even if no PCM arrived.
    qr_wake_stats_feed(&s, pcm, COUNT(pcm));
    CHECK(!qr_wake_stats_due(&s, false, 10000001, 2));
    CHECK(!qr_wake_stats_due(&s, true, 30000000, 3));
    CHECK(s.reset_base == 3 && !s.frames && !s.peak);
    int16_t loud[1024];
    for (size_t i = 0; i < COUNT(loud); ++i) loud[i] = INT16_MIN;
    for (int i = 0; i < 150; ++i) qr_wake_stats_feed(&s, loud, COUNT(loud));
    CHECK(s.frames == 150 && qr_wake_stats_mean(&s) == 32768);
    CHECK(s.max_frame_mean == 32768);

    qr_wake_stats_begin(&s, 0, 0);
    CHECK(!s.max_frame_mean);
    int16_t frame[512] = {INT16_MIN};
    qr_wake_stats_feed(&s, frame, COUNT(frame));
    CHECK(s.peak == 32768 && s.max_frame_mean == 64);
    for (size_t i = 0; i < COUNT(frame); ++i) frame[i] = i % 2 ? -500 : 500;
    qr_wake_stats_feed(&s, frame, COUNT(frame));
    memset(frame, 0, sizeof(frame));
    qr_wake_stats_feed(&s, frame, COUNT(frame));
    CHECK(s.peak == 32768 && s.max_frame_mean == 500 && qr_wake_stats_mean(&s) == 188);
}

static void check_voice_filter(void)
{
    // A geometric impulse response verifies feedback and intermediate headroom.
    static const qr_voice_profile_t test = {
        .voice = "test",
        .sos = {
            {1, 0, 0, -0.5f, 0},
            {2, 0, 0, 0, 0},
            {2, 0, 0, 0, 0},
            {0.5f, 0, 0, 0, 0},
            {1, 0, 0, 0, 0},
        },
    };
    qr_voice_state_t state = {0};
    int16_t impulse[] = {1000, 0, 0, 0};
    const int16_t expected[] = {2000, 1000, 500, 250};
    qr_voice_filter(&test, &state, impulse, COUNT(impulse));
    CHECK(!memcmp(impulse, expected, sizeof(expected)));

    const char *bypass[] = {NULL, "", "Momo", "Cici", "Tina", "Serena ", "serena", "xuxiaoqiao_v3.10", "custom"};
    const int16_t raw[] = {INT16_MIN, -1, 0, 1, INT16_MAX};
    qr_voice_state_t saved = state;
    for (size_t i = 0; i < COUNT(bypass); ++i) {
        const qr_voice_profile_t *profile = qr_voice_select(bypass[i]);
        CHECK(!profile);
        int16_t pcm[COUNT(raw)];
        memcpy(pcm, raw, sizeof(raw));
        qr_voice_filter(profile, &state, pcm, COUNT(pcm));
        CHECK(!memcmp(pcm, raw, sizeof(raw)) && !memcmp(&saved, &state, sizeof(saved)));
    }
    qr_voice_reset(&state);
    int16_t peaks[] = {0, 15000, INT16_MAX, INT16_MIN};
    qr_voice_filter(&test, &state, peaks, COUNT(peaks));
    CHECK(peaks[0] == 0 && peaks[1] == 30000 && peaks[2] == INT16_MAX);
    qr_voice_reset(&state);
    int16_t negative[] = {INT16_MIN, 0};
    qr_voice_filter(&test, &state, negative, COUNT(negative));
    CHECK(negative[0] == INT16_MIN && negative[1] == INT16_MIN);
}

static void check_voice_profiles(void)
{
    const char *voices[] = {"Serena", "xuxiaoqiao_v3.1"};
    const size_t chunks[] = {1, 3, 127, 256, 383};
    int16_t src[1024], full[COUNT(src)], split[COUNT(src)];
    uint32_t seed = 9;
    for (size_t i = 0; i < COUNT(src); ++i) {
        seed = seed * 1664525u + 1013904223u;
        src[i] = (int16_t)(seed >> 16);
    }
    for (size_t i = 0; i < COUNT(voices); ++i) {
        const qr_voice_profile_t *profile = qr_voice_select(voices[i]);
        CHECK(profile && !strcmp(profile->voice, voices[i]));
        qr_voice_state_t state = {0};
        memcpy(full, src, sizeof(src));
        qr_voice_filter(profile, &state, full, COUNT(full));
        CHECK(memcmp(full, src, sizeof(src)));
        for (size_t k = 0; k < COUNT(chunks); ++k) {
            qr_voice_reset(&state);
            memcpy(split, src, sizeof(src));
            for (size_t pos = 0; pos < COUNT(split); pos += chunks[k]) {
                size_t left = COUNT(split) - pos;
                qr_voice_filter(profile, &state, split + pos, chunks[k] < left ? chunks[k] : left);
            }
            CHECK(!memcmp(full, split, sizeof(full)));
        }
        qr_voice_reset(&state);
        memset(split, 0, sizeof(split));
        qr_voice_filter(profile, &state, split, COUNT(split));
        const int16_t silence[COUNT(split)] = {0};
        CHECK(!memcmp(split, silence, sizeof(split)));
        split[0] = 8192;
        qr_voice_filter(profile, &state, split, COUNT(split));
        CHECK(split[0] != 0 && memcmp(split + 1, silence + 1, sizeof(split) - sizeof(split[0])));
        // One 16 ms drain block must suffice even after a full-scale impulse.
        qr_voice_reset(&state);
        memset(split, 0, sizeof(split));
        split[0] = INT16_MAX;
        qr_voice_filter(profile, &state, split, COUNT(split));
        CHECK(!memcmp(split + 256, silence + 256, sizeof(split) - 256 * sizeof(split[0])));
    }
}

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
    CHECK(qr_jitter_push(&j, data, 7, 0));
    CHECK(!qr_jitter_pull(&j, out, 4, &end, 0) && !end && !j.underflows);
    CHECK(qr_jitter_push(&j, data + 7, 2, 0));
    CHECK(!qr_jitter_push(&j, data, 4, 0) && j.ring.count == 9);
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && !end && !memcmp(out, data, sizeof(out)));
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && !memcmp(out, data + 4, sizeof(out)));
    CHECK(!qr_jitter_pull(&j, out, 4, &end, 0) && j.underflows == 1 && j.ring.count == 1);
    CHECK(!qr_jitter_pull(&j, out, 4, &end, 0) && j.underflows == 1);
    CHECK(qr_jitter_push(&j, data, 8, 0));
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && out[0] == 8 && out[3] == 2);
    j.finished = true;
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && !end && !memcmp(out, data + 3, sizeof(out)));
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 1 && end && out[0] == 7 && !j.playing);
    CHECK(qr_jitter_push(&j, data, 2, 0));
    j.finished = true;
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 2 && end && out[1] == 1);
    CHECK(qr_jitter_push(&j, data, 12, 0));
    qr_jitter_reset(&j);
    CHECK(!j.ring.count && !j.playing && !j.finished && j.underflows == 1);
    CHECK(!qr_jitter_pull(&j, out, 4, &end, 0) && !end);
    CHECK(!qr_jitter_push(&j, data, SIZE_MAX, 0) && !qr_jitter_push(&j, NULL, 1, 0));
}

static void check_full_size_buffer(void)
{
    static int16_t storage[24000 * 12], data[QR_PREBUFFER_SAMPLES], out[384];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}, .prebuffer = QR_PREBUFFER_SAMPLES};
    bool end;
    CHECK(qr_jitter_push(&j, data, QR_PREBUFFER_SAMPLES - 1, 0));
    CHECK(!qr_jitter_pull(&j, out, COUNT(out), &end, 0));
    CHECK(qr_jitter_push(&j, data, 1, 0));
    CHECK(qr_jitter_pull(&j, out, COUNT(out), &end, 0) == COUNT(out));
    CHECK(qr_jitter_push(&j, data, COUNT(data), 0));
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
            CHECK(qr_jitter_push(&j, data + packet * DELTA, DELTA, 0));
            ++packet;
        } else if (ms == arrivals[PACKETS - 1] + 16) {
            // Send done one tick later so the final delta must open the production gate itself.
            j.finished = true;
        }
        size_t got = qr_jitter_pull(&j, out, BLOCK, &end, 0);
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
    CHECK(qr_jitter_push(&j, data, COUNT(data), 0));
    for (size_t i = 0; i < QR_PREBUFFER_SAMPLES; i += BLOCK) {
        CHECK(qr_jitter_pull(&j, out, BLOCK, &end, 0) == BLOCK && !end);
    }
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, 0) && !end && j.underflows == 1 && j.ring.count == 1);
    CHECK(qr_jitter_push(&j, data, QR_PREBUFFER_SAMPLES - 2, 0));
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, 0) && !end && j.underflows == 1);
    CHECK(qr_jitter_push(&j, data, 1, 0));
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end, 0) == BLOCK && !end && out[0] == 1234);

    // Interrupt during playback, then deliver a short reply with a one-sample tail.
    qr_jitter_reset(&j);
    CHECK(!j.playing && !j.finished && !j.ring.count);
    data[0] = 55;
    data[BLOCK] = -8;
    CHECK(qr_jitter_push(&j, data, BLOCK + 1, 0));
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, 0) && !end);
    j.finished = true;
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end, 0) == BLOCK && !end && out[0] == 55);
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end, 0) == 1 && end && out[0] == -8);
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, 0) && !end && j.underflows == 1);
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
    drops = UINT32_MAX;
    for (size_t i = 0; i < COUNT(storage) / COUNT(pcm); ++i) {
        CHECK(qr_frame_push(&q, pcm, COUNT(pcm), &drops));
    }
    CHECK(drops == UINT32_MAX);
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

static void check_wake_words(void)
{
    const char *phrases[] = {"da xiao jie", "deng yi xia", "zan ting", "ting yi xia"};
    CHECK(QR_WAKE_WORD_COUNT == COUNT(phrases));
    for (int i = 0; i < QR_WAKE_WORD_COUNT; ++i) {
        int id = i + 1;
        CHECK(qr_wake_words[i].id == id && !strcmp(qr_wake_words[i].syllables, phrases[i]));
        CHECK(qr_wake_matches(1, &id, false) == (id == 1));
        CHECK(qr_wake_matches(1, &id, true) == (id != 1));
    }
    CHECK(!qr_wake_matches(1, NULL, true));
    CHECK(!qr_wake_matches(0, (int[]){1}, false));
    CHECK(!qr_wake_matches(1, (int[]){0}, false));
    CHECK(!qr_wake_matches(1, (int[]){5}, true));
    CHECK(!qr_wake_matches(1, (int[]){5}, false));
    CHECK(!qr_wake_matches(2, (int[]){2, 1}, false)); // Former alias ID is interrupt-only.
    CHECK(!qr_wake_matches(2, (int[]){1, 4}, true));
    CHECK(!qr_wake_matches(2, (int[]){-1, 1}, false));
    CHECK(!qr_wake_matches(2, (int[]){5, 2}, true));
    CHECK(qr_wake_matches(2, (int[]){1, 2}, false));
    CHECK(qr_wake_matches(2, (int[]){2, 1}, true));
}

static void check_wake_filter(void)
{
    qr_wake_filter_t f = {0};
    CHECK(qr_wake_decide(&f, 0.0f).accepted && !qr_wake_decide(&f, -0.01f).accepted);
    CHECK(!qr_wake_decide(&f, NAN).accepted && !qr_wake_decide(&f, INFINITY).accepted);
    CHECK(!qr_wake_decide(&f, 1.01f).accepted);
    // Reconstruct the five S31 live calls from their logged mean levels.
    const struct { uint16_t bg, recent; float score; } calls[] = {
        {25, 120, 0.2417f}, {51, 176, 0.1619f}, {125, 274, 0.2237f}, {73, 490, 0.1851f},
        {74, 263, 0.1380f}, {160, 240, 0.08f}, // Last case is exactly 1.5x the background.
    };
    for (size_t i = 0; i < COUNT(calls); ++i) {
        qr_wake_filter_t history = {.count = QR_WAKE_HISTORY};
        for (int k = 0; k < QR_WAKE_HISTORY; ++k) {
            history.mean[k] = k < QR_WAKE_HISTORY - QR_WAKE_RECENT ? calls[i].bg : calls[i].recent;
        }
        qr_wake_decision_t call = qr_wake_decide(&history, calls[i].score);
        CHECK(call.accepted && call.threshold_pct == 0);
    }
    int16_t pcm[QR_WAKE_BIN];
    for (size_t i = 0; i < COUNT(pcm); ++i) pcm[i] = -160;
    for (int i = 0; i < QR_WAKE_HISTORY + 3; ++i) {
        qr_wake_filter_feed(&f, pcm, 320);
        qr_wake_filter_feed(&f, pcm + 320, COUNT(pcm) - 320);
    }
    qr_wake_decision_t d = qr_wake_decide(&f, 0.119f);
    CHECK(d.background == 160 && d.recent == 160 && d.threshold_pct == 12 && !d.accepted);
    CHECK(qr_wake_decide(&f, 0.12f).accepted && qr_wake_decide(&f, 0.1619f).accepted);
    for (size_t i = 0; i < COUNT(pcm); ++i) pcm[i] = INT16_MIN;
    for (int i = 0; i < QR_WAKE_RECENT; ++i) qr_wake_filter_feed(&f, pcm, COUNT(pcm));
    d = qr_wake_decide(&f, 0.08f);
    CHECK(d.background == 160 && d.recent == 32768 && d.accepted);
}

static void check_wake_queue(void)
{
    int16_t storage[7], out[5];
    const int16_t stereo[] = {1, -1, 2, -2, 3, -3, 4, -4, 5, -5, 6, -6, 7, -7, 8, -8};
    qr_wake_queue_t q = {.ring = {.pcm = storage, .capacity = COUNT(storage)}};
    qr_wake_reset(&q, true);
    uint32_t first = q.epoch;
    qr_wake_push(&q, stereo, 3);
    qr_wake_push(&q, stereo + 6, 3);
    CHECK(q.ring.count == 6 && qr_pcm_read(&q.ring, out, 5) == 5);
    CHECK(out[0] == 1 && out[1] == 2 && out[2] == 3 && out[3] == 4 && out[4] == 5);
    qr_wake_push(&q, stereo + 12, 2);
    CHECK(qr_pcm_read(&q.ring, out, 3) == 3 && out[0] == 6 && out[1] == 7 && out[2] == 8);
    qr_wake_push(&q, stereo, 6);
    qr_wake_push(&q, stereo + 4, 2);
    CHECK(q.ring.count == 2 && !qr_wake_latch(&q, first));
    CHECK(qr_pcm_read(&q.ring, out, 2) == 2 && out[0] == 3 && out[1] == 4);
    qr_wake_push(&q, stereo, 8);
    CHECK(!q.ring.count && q.armed);
    uint32_t epoch = q.epoch;
    qr_wake_push(&q, stereo, 3);
    CHECK(qr_wake_latch(&q, epoch) && q.pending && !q.armed && !q.ring.count);
    qr_wake_push(&q, stereo, 3);
    CHECK(!qr_wake_latch(&q, epoch) && !q.ring.count && q.pending);
    qr_wake_reset(&q, false);
    CHECK(!q.pending && !qr_wake_latch(&q, q.epoch));
    qr_wake_reset(&q, true);
    CHECK(!qr_wake_latch(&q, epoch) && qr_wake_latch(&q, q.epoch));
}

static void check_cue_guard(void)
{
    // Seven 16 ms drain blocks have elapsed since the final cue reference.
    const int64_t off = 1000000, cue = off - 112000;
    int64_t ready = qr_mic_echo_until(off, cue, 80);
    CHECK(ready == off + 160000);
    CHECK(qr_mic_echo_until(off, cue, 0) == ready);
    CHECK(qr_mic_echo_until(off, cue, 160) == ready + 48000);
    CHECK(qr_mic_echo_until(off, off - 20000, 80) == ready + 60000);
    CHECK(qr_mic_echo_until(off, 0, 80) == ready + 80000); // No credit for an answer or stop.
    CHECK(qr_mic_echo_until(off, off + 1, 80) == ready + 80000);
    CHECK(qr_mic_echo_until(INT64_MAX - 1, 0, 80) == INT64_MAX);

    qr_mic_gate_t gate = {.mode = QR_MIC_HOLD};
    uint32_t old = gate.epoch;
    CHECK(!qr_mic_release(&gate, false, false, false, ready, ready - 1));
    CHECK(!qr_mic_release(&gate, true, false, false, ready, ready)); // RX DMA still draining.
    CHECK(!qr_mic_release(&gate, false, true, false, ready, ready));
    CHECK(!qr_mic_release(&gate, false, false, true, ready, ready));
    CHECK(qr_mic_release(&gate, false, false, false, ready, ready));
    CHECK(!qr_mic_can_send(&gate, old) && qr_mic_can_send(&gate, gate.epoch));
    CHECK(!qr_mic_accept_vad(&gate, ready - 1) && qr_mic_accept_vad(&gate, ready));
}

static void check_wake_preroll(void)
{
    enum { FRAME = 512, WINDOW = QR_WAKE_FRAMES * 32000 };
    static int16_t memory[QR_WAKE_FRAMES * FRAME];
    int16_t frame[FRAME] = {123, -456}, out[FRAME];
    uint32_t dropped = 0;
    qr_pcm_ring_t up = {.pcm = memory, .capacity = COUNT(memory)};
    qr_mic_gate_t gate = {0};
    const int64_t release = 1000000;
    qr_wake_probe_t probe = {.active = true};
    CHECK(WINDOW > 2000000);
    for (unsigned i = 0; i < QR_WAKE_QUIET_FRAMES; ++i) {
        CHECK(!qr_wake_probe_claim_local(&probe, release + i * 32000));
        qr_wake_probe_frame(&probe, frame, FRAME);
        CHECK(!probe.continuing && probe.quiet_frames == i + 1);
    }
    qr_wake_probe_t local = probe;
    CHECK(qr_wake_probe_claim_local(&local, 0) && !local.active);
    qr_wake_probe_restart(&local);
    CHECK(!qr_wake_probe_claim_local(&local, 0) && !local.active);
    int16_t speech[FRAME];
    for (int i = 0; i < FRAME; ++i) speech[i] = (i / 32) % 2 ? 200 : -200;
    // DMA drain counts only toward elapsed time. Four fresh quiet frames
    // are still required, and a cache-ready callback cannot claim early.
    local = (qr_wake_probe_t){.active = true, .local_hit_us = release};
    int64_t previous = 0;
    for (int i = 0; i < 4; ++i) {
        int64_t now = release + 160000 + i * 32000;
        qr_wake_probe_frame(&local, frame, FRAME);
        qr_wake_probe_timing(&local, previous, now);
        previous = now;
        CHECK(!qr_wake_probe_claim_local(&local, 0));
        CHECK(!qr_wake_probe_claim_local(&local, i < 3 ? release + 256000 : now - 1));
    }
    CHECK(local.quiet_frames == 4);
    qr_wake_probe_t retry = local;
    CHECK(qr_wake_probe_claim_local(&local, previous));
    CHECK(!qr_wake_probe_claim_local(&local, previous));
    for (int fault = 0; fault < 5; ++fault) {
        local = retry;
        if (fault == 0) qr_wake_probe_restart(&local);
        if (fault == 1) qr_wake_probe_frame(&local, speech, FRAME);
        int64_t now = previous + (fault == 2 ? 48001 : fault == 3 ? 0 : 32000);
        if (fault == 4) local = (qr_wake_probe_t){.active = true, .local_hit_us = release};
        qr_wake_probe_timing(&local, fault == 4 ? 0 : previous, now);
        CHECK(!local.local_hit_us);
        for (unsigned i = local.quiet_frames; i < QR_WAKE_QUIET_FRAMES; ++i) {
            CHECK(!qr_wake_probe_claim_local(&local, now));
            qr_wake_probe_frame(&local, frame, FRAME);
            now += 32000;
        }
        CHECK(qr_wake_probe_claim_local(&local, now));
    }
    qr_wake_probe_frame(&probe, speech, FRAME);
    CHECK(probe.voiced && !probe.continuing && !probe.quiet_frames);
    qr_wake_probe_frame(&probe, frame, FRAME);
    CHECK(!probe.voiced && !probe.continuing);
    qr_wake_probe_frame(&probe, speech, FRAME);
    qr_wake_probe_frame(&probe, speech, FRAME);
    qr_wake_probe_frame(&probe, frame, FRAME);
    CHECK(probe.continuing); // Speech survives a pause or a slow handshake.
    CHECK(!qr_wake_probe_claim_local(&probe, release + 512000) && probe.active);

    // The network may be ready before RX DMA finishes draining. The protected
    // capture epoch cannot follow it through the DMA / echo gate.
    qr_mic_switch(&gate, QR_MIC_WAKING, &up);
    uint32_t protected = gate.epoch;
    CHECK(qr_mic_connecting(&gate) && !qr_mic_preroll(&gate, &up, FRAME, release));
    CHECK(qr_mic_promote(&gate, &up, release - 1000) && gate.mode == QR_MIC_HOLD);
    CHECK(!qr_mic_release(&gate, true, false, false, release, release));
    CHECK(!qr_mic_can_send(&gate, protected));
    CHECK(!qr_mic_preroll(&gate, &up, FRAME, release) && !qr_mic_interrupting(&gate) && !up.count);
    CHECK(qr_mic_release(&gate, false, false, false, release, release));
    CHECK(!qr_mic_can_send(&gate, protected) && qr_mic_can_send(&gate, gate.epoch));

    // A confirmed local-cue overlap preserves the start of the utterance
    // across PA drain, echo protection and authentication in either order.
    for (unsigned early = 0; early < 2; ++early) {
        qr_mic_switch(&gate, QR_MIC_WAKING, &up);
        gate.local_cue = true;
        protected = gate.epoch;
        CHECK(qr_pcm_write(&up, speech, FRAME));
        if (early) CHECK(qr_mic_promote(&gate, &up, release - 2));
        gate.continuing = true;
        CHECK(!qr_mic_release(&gate, false, false, false, release, release - 1));
        CHECK(!qr_mic_can_send(&gate, protected));
        CHECK(qr_mic_release(&gate, false, false, false, release, release));
        CHECK(!gate.local_cue && !gate.continuing && gate.epoch == protected);
        CHECK(qr_mic_can_send(&gate, protected) == (early != 0));
        if (!early) CHECK(qr_mic_promote(&gate, &up, release + 1));
        CHECK(qr_mic_can_send(&gate, protected));
        CHECK(qr_pcm_read(&up, out, FRAME) == FRAME && !memcmp(speech, out, sizeof(speech)));
    }
    qr_mic_switch(&gate, QR_MIC_HOLD, &up);
    gate.local_cue = true;
    protected = gate.epoch;
    CHECK(qr_mic_release(&gate, false, false, false, release, release));
    CHECK(!gate.local_cue && !qr_mic_can_send(&gate, protected));

    // The slow connection may retain only clean, post-hit speech. No TX
    // permission or VAD before session.updated, even with a complete frame.
    qr_mic_switch(&gate, QR_MIC_WAKING, &up);
    protected = gate.epoch;
    CHECK(!qr_mic_release(&gate, false, true, false, release, release));
    CHECK(!qr_mic_release(&gate, false, false, true, release, release));
    CHECK(!qr_mic_release(&gate, false, false, false, release, release - 1));
    CHECK(qr_mic_release(&gate, false, false, false, release, release));
    uint32_t capture = gate.epoch;
    CHECK(capture != protected && gate.mode == QR_MIC_PREROLL);
    CHECK(qr_mic_preroll(&gate, &up, FRAME, release + 32000));
    CHECK(qr_frame_push(&up, frame, FRAME, &dropped));
    CHECK(!qr_mic_can_send(&gate, capture) && !qr_mic_accept_vad(&gate, release + 33000));
    int64_t authenticated = release + WINDOW - 1;
    CHECK(qr_mic_promote(&gate, &up, authenticated));
    CHECK(!qr_mic_connecting(&gate) && qr_mic_can_send(&gate, capture));
    CHECK(!qr_mic_can_send(&gate, protected) && !qr_mic_accept_vad(&gate, authenticated - 1));
    CHECK(qr_mic_accept_vad(&gate, authenticated));
    CHECK(qr_pcm_read(&up, out, FRAME) == FRAME && !memcmp(frame, out, sizeof(frame)));

    // Every failure discards both complete frames and the capture worker's
    // incomplete frame. A later success cannot promote a failed attempt.
    for (int failure = 0; failure < 6; ++failure) {
        qr_mic_switch(&gate, QR_MIC_WAKING, &up);
        CHECK(qr_mic_release(&gate, false, false, false, release, release));
        capture = gate.epoch;
        CHECK(qr_mic_preroll(&gate, &up, FRAME, release + 32000));
        CHECK(qr_frame_push(&up, frame, FRAME, &dropped));
        if (failure == 0) {
            CHECK(!qr_mic_promote(&gate, &up, release + WINDOW)); // RX while mic is blocked
            CHECK(probe.continuing && !up.count);
            qr_wake_probe_restart(&probe);
            CHECK(probe.active && !probe.continuing && !probe.voiced && !probe.quiet_frames);
            probe.active = false;
            qr_wake_probe_restart(&probe);
            CHECK(!probe.active);
        } else if (failure == 1) {
            CHECK(!qr_mic_preroll(&gate, &up, FRAME, release + WINDOW));
        } else if (failure == 2) {
            CHECK(!qr_mic_preroll(&gate, &up, FRAME, release - 1));
        } else if (failure == 3) {
            for (int k = 1; k < QR_WAKE_FRAMES - 1; ++k) {
                CHECK(qr_frame_push(&up, frame, FRAME, &dropped));
            }
            CHECK(qr_mic_preroll(&gate, &up, FRAME, authenticated));
            CHECK(!qr_mic_preroll(&gate, &up, FRAME + 1, authenticated)); // includes partial frame
        } else if (failure == 4) {
            qr_mic_abort_preroll(&gate, &up); // I/O, AEC or cancellation
        } else {
            qr_mic_switch(&gate, QR_MIC_OFFLINE, &up); // failed handshake
        }
        CHECK(!up.count && gate.epoch != capture && !qr_mic_can_send(&gate, capture));
        CHECK(!qr_mic_release(&gate, false, false, false, release, authenticated));
        CHECK(!qr_mic_preroll(&gate, &up, FRAME, authenticated));
        CHECK(!qr_mic_promote(&gate, &up, authenticated));
        qr_mic_switch(&gate, QR_MIC_HOLD, &up); // retry starts empty
        CHECK(qr_mic_release(&gate, false, false, false, 0, authenticated));
        CHECK(!qr_mic_can_send(&gate, capture) && !qr_pcm_read(&up, out, FRAME));
    }
    qr_mic_switch(&gate, QR_MIC_ANSWER, &up);
    CHECK(!qr_mic_preroll(&gate, &up, FRAME, release) && !qr_mic_promote(&gate, &up, release));
    CHECK(gate.mode == QR_MIC_ANSWER && !up.count && !dropped);
}

static void check_natural_turn(void)
{
    const int64_t wake_us = INT64_C(86400000000);
    const unsigned seeds[] = {QR_WAKE_LOCAL_FRAMES, QR_WAKE_QUIET_FRAMES};
    for (size_t i = 0; i < COUNT(seeds); ++i) {
        qr_turn_t local = {0};
        qr_turn_seed_wake(&local, seeds[i], wake_us);
        CHECK(qr_turn_decide(&local, true, 1500, 2000, true, wake_us + 32000) == QR_TURN_STAGE);
        local = (qr_turn_t){0};
        qr_turn_seed_wake(&local, seeds[i], wake_us);
        CHECK(qr_turn_decide(&local, true, 1500, 2000, true, wake_us + 96001) == QR_TURN_DROP);
    }

    qr_turn_t t = {0};
    qr_turn_result_t result = QR_TURN_DROP;
    int64_t now = 0;
    for (int i = 0; i < 24; ++i) {
        result = qr_turn_decide(&t, true, 1500, 0, false, now += 32000);
        CHECK(result == QR_TURN_DROP); // No quiet onset.
    }
    for (int pass = 0; pass < 3; ++pass) {
        t = (qr_turn_t){0};
        for (int i = 0; i < 4; ++i) qr_turn_decide(&t, false, 36, 0, false, now += 32000);
        for (int i = 0; i < (pass ? 18 : 11); ++i) {
            result = qr_turn_decide(&t, true, pass == 2 ? 360 : pass ? 1500 : 500,
                                    pass ? 2000 : 0, pass != 0, now += 32000);
        }
        CHECK(result == (pass == 2 ? QR_TURN_DROP : QR_TURN_TAKE));
    }
    // A changing loudspeaker envelope leaked through AEC, aligned or one frame late.
    for (int lag = 0; lag <= 2; ++lag) {
        t = (qr_turn_t){0};
        for (int i = 0; i < 4; ++i) qr_turn_decide(&t, false, 36, 0, false, now += 32000);
        unsigned previous = 2400;
        for (int i = 0; i < 18; ++i) {
            unsigned ref = 1800 + (i * 7 % 11) * 150;
            unsigned level = lag == 2 ? 1700u + (i * 5 % 7) * 130 : (lag ? previous : ref) * 4 / 5;
            result = qr_turn_decide(&t, true, level, ref, true, now += 32000);
            previous = ref;
        }
        CHECK(result == (lag == 2 ? QR_TURN_TAKE : QR_TURN_DROP));
        if (lag != 2) CHECK(qr_turn_decide(&t, true, 2000, 2500, true, now += 32000) == QR_TURN_DROP);
    }
    int16_t pcm[3] = {1, 2, 3}, storage[3];
    qr_pcm_ring_t up = {.pcm = storage, .capacity = COUNT(storage)};
    qr_mic_gate_t gate = {.mode = QR_MIC_ANSWER};
    CHECK(qr_pcm_write(&up, pcm, 2));
    qr_mic_take_turn(&gate, now, now + 240000);
    CHECK(gate.natural && gate.mode == QR_MIC_STOPPED && !qr_mic_can_send(&gate, gate.epoch));
    CHECK(qr_pcm_write(&up, pcm + 2, 1) && !memcmp(pcm, storage, sizeof(pcm)));
    gate.mode = QR_MIC_HANDOFF;
    CHECK(qr_mic_handoff(&gate, &up, now + 299999) == QR_HANDOFF_WAIT);
    CHECK(qr_mic_handoff(&gate, &up, now + 300000) == QR_HANDOFF_SPEECH && up.count == 3);
    qr_mic_take_turn(&gate, now, now + 320000);
    gate.mode = QR_MIC_CANCELLING;
    qr_mic_switch(&gate, gate.mode, &up); // Late keyword revokes the natural candidate.
    CHECK(!up.count && !gate.natural && gate.mode == QR_MIC_CANCELLING);
}

static void check_interrupt_handoff(void)
{
    enum { FRAME = 512, HIT = 100000, GUARD = HIT + 240000 };
    int16_t storage[4 * FRAME], out[FRAME], speech[FRAME], quiet[FRAME] = {0};
    for (size_t i = 0; i < FRAME; ++i) speech[i] = (i / 40) % 2 ? 250 : -250;
    qr_pcm_ring_t up = {.pcm = storage, .capacity = COUNT(storage)};
    qr_mic_gate_t gate = {0};
    qr_mic_switch(&gate, QR_MIC_STOPPED, &up);
    gate.stop_us = HIT;
    uint32_t epoch = gate.epoch;
    // Preserve a quiet onset, but never release on residual sound alone.
    CHECK(qr_mic_stage_interrupt(&gate, &up, quiet, FRAME, GUARD - 32000, GUARD));
    gate.mode = QR_MIC_CANCELLING;
    CHECK(qr_mic_stage_interrupt(&gate, &up, speech, FRAME, GUARD + 32000, GUARD));
    CHECK(qr_mic_stage_interrupt(&gate, &up, speech, FRAME, GUARD + 64000, GUARD));
    CHECK(qr_mic_handoff(&gate, &up, GUARD + 64000) == QR_HANDOFF_WAIT);
    CHECK(!qr_mic_can_send(&gate, epoch) && !qr_mic_accept_vad(&gate, GUARD + 64000));
    gate.mode = QR_MIC_HANDOFF;
    CHECK(qr_mic_handoff(&gate, &up, GUARD + 65000) == QR_HANDOFF_SPEECH);
    CHECK(qr_mic_can_send(&gate, epoch) && !qr_mic_accept_vad(&gate, GUARD + 64000));
    CHECK(qr_pcm_read(&up, out, FRAME) == FRAME && !memcmp(out, quiet, sizeof(out)));
    CHECK(qr_pcm_read(&up, out, FRAME) == FRAME && !memcmp(out, speech, sizeof(out)));
    // A level 200 Hz short answer ends before the echo guard. Release only
    // at the deadline, or drop everything on disconnect during cancellation.
    for (int disconnect = 0; disconnect < 2; ++disconnect) {
        qr_mic_switch(&gate, QR_MIC_HANDOFF, &up);
        gate.stop_us = HIT;
        CHECK(qr_mic_stage_interrupt(&gate, &up, speech, FRAME, GUARD - 64000, GUARD));
        CHECK(qr_mic_stage_interrupt(&gate, &up, speech, FRAME, GUARD - 32000, GUARD));
        CHECK(qr_mic_stage_interrupt(&gate, &up, quiet, FRAME, GUARD - 1, GUARD));
        CHECK(qr_mic_handoff(&gate, &up, GUARD - 1) == QR_HANDOFF_WAIT && !qr_mic_can_send(&gate, gate.epoch));
        if (disconnect) {
            epoch = gate.epoch;
            qr_mic_switch(&gate, QR_MIC_OFFLINE, &up);
            CHECK(qr_mic_handoff(&gate, &up, GUARD) == QR_HANDOFF_WAIT && !up.count && gate.epoch != epoch);
        } else {
            CHECK(qr_mic_handoff(&gate, &up, GUARD) == QR_HANDOFF_SPEECH && up.count == 3 * FRAME);
        }
    }
    for (int pulse = 0; pulse < 2; ++pulse) {
        qr_mic_switch(&gate, QR_MIC_HANDOFF, &up);
        gate.stop_us = HIT;
        CHECK(qr_mic_stage_interrupt(&gate, &up, quiet, FRAME, GUARD - 1, GUARD));
        CHECK(qr_mic_stage_interrupt(&gate, &up, pulse ? speech : quiet, FRAME, GUARD + 32000, GUARD));
        CHECK(qr_mic_stage_interrupt(&gate, &up, quiet, FRAME, GUARD + 64000, GUARD));
        CHECK(qr_mic_handoff(&gate, &up, HIT + 350000) == QR_HANDOFF_WAIT);
        CHECK(qr_mic_handoff(&gate, &up, HIT + 500000) == QR_HANDOFF_CUE);
        CHECK(!up.count && gate.mode == QR_MIC_HOLD);
        CHECK(qr_mic_handoff(&gate, &up, HIT + 550000) == QR_HANDOFF_WAIT);
    }
    qr_mic_switch(&gate, QR_MIC_HANDOFF, &up);
    gate.stop_us = HIT;
    CHECK(qr_mic_stage_interrupt(&gate, &up, speech, FRAME, GUARD + 32000, GUARD));
    CHECK(qr_mic_stage_interrupt(&gate, &up, speech, FRAME, GUARD + 64000, GUARD));
    CHECK(qr_mic_handoff(&gate, &up, HIT + 1280000) == QR_HANDOFF_ABORT && !up.count);
    // Steady noise and a slow WS cancellation still give one cue, with TX blocked.
    qr_mic_switch(&gate, QR_MIC_CANCELLING, &up);
    gate.stop_us = HIT;
    for (size_t i = 0; i < FRAME; ++i) speech[i] = (i / 160) % 2 ? 250 : -250;
    CHECK(qr_mic_stage_interrupt(&gate, &up, speech, FRAME, GUARD + 32000, GUARD));
    CHECK(qr_mic_stage_interrupt(&gate, &up, speech, FRAME, GUARD + 64000, GUARD));
    CHECK(qr_mic_handoff(&gate, &up, HIT + 500000) == QR_HANDOFF_CUE && !up.count);
    CHECK(gate.cue_sent && gate.mode == QR_MIC_CANCELLING && !qr_mic_can_send(&gate, gate.epoch));
    CHECK(qr_mic_handoff(&gate, &up, HIT + 550000) == QR_HANDOFF_WAIT);
}

static void check_mic_gate(void)
{
    int16_t storage[8], out[8];
    int16_t clean[] = {10, 20, 30, 40, 50};
    qr_pcm_ring_t up = {.pcm = storage, .capacity = COUNT(storage)};
    qr_mic_gate_t gate = {0};
    CHECK(!qr_mic_can_send(&gate, gate.epoch));
    qr_mic_switch(&gate, QR_MIC_HOLD, &up);
    CHECK(!qr_mic_release(&gate, true, false, false, 0, 1)); // wake cue
    CHECK(qr_mic_release(&gate, false, false, false, 0, 2));
    uint32_t first = gate.epoch;
    CHECK(qr_mic_can_send(&gate, first));
    CHECK(qr_pcm_write(&up, clean, COUNT(clean)));
    // A captured half frame, a dequeued TX frame and a queued frame all expire.
    qr_mic_switch(&gate, QR_MIC_ANSWER, &up);
    CHECK(!up.count && !qr_mic_can_send(&gate, first));
    CHECK(!qr_mic_can_send(&gate, gate.epoch));
    CHECK(!qr_mic_release(&gate, false, false, false, 0, 3)); // prebuffer or starvation
    CHECK(!qr_mic_accept_vad(&gate, 4));
    gate.mode = QR_MIC_DRAIN;
    uint32_t in_flight = gate.epoch;
    CHECK(!qr_mic_release(&gate, true, false, false, 0, 5));  // queued or RX DMA
    CHECK(!qr_mic_release(&gate, false, true, false, 0, 6));  // in-flight I2S
    CHECK(!qr_mic_release(&gate, false, false, true, 0, 7));  // PA drain
    CHECK(!qr_mic_release(&gate, false, false, false, 9, 8)); // AEC residual
    CHECK(qr_mic_release(&gate, false, false, false, 9, 9));
    CHECK(!qr_mic_can_send(&gate, first) && !qr_mic_can_send(&gate, in_flight));
    CHECK(!qr_mic_accept_vad(&gate, 8) && qr_mic_accept_vad(&gate, 9));
    CHECK(qr_mic_can_send(&gate, gate.epoch) && !qr_pcm_read(&up, out, COUNT(out)));

    qr_wake_queue_t local = {.ring = {.pcm = storage, .capacity = COUNT(storage)}};
    qr_wake_reset(&local, true);
    qr_mic_switch(&gate, QR_MIC_ANSWER, &up);
    uint32_t stale = local.epoch;
    qr_wake_push_mono(&local, clean, COUNT(clean));
    qr_wake_push_mono(&local, clean, COUNT(clean)); // reset on missed inference
    CHECK(!qr_wake_latch(&local, stale));
    CHECK(qr_pcm_read(&local.ring, out, COUNT(out)) == COUNT(clean));
    CHECK(!memcmp(out, clean, sizeof(clean)));
    uint32_t hit = local.epoch;
    CHECK(qr_wake_latch(&local, hit) && !qr_wake_latch(&local, hit));
    qr_mic_switch(&gate, QR_MIC_STOPPED, &up);
    CHECK(!qr_mic_release(&gate, false, false, false, 0, 10));
    qr_mic_switch(&gate, QR_MIC_CANCELLING, &up);
    CHECK(!qr_mic_release(&gate, false, false, false, 0, 11));
    qr_mic_switch(&gate, QR_MIC_HOLD, &up);
    CHECK(!qr_mic_release(&gate, true, false, false, 0, 12)); // interrupt cue
    CHECK(qr_mic_release(&gate, false, false, false, 13, 13));
    CHECK(!qr_mic_can_send(&gate, first) && qr_mic_can_send(&gate, gate.epoch));

    // A completed command may still be revoked before its audio drains. Never
    // send a frame between drain completion and sleep or a light-tool followup.
    qr_mic_switch(&gate, QR_MIC_DRAIN, &up);
    gate.tool_pending = true;
    CHECK(qr_mic_release(&gate, false, false, false, 0, 14));
    CHECK(gate.tool_pending && !qr_mic_can_send(&gate, gate.epoch));
    CHECK(!qr_mic_accept_vad(&gate, 14));
    qr_mic_switch(&gate, QR_MIC_HOLD, &up);
    CHECK(!gate.tool_pending && qr_mic_release(&gate, false, false, false, 0, 15));
    CHECK(qr_mic_can_send(&gate, gate.epoch));
    qr_mic_switch(&gate, QR_MIC_DRAIN, &up);
    gate.tool_pending = true;
    qr_mic_switch(&gate, QR_MIC_STOPPED, &up);
    CHECK(!gate.tool_pending && !qr_mic_can_send(&gate, gate.epoch));

    uint32_t previous = gate.epoch;
    qr_mic_switch(&gate, QR_MIC_OFFLINE, &up);
    qr_wake_reset(&local, true);
    CHECK(!qr_wake_latch(&local, hit));
    CHECK(!qr_mic_can_send(&gate, previous));
    qr_mic_switch(&gate, QR_MIC_HOLD, &up);
    CHECK(qr_mic_release(&gate, false, false, false, 0, 16));
    CHECK(!qr_mic_can_send(&gate, previous) && qr_mic_can_send(&gate, gate.epoch));
}

static void check_ready_cue(void)
{
    int16_t all[QR_CUE_SAMPLES + 2], blocks[QR_CUE_SAMPLES];
    qr_ready_cue(all, COUNT(all), 0);
    for (size_t i = 0; i < COUNT(blocks); i += 256) {
        qr_ready_cue(blocks + i, 256, i);
    }
    CHECK(!memcmp(all, blocks, sizeof(blocks)));
    CHECK(!all[0] && !all[QR_CUE_SAMPLES - 1] && !all[QR_CUE_SAMPLES] && !all[QR_CUE_SAMPLES + 1]);
    CHECK(all[4] > 0 && all[4] < all[260] && all[260] == 1024);
    CHECK(all[QR_CUE_SAMPLES - 4] < 0 && all[QR_CUE_SAMPLES - 4] > -32);
    for (size_t i = 0; i < COUNT(blocks); ++i) {
        CHECK(abs(all[i]) <= 1024);
    }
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

// Deterministic timing stress, not a recording. Each packet carries its absolute
// sample position so a repeated, skipped or reordered block fails the replay.
static const unsigned gaps_ms[] = {418, 648, 658, 1072};
enum trace { RECOVER, SLOW, FAST };

// A zero rate uses the former fixed gates at 24 kHz for a side-by-side baseline.
static unsigned replay_down(enum trace trace, unsigned seconds, size_t rebuffer, unsigned phase, unsigned rate,
                            bool timed)
{
    static const unsigned duration[] = {32, 64, 160, 320, 96, 192, 128, 224};
    static int16_t storage[QR_CLOUD_RATE * QR_PLAYBACK_SECONDS], delta[320 * 24], block[384];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = QR_CLOUD_RATE * seconds},
                     .prebuffer = QR_PREBUFFER_SAMPLES, .rebuffer = rebuffer};
    if (rate) {
        CHECK(qr_jitter_configure(&j, rate));
    }
    const size_t per_ms = rate ? rate / 1000 : 24;
    const size_t tick = per_ms * 16;
    CHECK(j.ring.capacity <= COUNT(storage));
    unsigned packet = 0, due = 0, nominal = 0, silent = 0, first = 0;
    unsigned gap = 0, longest = 0;
    size_t sent = 0, played = 0, peak = 0;
    bool end = false;
    for (unsigned ms = 0; ms < 90000 && !end; ms += 16) {
        const int64_t now_us = timed ? ms * 1000 + 1 : 0;
        while (packet < 240 && due <= ms) {
            unsigned length = duration[packet % COUNT(duration)];
            size_t samples = packet == 239 ? 113 : length * per_ms;
            for (size_t i = 0; i < samples; ++i) {
                delta[i] = (int16_t)((sent + i) % 30001);
            }
            if (!qr_jitter_push(&j, delta, samples, now_us)) {
                CHECK(trace == FAST && j.ring.count + samples > j.ring.capacity);
                printf("down fast %us overflow at %ums\n", seconds, ms);
                return UINT_MAX;
            }
            sent += samples;
            if (j.ring.count > peak) {
                peak = j.ring.count;
            }
            nominal += length;
            ++packet;
            if (trace == FAST) {
                due = nominal * 2 / 3;
            } else if (packet % 8 == 0) {
                due += gaps_ms[(phase + packet / 8 - 1) % COUNT(gaps_ms)];
            } else if (trace == RECOVER) {
                // Several delayed deltas can arrive in one playback tick.
                due = nominal > due ? nominal : due;
            } else {
                due += length;
            }
            j.finished = packet == 240;
        }
        size_t got = qr_jitter_pull(&j, block, tick, &end, now_us);
        if (got) {
            if (!played) {
                first = ms;
            }
            gap = 0;
        } else if (played) {
            silent += 16;
            gap += 16;
            if (gap > longest) {
                longest = gap;
            }
        }
        CHECK(!got || got == (end ? 113 : tick));
        for (size_t i = 0; i < got; ++i) {
            if (block[i] != (int16_t)((played + i) % 30001)) {
                CHECK(false);
            }
        }
        played += got;
    }
    CHECK(end && sent == played && packet == 240 && !j.ring.count);
    CHECK(j.stall_ms == silent && j.worst_stall_ms == longest);
    if (trace == RECOVER) {
        CHECK(first == 1424 && !silent);
    } else if (trace == SLOW) {
        static const unsigned first_ms[] = {1456, 1680, 1696, 2096};
        if (timed && rate == QR_CLOUD_RATE) {
            // The same six stalls can shift in time. Phase 1 has more total
            // silence and phase 2 a longer individual gap than the fixed gate.
            static const unsigned extra_ms[] = {0, 224, 224, 224};
            static const unsigned silence_ms[] = {13104, 13472, 12816, 13088};
            static const unsigned worst_ms[] = {2256, 2400, 2512, 2256};
            CHECK(first == first_ms[phase] + extra_ms[phase] && first <= first_ms[phase] + 480);
            CHECK(silent == silence_ms[phase] && longest == worst_ms[phase]);
        } else {
            CHECK(first == first_ms[phase] && longest <= (rate ? 2416u : 3000u) && silent <= 13400);
        }
    }
    printf("down trace=%d phase=%u hz=%u timed=%d resume=%zums first=%ums peak=%zums stalls=%u silence=%ums worst=%ums\n",
           trace, phase, rate, timed, (j.rebuffer ? j.rebuffer : j.prebuffer) / per_ms, first, peak / per_ms,
           (unsigned)j.underflows, silent, longest);
    return j.underflows;
}

static unsigned replay_up(unsigned frames, bool severe)
{
    static int16_t storage[512 * QR_UPLINK_FRAMES], frame[512];
    qr_pcm_ring_t q = {.pcm = storage, .capacity = frames * COUNT(frame)};
    CHECK(q.capacity <= COUNT(storage));
    uint32_t dropped = 0;
    unsigned produced = 0, read = 0, peak = 0;
    for (unsigned ms = 0; ms < 32768; ms += 16) {
        if (!(ms % 32)) {
            frame[0] = frame[511] = (int16_t)produced++;
            CHECK(qr_frame_push(&q, frame, COUNT(frame), &dropped));
            if (q.count / COUNT(frame) > peak) {
                peak = q.count / COUNT(frame);
            }
        }
        unsigned stall = severe ? 2080 : gaps_ms[(ms / 4096) % COUNT(gaps_ms)];
        if (ms % 4096 < stall) {
            continue;
        }
        // A sender recovering from a stall can take a 64 ms pair per tick.
        for (unsigned i = 0; i < 2 && q.count; ++i) {
            CHECK(qr_pcm_read(&q, frame, COUNT(frame)) == COUNT(frame));
            CHECK(frame[0] == (int16_t)(read + dropped) && frame[511] == frame[0]);
            ++read;
        }
    }
    CHECK(read + dropped == produced && !q.count);
    // Disconnect during a backlog. A later session must observe only its own PCM.
    CHECK(qr_frame_push(&q, frame, COUNT(frame), &dropped));
    qr_pcm_clear(&q);
    frame[0] = -1;
    CHECK(qr_frame_push(&q, frame, COUNT(frame), &dropped));
    CHECK(qr_pcm_read(&q, frame, COUNT(frame)) == COUNT(frame) && frame[0] == -1 && !q.count);
    printf("up frames=%u severe=%d peak=%u drops=%u/%u\n", frames, severe, peak, (unsigned)dropped, produced);
    return dropped;
}

// Deliver 160 ms per 96 ms and optionally inject a historical network gap
// immediately after the earliest eligible start. Verify every output sample.
static unsigned replay_steady(unsigned rate, bool timed, unsigned gap)
{
    enum { PACKETS = 12, SPACING = 96 };
    static int16_t storage[QR_REBUFFER_SAMPLES], input[QR_CLOUD_BLOCK * 10], out[QR_CLOUD_BLOCK];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}};
    CHECK(qr_jitter_configure(&j, rate));
    const size_t packet = j.block * 10;
    unsigned first = UINT_MAX, due = 0, sent = 0;
    size_t played = 0;
    bool end = false;
    for (unsigned ms = 0; ms < 5000 && !end; ms += QR_BLOCK_MS) {
        int64_t now = timed ? ms * 1000 + 1 : 0;
        if (sent < PACKETS && ms == due) {
            for (size_t k = 0; k < packet; ++k) {
                input[k] = (int16_t)((sent * packet + k) % 30001);
            }
            CHECK(qr_jitter_push(&j, input, packet, now));
            ++sent;
            due += sent == 7 ? gap : SPACING;
            j.finished = sent == PACKETS;
        }
        int64_t start = qr_jitter_origin(&j);
        size_t n = qr_jitter_pull(&j, out, j.block, &end, now);
        if (n && !played) {
            CHECK(start == (timed ? 1 : 0));
            first = ms;
        } else if (played) {
            CHECK(!start && n == j.block);
        }
        for (size_t k = 0; k < n; ++k) {
            if (out[k] != (int16_t)((played + k) % 30001)) {
                CHECK(false);
            }
        }
        played += n;
    }
    CHECK(end && played == packet * PACKETS && !j.underflows && !j.stall_ms && !qr_jitter_origin(&j));
    printf("steady hz=%u timed=%d gap=%ums first=%ums stalls=%u\n", rate, timed, gap, first,
           (unsigned)j.underflows);
    return first;
}

static void check_greeting_start(unsigned rate)
{
    static int16_t storage[QR_REBUFFER_SAMPLES], input[QR_CLOUD_BLOCK * 20], out[QR_CLOUD_BLOCK];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}};
    CHECK(qr_jitter_configure(&j, rate));
    const size_t packet = 10 * j.block;
    bool end;
    j.greeting = true;
    CHECK(qr_jitter_push(&j, input, 2 * packet, 1));
    CHECK(!qr_jitter_pull(&j, out, j.block, &end, 1)); // One packet is insufficient.
    qr_jitter_reset(&j);
    CHECK(!j.greeting);
    j.greeting = true;
    CHECK(qr_jitter_push(&j, input, packet, 1));
    CHECK(qr_jitter_push(&j, input, packet, 96001));
    CHECK(qr_jitter_pull(&j, out, j.block, &end, 112001) == j.block && !end && !j.greeting);
    while (j.ring.count) {
        CHECK(qr_jitter_pull(&j, out, j.block, &end, 112001) == j.block);
    }
    CHECK(!qr_jitter_pull(&j, out, j.block, &end, 432001) && j.stalls == 1);
    CHECK(qr_jitter_push(&j, input, 2 * packet, 528001));
    CHECK(!qr_jitter_pull(&j, out, j.block, &end, 528001));

    qr_jitter_reset(&j);
    j.greeting = true;
    CHECK(qr_jitter_push(&j, input, packet, 1));
    CHECK(qr_jitter_push(&j, input, packet, 200001));
    CHECK(!qr_jitter_pull(&j, out, j.block, &end, 200001)); // Slow delivery.
    j.finished = true;
    CHECK(qr_jitter_push(&j, input, packet, 300001) && !j.greeting);
    CHECK(qr_jitter_pull(&j, input, 2 * packet, &end, 300001) == 2 * packet && end);
    CHECK(qr_jitter_push(&j, input, packet, 396001));
    CHECK(!qr_jitter_pull(&j, out, j.block, &end, 396001)); // Same ring, ordinary follow-up.
}

static void check_steady_start(unsigned rate)
{
    CHECK(replay_steady(rate, false, 96) == 672);
    CHECK(replay_steady(rate, true, 96) == 576);
    CHECK(replay_steady(rate, true, 1072) == 576);
    static int16_t storage[QR_REBUFFER_SAMPLES], input[QR_PREBUFFER_SAMPLES], out[QR_CLOUD_BLOCK];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}};
    CHECK(qr_jitter_configure(&j, rate));
    const size_t packet = j.block * 10;
    bool end;
    // A backlog burst, clock faults, an early outage or inadequate throughput
    // must all keep the old gate, even when later packets are fast.
    static const int offsets[][7] = {
        {0, 0, 192, 288, 384, 480, 576},
        {0, 96, 95, 288, 384, 480, 576},
        {0, 96, 97, 288, 384, 480, 576},
        {0, 280, 352, 432, 496, 560, 624},
        {0, 128, 256, 384, 512, 640, 768},
        {0, 32, 64, 96, 128, 160, 192},
    };
    for (size_t i = 0; i < COUNT(offsets); ++i) {
        qr_jitter_reset(&j);
        for (size_t k = 0; k < COUNT(offsets[i]); ++k) {
            CHECK(qr_jitter_push(&j, input, packet, offsets[i][k] * 1000 + 1));
        }
        int64_t now = offsets[i][6] * 1000 + 1;
        CHECK(!qr_jitter_pull(&j, out, j.block, &end, now) && !end);
        j.finished = true;
        CHECK(qr_jitter_pull(&j, out, j.block, &end, now) == j.block); // Completed replies bypass gating.
    }
    qr_jitter_reset(&j);
    for (int k = 0; k < 7; ++k) {
        CHECK(qr_jitter_push(&j, input, packet, 96000 * k + 1));
    }
    CHECK(!qr_jitter_pull(&j, out, j.block, &end, INT64_MIN)); // Missing or stale playback tick.
    CHECK(!qr_jitter_pull(&j, out, j.block, &end, 576001 + 32001));
    qr_jitter_reset(&j); // Keyword stop discards both PCM and timing evidence.
    CHECK(!j.ring.count && !j.cadence_us && !qr_jitter_origin(&j));
    CHECK(qr_jitter_push(&j, input, j.prebuffer, 1));
    while (j.ring.count) {
        CHECK(qr_jitter_pull(&j, out, j.block, &end, 1) == j.block);
    }
    CHECK(!qr_jitter_pull(&j, out, j.block, &end, 1280001) && j.stalls == 1);
    for (int k = 0; k < 7; ++k) {
        CHECK(qr_jitter_push(&j, input, packet, 1280001 + 96000 * k));
    }
    CHECK(!qr_jitter_origin(&j) && !qr_jitter_pull(&j, out, j.block, &end, 1856001));
    CHECK(qr_jitter_push(&j, input, packet, 1952001));
    CHECK(qr_jitter_pull(&j, out, j.block, &end, 1952001) == j.block);
}

static void check_slow_start(void)
{
    enum {
        BASE = QR_PREBUFFER_SAMPLES,
        TARGET = QR_CLOUD_RATE * 1600 / 1000,
        SECOND = QR_CLOUD_RATE * 82 / 100, // Exactly 0.82x over one second.
        FIRST = BASE - SECOND,
        BLOCK = QR_CLOUD_BLOCK,
    };
    static int16_t storage[BASE + FIRST], data[TARGET];
    int16_t out[BLOCK];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}};
    bool end;
    const int64_t gate = 1000002;
    CHECK(qr_jitter_configure(&j, QR_CLOUD_RATE));
    CHECK(qr_jitter_push(&j, data, FIRST, 1));
    CHECK(qr_jitter_push(&j, data, SECOND, gate - 1));
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end, gate - 1) == BLOCK && !end);

    // One microsecond slower triggers the hold. Every initial tick is silent
    // without counting a stall. No more data arrives before the 480 ms cap.
    qr_jitter_reset(&j);
    CHECK(qr_jitter_push(&j, data, FIRST, 1));
    CHECK(qr_jitter_push(&j, data, SECOND, gate));
    for (int tick = 0; tick < 30; ++tick) {
        CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, gate + 16000 * tick) && !end);
        CHECK(j.ring.count == BASE && !j.wait_blocks && !j.underflows && !j.stall_ms);
    }
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, gate + 479999));
    CHECK(qr_jitter_origin(&j) == 1); // Slow-start ticks cannot overwrite the first PCM time.
    for (int i = 0; i < BASE / BLOCK; ++i) {
        CHECK(qr_jitter_pull(&j, out, BLOCK, &end, gate + 480000 + i * 16000) == BLOCK);
    }
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, gate + 1760000) && j.underflows == 1);
    CHECK(qr_jitter_push(&j, data, BASE, gate + 4000000));
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end, gate + 4000000) == BLOCK); // Ordinary restart.

    CHECK(qr_jitter_configure(&j, QR_CLOUD_RATE));
    CHECK(qr_jitter_push(&j, data, FIRST, 1));
    CHECK(qr_jitter_push(&j, data, SECOND, gate));
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, gate));
    CHECK(qr_jitter_push(&j, data, TARGET - BASE - 1, gate + 1000));
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, gate + 1000));
    CHECK(qr_jitter_push(&j, data, 1, gate + 2000));
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end, gate + 2000) == BLOCK);

    // A completed stream must bypass the hold. A follow-up queued behind
    // its tail gets a fresh estimate, excluding the old prefix.
    qr_jitter_reset(&j);
    CHECK(qr_jitter_push(&j, data, FIRST, 1));
    CHECK(qr_jitter_push(&j, data, SECOND, gate));
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, gate));
    j.finished = true;
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end, gate + 1) == BLOCK && !end);
    CHECK(qr_jitter_push(&j, data, FIRST, gate + 2) && j.draining);
    CHECK(!qr_jitter_origin(&j));
    for (int i = 1; i < BASE / BLOCK; ++i) {
        CHECK(qr_jitter_pull(&j, out, BLOCK, &end, gate + 16000 * i) == BLOCK);
    }
    CHECK(end && !j.draining && j.ring.count == FIRST);
    CHECK(qr_jitter_origin(&j) == gate + 2);
    CHECK(qr_jitter_push(&j, data, SECOND, gate + 1280000));
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, gate + 1280000) && !end);
    CHECK(!j.underflows && !j.stall_ms);
    qr_jitter_reset(&j);
    CHECK(!j.startup_us && !j.first_samples && !j.hold_us);
    CHECK(qr_jitter_push(&j, data, BASE, 1));
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end, gate) == BLOCK);

    const int64_t invalid[] = {0, INT64_MIN, gate - 1, gate, gate + 5000};
    for (size_t i = 0; i < COUNT(invalid); ++i) {
        qr_jitter_reset(&j);
        CHECK(qr_jitter_push(&j, data, FIRST, 1));
        CHECK(qr_jitter_push(&j, data, SECOND, gate));
        CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, gate));
        CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, gate + 5000));
        CHECK(qr_jitter_pull(&j, out, BLOCK, &end, invalid[i]) == BLOCK);
    }
    qr_jitter_reset(&j);
    CHECK(qr_jitter_push(&j, data, FIRST, 1));
    CHECK(qr_jitter_push(&j, data, SECOND, INT64_MAX - 480000));
    CHECK(!qr_jitter_pull(&j, out, BLOCK, &end, INT64_MAX - 480000));
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end, INT64_MAX) == BLOCK);
    qr_jitter_reset(&j);
    j.ring.capacity = TARGET - 1;
    CHECK(qr_jitter_push(&j, data, FIRST, 1));
    CHECK(qr_jitter_push(&j, data, SECOND, gate));
    CHECK(qr_jitter_pull(&j, out, BLOCK, &end, gate) == BLOCK);
}

static void check_turn_boundaries(void)
{
    int16_t storage[24], in[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9}, out[4];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}, .prebuffer = 8, .rebuffer = 12};
    bool end;
    for (unsigned i = 1; i <= 2; ++i) {
        CHECK(qr_jitter_push(&j, in, 8, 0));
        CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && !end);
        CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && !end);
        CHECK(!qr_jitter_pull(&j, out, 4, &end, 0) && j.underflows == i && !end);
    }
    CHECK(qr_jitter_push(&j, in, 9, 0));
    CHECK(!qr_jitter_pull(&j, out, 4, &end, 0) && !end);
    CHECK(qr_jitter_push(&j, in, 3, 0));
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && !end);
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && !end);
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && !end);
    CHECK(!qr_jitter_pull(&j, out, 4, &end, 0) && j.underflows == 3 && !end);
    CHECK(qr_jitter_push(&j, in, 9, 0));
    // A tool finishes the first stream and adds a follow-up before playback runs.
    j.finished = true;
    qr_jitter_stats_t stats = qr_jitter_take_stats(&j);
    CHECK(stats.underflows == 3 && stats.stall_ms == 64 && stats.worst_stall_ms == 32);
    CHECK(!qr_jitter_push(&j, in, 16, 0) && j.finished);
    CHECK(qr_jitter_push(&j, in + 1, 2, 0));
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && !end && out[0] == 1);
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && !end && out[3] == 8);
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 1 && end && out[0] == 9);
    CHECK(!qr_jitter_pull(&j, out, 4, &end, 0) && !end && !j.underflows);
    CHECK(qr_jitter_push(&j, in + 3, 6, 0));
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && out[0] == 2 && !end);
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 4 && out[3] == 9 && !end);
    // Exactly aligned finish must still signal a filter flush before new PCM.
    j.finished = true;
    CHECK(qr_jitter_push(&j, in, 1, 0));
    CHECK(!qr_jitter_pull(&j, out, 4, &end, 0) && end && !j.underflows);
    j.finished = true;
    CHECK(qr_jitter_push(&j, in, 8, 0));
    qr_jitter_reset(&j); // VAD cancellation discards both the tail and its successor.
    CHECK(!j.draining && !j.stalls && !j.ring.count && !j.finished);
    CHECK(qr_jitter_push(&j, in + 7, 2, 0));
    j.finished = true;
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 2 && end && out[0] == 8 && out[1] == 9);
    CHECK(!qr_jitter_pull(&j, out, 4, &end, 0) && !end && !j.underflows);
    // Two complete short turns queued before the next tick must both bypass startup.
    CHECK(qr_jitter_push(&j, in, 1, 0));
    j.finished = true;
    CHECK(qr_jitter_push(&j, in + 1, 1, 0));
    j.finished = true;
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 1 && end && out[0] == 1);
    CHECK(qr_jitter_pull(&j, out, 4, &end, 0) == 1 && end && out[0] == 2);
    CHECK(!j.ring.count && !j.underflows && !j.finished);
    CHECK(!j.stall_ms && !j.worst_stall_ms);
}

static void check_stall_stats(unsigned rate)
{
    static int16_t storage[QR_REBUFFER_SAMPLES], pcm[QR_PREBUFFER_SAMPLES], out[QR_CLOUD_BLOCK];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}};
    CHECK(qr_jitter_configure(&j, rate));
    const size_t block = j.block;
    bool end;
    const unsigned waits[] = {0, 1, 203};
    for (size_t i = 0; i < COUNT(waits); ++i) {
        // Idle time and initial buffering are never charged, even after a previous stall.
        CHECK(!qr_jitter_pull(&j, out, block, &end, 0) && !end);
        CHECK(qr_jitter_push(&j, pcm, j.prebuffer - 1, 0));
        CHECK(!qr_jitter_pull(&j, out, block, &end, 0) && !end);
        CHECK(qr_jitter_push(&j, pcm, 1, 0));
        while (j.ring.count) {
            CHECK(qr_jitter_pull(&j, out, block, &end, 0) == block && !end);
        }
        for (unsigned k = 0; k < waits[i]; ++k) {
            CHECK(!qr_jitter_pull(&j, out, block, &end, 0) && !end);
        }
        j.finished = true;
        qr_jitter_stats_t stats = qr_jitter_take_stats(&j);
        CHECK(stats.underflows == (waits[i] != 0) && stats.stall_ms == waits[i] * 16 &&
              stats.worst_stall_ms == stats.stall_ms);
        CHECK(!qr_jitter_pull(&j, out, block, &end, 0) && end);
        stats = qr_jitter_take_stats(&j);
        CHECK(!stats.underflows && !stats.stall_ms && !stats.worst_stall_ms);
    }

    // Interrupt during starvation, then reconfigure before the next DMA tick.
    CHECK(qr_jitter_push(&j, pcm, j.prebuffer, 0));
    while (j.ring.count) {
        CHECK(qr_jitter_pull(&j, out, block, &end, 0) == block);
    }
    CHECK(!qr_jitter_pull(&j, out, block, &end, 0));
    CHECK(!qr_jitter_pull(&j, out, block, &end, 0));
    qr_jitter_reset(&j);
    CHECK(!qr_jitter_pull(&j, out, block, &end, 0) && !j.wait_blocks);
    qr_jitter_stats_t stats = qr_jitter_take_stats(&j);
    CHECK(stats.underflows == 1 && stats.stall_ms == 32 && stats.worst_stall_ms == 32);
    CHECK(qr_jitter_configure(&j, rate == QR_NATIVE_RATE ? QR_CLOUD_RATE : QR_NATIVE_RATE));
    CHECK(!qr_jitter_pull(&j, out, j.block, &end, 0) && !j.stall_ms && !j.worst_stall_ms);

    // Counters must not wrap if the producer never returns.
    j.stalls = 1;
    j.wait_blocks = UINT32_MAX / 16 - 1;
    j.stall_ms = j.wait_blocks * 16;
    CHECK(!qr_jitter_pull(&j, out, j.block, &end, 0));
    CHECK(!qr_jitter_pull(&j, out, j.block, &end, 0));
    CHECK(j.stall_ms == UINT32_MAX / 16 * 16 && j.worst_stall_ms == j.stall_ms);
}

static void check_rate_gates(unsigned rate)
{
    static int16_t storage[QR_REBUFFER_SAMPLES], pcm[QR_REBUFFER_SAMPLES], out[QR_CLOUD_BLOCK];
    qr_jitter_t j = {.ring = {.pcm = storage, .capacity = COUNT(storage)}};
    CHECK(!qr_jitter_configure(&j, 0) && !qr_jitter_configure(&j, 22050));
    CHECK(qr_jitter_configure(&j, rate));
    const size_t block = rate * 16 / 1000;
    CHECK(j.block == block && j.prebuffer == 80 * block && j.rebuffer == 135 * block);
    bool end;
    for (unsigned pass = 0; pass < 2; ++pass) {
        CHECK(qr_jitter_push(&j, pcm, 80 * block - 1, 0));
        CHECK(!qr_jitter_pull(&j, out, block, &end, 0) && !end);
        CHECK(qr_jitter_push(&j, pcm, 1, 0));
        for (unsigned k = 0; k < 80; ++k) {
            CHECK(qr_jitter_pull(&j, out, block, &end, 0) == block && !end);
        }
        CHECK(!qr_jitter_pull(&j, out, block, &end, 0) && j.wait_blocks == 1);
    }
    CHECK(qr_jitter_push(&j, pcm, 100 * block - 1, 0));
    for (unsigned k = 1; k < 32; ++k) {
        CHECK(!qr_jitter_pull(&j, out, block, &end, 0));
    }
    CHECK(qr_jitter_push(&j, pcm, 1, 0) && j.wait_blocks == 32);
    for (unsigned k = 0; k < 100; ++k) {
        CHECK(qr_jitter_pull(&j, out, block, &end, 0) == block && !end);
    }
    for (unsigned k = 0; k < 33; ++k) {
        CHECK(!qr_jitter_pull(&j, out, block, &end, 0));
    }
    CHECK(qr_jitter_push(&j, pcm, 100 * block, 0));
    for (unsigned k = 33; k < 140; ++k) {
        CHECK(!qr_jitter_pull(&j, out, block, &end, 0));
    }
    CHECK(j.wait_blocks == 140 && qr_jitter_pull(&j, out, block, &end, 0) == block);
    CHECK(!j.wait_blocks && j.underflows == 3);
    j.finished = true;
    CHECK(qr_jitter_push(&j, pcm, 1, 0) && j.draining);
    CHECK(qr_jitter_configure(&j, rate == QR_NATIVE_RATE ? QR_CLOUD_RATE : QR_NATIVE_RATE));
    CHECK(!j.draining && !j.finished && !j.playing && !j.stalls && !j.wait_blocks &&
          !j.ring.count && !j.underflows && j.block != block);
    CHECK(qr_jitter_push(&j, pcm, 1, 0));
    j.finished = true;
    CHECK(qr_jitter_pull(&j, out, j.block, &end, 0) == 1 && end);
}

static void check_render(unsigned rate, const qr_voice_profile_t *profile)
{
    const size_t block = rate * 16 / 1000;
    int16_t src[QR_CLOUD_BLOCK], dst[QR_NATIVE_BLOCK + 1], expected[QR_NATIVE_BLOCK];
    int16_t ref[QR_NATIVE_BLOCK], mr[QR_NATIVE_BLOCK * 2] = {0};
    qr_pcm_ring_t q = {.pcm = ref, .capacity = COUNT(ref)};
    const size_t tails[] = {1, block - 1, block};
    for (size_t t = 0; t < COUNT(tails); ++t) {
        qr_playback_dsp_t s = {0};
        qr_resampler_t fir = {0};
        qr_voice_state_t eq = {0};
        for (unsigned k = 0; k < 3; ++k) {
            size_t count = k == 0 ? block : (k == 1 ? tails[t] : 0);
            unsigned gain = k == 0 ? 100 : 35;
            for (size_t i = 0; i < block; ++i) {
                src[i] = (int16_t)((int)((i * 1531u) % 65536u) - 32768);
            }
            dst[QR_NATIVE_BLOCK] = 1234;
            qr_render_block(&s, profile, src, block, count, k == 1, dst, gain);
            CHECK(dst[QR_NATIVE_BLOCK] == 1234 && s.active == (k == 0));
            CHECK(s.flush == (k == 1 && (profile || (rate == QR_CLOUD_RATE && t != 0))));
            for (size_t i = count; i < block; ++i) {
                CHECK(!src[i]);
            }
            if (rate == QR_CLOUD_RATE) {
                CHECK(qr_resample_24_to_16(&fir, src, block, expected, gain) == COUNT(expected));
            } else {
                for (size_t i = 0; i < block; ++i) {
                    expected[i] = (int32_t)src[i] * (int32_t)gain / 100;
                }
                CHECK(!memcmp(&s.filter, &fir, sizeof(fir)));
            }
            qr_voice_filter(profile, &eq, expected, COUNT(expected));
            if (k && !s.flush) {
                qr_voice_reset(&eq);
            }
            CHECK(!memcmp(expected, dst, sizeof(expected)));
            qr_ref_write(&q, dst, COUNT(expected), q.capacity);
            qr_ref_read(&q, mr, COUNT(expected));
            for (size_t i = 0; i < COUNT(expected); ++i) {
                CHECK(mr[2 * i + 1] == expected[i] && !mr[2 * i]);
            }
        }
        CHECK(!memcmp(&s.eq, &eq, sizeof(eq)));
        // A missing tick drains the filter now, never requests another flush tick.
        qr_render_block(&s, profile, src, block, block, false, dst, 35);
        qr_render_block(&s, profile, src, block, 0, false, dst, 35);
        CHECK(!s.active && !s.flush);
    }
}

static void check_pcm_layout(void)
{
    size_t samples[] = {512, 512, 256, 512, QR_CLOUD_BLOCK, 256, 512};
    size_t offsets[COUNT(samples)];
    size_t bytes;
    CHECK(qr_pcm_layout(samples, COUNT(samples), offsets, &bytes));
    CHECK(bytes == 5888 && offsets[0] == 0);
    samples[0] = 511;
    samples[1] = 514;
    samples[2] = 257;
    CHECK(qr_pcm_layout(samples, COUNT(samples), offsets, &bytes));
    CHECK(bytes == 5920);
    for (size_t i = 0; i < COUNT(samples); ++i) {
        CHECK((offsets[i] * sizeof(int16_t)) % 16 == 0);
        size_t next = i + 1 == COUNT(samples) ? bytes / sizeof(int16_t) : offsets[i + 1];
        CHECK(next >= offsets[i] + samples[i] && next - offsets[i] - samples[i] < 8);
    }
    CHECK(!qr_pcm_layout(samples, 0, offsets, &bytes));
    samples[0] = 0;
    CHECK(!qr_pcm_layout(samples, COUNT(samples), offsets, &bytes));
    samples[0] = SIZE_MAX;
    CHECK(!qr_pcm_layout(samples, COUNT(samples), offsets, &bytes));
    samples[0] = SIZE_MAX / 2;
    CHECK(!qr_pcm_layout(samples, COUNT(samples), offsets, &bytes));
    samples[0] -= 7;
    CHECK(!qr_pcm_layout(samples, COUNT(samples), offsets, &bytes));
}

int main(void)
{
    check_pcm_layout();
    check_slow_start();
    check_turn_boundaries();
    CHECK(replay_up(8, false) == 118);
    CHECK(replay_up(QR_UPLINK_FRAMES, false) == 0);
    CHECK(replay_up(QR_UPLINK_FRAMES, true) == 208);
    CHECK(replay_down(RECOVER, 12, 0, 0, 0, false) == 0);
    CHECK(replay_down(FAST, 12, 0, 0, 0, false) == UINT_MAX);
    for (unsigned phase = 0; phase < COUNT(gaps_ms); ++phase) {
        CHECK(replay_down(SLOW, 12, 0, phase, 0, false) == 7);
        CHECK(replay_down(SLOW, QR_PLAYBACK_SECONDS, QR_REBUFFER_SAMPLES, phase, 0, false) == 5);
    }
    const unsigned rates[] = {QR_NATIVE_RATE, QR_CLOUD_RATE};
    for (size_t i = 0; i < COUNT(rates); ++i) {
        check_steady_start(rates[i]);
        check_greeting_start(rates[i]);
        check_rate_gates(rates[i]);
        check_stall_stats(rates[i]);
        check_render(rates[i], NULL);
        check_render(rates[i], qr_voice_select("Serena"));
        check_render(rates[i], qr_voice_select("xuxiaoqiao_v3.1"));
        CHECK(replay_down(RECOVER, QR_PLAYBACK_SECONDS, 0, 0, rates[i], true) == 0);
        CHECK(replay_down(FAST, QR_PLAYBACK_SECONDS, 0, 0, rates[i], true) == 0);
        for (unsigned phase = 0; phase < COUNT(gaps_ms); ++phase) {
            CHECK(replay_down(SLOW, QR_PLAYBACK_SECONDS, 0, phase, rates[i], false) <= 6);
            CHECK(replay_down(SLOW, QR_PLAYBACK_SECONDS, 0, phase, rates[i], true) <= 6);
        }
    }
    check_voice_filter();
    check_voice_profiles();
    check_wake_words();
    check_wake_filter();
    check_wake_probe();
    check_wake_stats();
    check_wake_queue();
    check_cue_guard();
    check_wake_preroll();
    check_interrupt_handoff();
    check_natural_turn();
    check_mic_gate();
    check_ready_cue();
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

// SPDX-License-Identifier: Apache-2.0
#include "qr_cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
static int16_t input[48000], output[19200], chunks[19200];

#define CHECK(expr) do { \
    if (!(expr)) { fprintf(stderr, "cache line %d: %s\n", __LINE__, #expr); exit(EXIT_FAILURE); } \
    ++checks; \
} while (0)

const uint8_t *ack_blob(size_t *bytes)
{
    *bytes = 0;
    return NULL;
}

static void check_attack(unsigned hz)
{
    size_t ms = hz / 1000;
    qr_cache_clip_t clip;
    memset(input, 0, sizeof(input));
    for (size_t i = 200 * ms; i < 400 * ms; ++i) input[i] = (i & 16) ? 4096 : -4096;
    CHECK(qr_cache_put(input, 420 * ms, hz));
    CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) && clip.samples == 220 * 16);

    // Near-zero noise, 60 ms of quiet speech, then the same strong body.
    for (size_t i = 0; i < 200 * ms; ++i) {
        int level = i < 140 * ms ? 15 : 192;
        input[i] = (i & 4) ? level : -level;
    }
    CHECK(!qr_cache_put(input, 200 * ms, hz));
    CHECK(qr_cache_put(input, 420 * ms, hz));
    CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) && clip.samples == 280 * 16);
    qr_cache_render(&clip, output, 256, 0);
    int peak = 0;
    for (size_t i = 160; i < 256; ++i) if (abs(output[i]) > peak) peak = abs(output[i]);
    CHECK(peak > 100 && peak < 512);

    // A long weak prefix may add at most 100 ms to the original clip.
    for (size_t i = 0; i < 140 * ms; ++i) input[i] = 192;
    CHECK(!qr_cache_put(input, 200 * ms, hz));
    CHECK(qr_cache_put(input, 420 * ms, hz));
    CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) && clip.samples == 320 * 16);
}

int main(void)
{
    qr_profile_t profile;
    qr_profile_defaults(&profile);
    qr_cache_clip_t clip = {0};
    for (int i = 3000; i < 9000; ++i) input[i] = (i % 96 - 48) * 200;
    qr_cache_init("unknown");
    qr_cache_prepare(&profile);
    CHECK(!qr_cache_put(input, 48000, 24000));
    qr_cache_init("Momo");
    qr_cache_prepare(NULL);
    CHECK(!qr_cache_put(input, 48000, 24000));
    qr_cache_prepare(&profile);
    CHECK(!qr_cache_pick(QR_ACK_WAKE, &clip) && !clip.data);
    CHECK(qr_cache_put(input, 48000, 24000));
    size_t n = qr_cache_pick(QR_ACK_WAKE, &clip);
    CHECK(n % 256 == 0 && n >= clip.samples && clip.samples > 4000 && clip.samples <= 4320);
    qr_cache_render(&clip, output, n, 0);
    CHECK(output[200] > 6000);
    for (size_t i = 0; i < n; i += 160) qr_cache_render(&clip, chunks + i, 160, i);
    CHECK(!memcmp(output, chunks, n * sizeof(*chunks)));
    CHECK(!output[n - 1] && !qr_cache_pick(QR_ACK_INTERRUPT, &clip));
    CHECK(!qr_cache_put(input, 3000, 24000));
    CHECK(!qr_cache_put(input, SIZE_MAX, 24000));
    CHECK(!qr_cache_put(NULL, 4000, 16000));
    CHECK(!qr_cache_put(input, 8000, 8000));
    CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) == n);
    ++profile.revision;
    strcpy(profile.people[1].memories[0], "private");
    strcpy(profile.styles[1], "other");
    qr_cache_prepare(&profile);
    CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) == n);
    profile.active = 2;
    qr_cache_prepare(&profile);
    CHECK(!qr_cache_pick(QR_ACK_WAKE, &clip));
    CHECK(qr_cache_put(input, 10000, 16000));
    CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) > n);
    strcpy(profile.people[1].relation, "new");
    qr_cache_prepare(&profile);
    CHECK(!qr_cache_pick(QR_ACK_WAKE, &clip));
    CHECK(qr_cache_put(input, 10000, 16000));
    strcpy(profile.styles[0], "new");
    qr_cache_prepare(&profile);
    CHECK(!qr_cache_pick(QR_ACK_WAKE, &clip));
    CHECK(qr_cache_put(input, 10000, 16000));
    strcpy(profile.soul, "new");
    qr_cache_prepare(&profile);
    CHECK(!qr_cache_pick(QR_ACK_WAKE, &clip));
    CHECK(qr_cache_put(input, 10000, 16000));
    qr_cache_init("Tina");
    qr_cache_prepare(&profile);
    CHECK(!qr_cache_pick(QR_ACK_WAKE, &clip));
    qr_cache_render(&clip, output, 1, SIZE_MAX);
    CHECK(!output[0]);
    check_attack(16000);
    check_attack(24000);
    printf("cache: %u/%u checks PASS\n", checks, checks);
    return 0;
}

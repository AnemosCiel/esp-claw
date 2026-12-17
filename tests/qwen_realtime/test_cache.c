// SPDX-License-Identifier: Apache-2.0
#include "qr_cache.h"
#include "qr_cache_storage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks, writes;
static bool mounted = true, writable = true;
static uint8_t file[QR_STYLE_COUNT][QR_CACHE_BANK];
static size_t used[QR_STYLE_COUNT], first_payload;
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

bool qr_cache_storage_init(void) { return mounted; }

size_t qr_cache_read_bank(unsigned voice, void *bank)
{
    CHECK(mounted && voice < QR_STYLE_COUNT);
    memcpy(bank, file[voice], used[voice]);
    return used[voice];
}

bool qr_cache_write_slot(unsigned voice, const uint8_t *bank, size_t pos,
                         size_t bytes, size_t entry, size_t size)
{
    CHECK(mounted && voice < QR_STYLE_COUNT && entry + size <= pos && pos + bytes <= QR_CACHE_BANK);
    if (!writable) return false;
    if (!writes++) first_payload = pos;
    memcpy(file[voice], bank, 8);
    memcpy(file[voice] + pos, bank + pos, bytes);
    memcpy(file[voice] + entry, bank + entry, size);
    if (pos + bytes > used[voice]) used[voice] = pos + bytes;
    return true;
}

int main(void)
{
    qr_profile_t profile;
    qr_profile_defaults(&profile);
    qr_cache_clip_t clip = {0};
    qr_cache_init("unknown");
    qr_cache_prepare(&profile);
    CHECK(qr_cache_missing() == -1);
    qr_cache_init("Momo");
    qr_cache_prepare(NULL);
    CHECK(qr_cache_missing() == -1);
    qr_cache_prepare(&profile);
    CHECK(qr_cache_missing() == 0 && qr_cache_missing() == 1 && qr_cache_missing() == 9);
    CHECK(!qr_cache_pick(QR_ACK_WAKE, &clip) && !clip.data);
    CHECK(!qr_cache_put(0, input, 48000));
    CHECK(!qr_cache_put(0, NULL, 2000) && !qr_cache_put(0, input, SIZE_MAX));
    for (int i = 3000; i < 9000; ++i) input[i] = (i % 96 - 48) * 200;
    CHECK(!qr_cache_put(QR_CACHE_SLOTS, input, 48000));
    CHECK(qr_cache_put(0, input, 48000) && !qr_cache_put(0, input, 48000));
    size_t n = qr_cache_pick(QR_ACK_WAKE, &clip);
    CHECK(n % 256 == 0 && n >= clip.samples && clip.samples > 4000 && clip.samples <= 4320);
    qr_cache_render(&clip, output, n, 0);
    CHECK(output[200] > 6000);
    for (size_t i = 0; i < n; i += 160) qr_cache_render(&clip, chunks + i, 160, i);
    CHECK(!memcmp(output, chunks, n * sizeof(*chunks)));
    CHECK(!output[n - 1] && !qr_cache_pick(QR_ACK_INTERRUPT, &clip));
    CHECK(qr_cache_put(1, input, 48000) && qr_cache_put(9, input, 48000));
    CHECK(qr_cache_pick(QR_ACK_INTERRUPT, &clip) == n);
    const uint8_t *last = NULL;
    for (int i = 0; i < 20; ++i) {
        CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) == n && clip.data != last);
        last = clip.data;
        qr_cache_render(&clip, output, 160, 0);
        CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) == n && clip.data != last); // cancelled
    }
    ++profile.revision;
    profile.active = 2;
    strcpy(profile.people[1].memories[0], "private");
    strcpy(profile.styles[1], "other");
    qr_cache_init("Momo");
    qr_cache_prepare(&profile);
    CHECK(qr_cache_missing() == 2);
    strcpy(profile.styles[0], "new");
    qr_cache_prepare(&profile);
    CHECK(qr_cache_missing() == 0);
    profile.styles[0][0] = 0;
    strcpy(profile.soul, "new");
    qr_cache_prepare(&profile);
    CHECK(qr_cache_missing() == 0);
    profile.soul[0] = 0;
    file[0][first_payload] ^= 1;
    qr_cache_prepare(&profile);
    CHECK(qr_cache_missing() == 0 && qr_cache_missing() == 2);
    CHECK(qr_cache_pick(QR_ACK_INTERRUPT, &clip) == n);
    used[0]--; // torn final payload
    qr_cache_init("Momo");
    qr_cache_prepare(&profile);
    CHECK(!qr_cache_pick(QR_ACK_INTERRUPT, &clip));
    CHECK(qr_cache_pick(QR_ACK_WAKE, &clip) == n);
    qr_cache_init("Cici");
    qr_cache_prepare(&profile);
    CHECK(!qr_cache_pick(QR_ACK_WAKE, &clip));
    for (size_t i = 0; i < 48000; ++i) input[i] = (i & 1) ? INT16_MIN : INT16_MAX;
    CHECK(!qr_cache_put(0, input, 28801));
    unsigned before = writes;
    for (unsigned i = 0; i < QR_CACHE_SLOTS; ++i) CHECK(qr_cache_put(i, input, 28800));
    CHECK(qr_cache_missing() == -1 && writes - before == 6);
    CHECK(qr_cache_pick(QR_ACK_INTERRUPT, &clip) == 19200);
    qr_cache_init("Cici");
    qr_cache_prepare(&profile);
    CHECK(qr_cache_missing() == 9 && !qr_cache_pick(QR_ACK_INTERRUPT, &clip));
    writable = false;
    CHECK(qr_cache_put(9, input, 3000) && qr_cache_pick(QR_ACK_INTERRUPT, &clip));
    mounted = false;
    qr_cache_init("Tina");
    qr_cache_prepare(&profile);
    CHECK(qr_cache_put(0, input, 3000) && qr_cache_pick(QR_ACK_WAKE, &clip));
    qr_cache_prepare(NULL);
    CHECK(!qr_cache_pick(QR_ACK_WAKE, &clip));
    qr_cache_render(&clip, output, 1, SIZE_MAX);
    CHECK(!output[0]);
    printf("cache: %u/%u checks PASS\n", checks, checks);
    return 0;
}

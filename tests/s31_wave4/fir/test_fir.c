// SPDX-License-Identifier: Apache-2.0
#include "qr_audio_dsp.h"
#include "qr_cache.h"
#include "qr_greeting.h"
#include "cJSON.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(expr) do { \
    if (!(expr)) { fprintf(stderr, "fir4 line %d: %s\n", __LINE__, #expr); exit(EXIT_FAILURE); } \
    ++checks; \
} while (0)

static int16_t pcm[48000 + 15], reference[32000 + 10], rendered[32000 + 256];
static uint32_t seed = 1;

static uint32_t noise(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed;
}

// One continuous FIR call with explicit end padding, independent of the
// cache's block sizing, sample accounting, and prime/flush split.
static size_t oracle(size_t n)
{
    qr_resampler_t state = {0};
    memset(pcm + n, 0, 15 * sizeof(*pcm));
    size_t total = qr_resample_24_to_16(&state, pcm, n + 15, reference, 100);
    CHECK(total == 10 + (2 * n + 1) / 3);
    return total - 10;
}

static void compare_cache(const int16_t *expected, size_t samples)
{
    qr_cache_clip_t clip;
    size_t blocks = (samples + QR_NATIVE_BLOCK - 1) / QR_NATIVE_BLOCK;
    CHECK(qr_cache_pick(&clip) == blocks * QR_NATIVE_BLOCK);
    CHECK(clip.samples == samples && clip.data);
    CHECK(!memcmp(clip.data, expected, samples * sizeof(*expected)));
    qr_cache_render(&clip, rendered, samples + 16, 0);
    CHECK(!memcmp(rendered, expected, samples * sizeof(*expected)));
    CHECK(!memcmp(rendered + samples, (int16_t[16]){0}, 16 * sizeof(int16_t)));
}

static void boundaries(void)
{
    // Include the cases where the final zero extension spans two frames.
    for (size_t n = 1920; n < 1920 + 384; ++n) {
        for (size_t i = 0; i < n; ++i) pcm[i] = (int16_t)(noise() >> 16);
        pcm[0] = INT16_MAX;
        pcm[n - 1] = INT16_MIN;
        size_t samples = oracle(n);
        CHECK(qr_cache_put(pcm, n, 24000));
        compare_cache(reference + 10, samples);
    }
    memset(pcm, 0, sizeof(pcm));
    pcm[0] = INT16_MAX;
    pcm[1919] = INT16_MIN;
    CHECK(oracle(1920) == 1280);
    CHECK(reference[10] == 18567 && reference[1289] == -16287);
    CHECK(qr_cache_put(pcm, 1920, 24000));
    compare_cache(reference + 10, 1280);
    CHECK(!qr_cache_put(pcm, 1919, 24000));
    CHECK(!qr_cache_put(pcm, 48001, 24000));
    CHECK(!qr_cache_put(pcm, SIZE_MAX, 24000));
    CHECK(!qr_cache_put(pcm, 32001, 16000));
    compare_cache(reference + 10, 1280);
    for (size_t i = 0; i < 48000; ++i) pcm[i] = (i & 8) ? INT16_MAX : INT16_MIN;
    CHECK(oracle(48000) == 32000);
    CHECK(qr_cache_put(pcm, 48000, 24000));
    compare_cache(reference + 10, 32000);
    CHECK(qr_cache_put(pcm, 32000, 16000));
    compare_cache(pcm, 32000);

    qr_resampler_t state = {0};
    for (size_t pos = 0, written = 0; pos < 48015;) {
        size_t n = 1 + noise() % 467;
        if (n > 48015 - pos) n = 48015 - pos;
        size_t got = qr_resample_24_to_16(&state, pcm + pos, n, rendered + written, 100);
        CHECK(got <= (2 * n + 2) / 3);
        pos += n;
        written += got;
        CHECK(written == (2 * pos + 1) / 3);
    }
    CHECK(!memcmp(rendered, reference, sizeof(reference)));
}

static double db(const int16_t *data)
{
    double power = 0;
    for (size_t i = 160; i < 15840; ++i) power += (double)data[i] * data[i];
    return 10 * log10(2 * power / (15680 * 12000.0 * 12000.0));
}

static void response(void)
{
    const int levels[] = {INT16_MIN, -10000, 10000, INT16_MAX};
    for (size_t j = 0; j < sizeof(levels) / sizeof(*levels); ++j) {
        for (size_t i = 0; i < 24000; ++i) pcm[i] = levels[j];
        CHECK(oracle(24000) == 16000);
        size_t i = 32;
        while (i < 15968 && reference[10 + i] == levels[j]) ++i;
        CHECK(i == 15968);
        CHECK(qr_cache_put(pcm, 24000, 24000));
        compare_cache(reference + 10, 16000);
    }
    const unsigned hz[] = {1000, 5000, 9000, 10000, 11000};
    for (size_t j = 0; j < sizeof(hz) / sizeof(*hz); ++j) {
        for (size_t i = 0; i < 24000; ++i)
            pcm[i] = (int16_t)lround(12000 * cos(6.283185307179586 * hz[j] * i / 24000));
        CHECK(oracle(24000) == 16000);
        CHECK(qr_cache_put(pcm, 24000, 24000));
        compare_cache(reference + 10, 16000);
        double raw = db(reference + 10), cached = db(rendered);
        printf("%u Hz: FIR %.2f dB, PCM16 %.2f dB\n", hz[j], raw, cached);
        CHECK(hz[j] < 6000 ? fabs(raw) < 0.1 : raw < -55);
        CHECK(cached == raw);
    }
}

// Inject decoded payloads at the codec boundary. Keep the production
// length check, abort and capture calls from qr_net.c.
typedef struct { int16_t decoded[512]; } pool_t;
typedef struct { pool_t *rx_pool; bool greeting_turn; } net_t;
static const int16_t *payload;
static size_t payload_bytes;
static int mbedtls_base64_decode(unsigned char *out, size_t cap, size_t *bytes,
                                 const unsigned char *data, size_t length)
{
    (void)data;
    (void)length;
    if (payload_bytes > cap) return -1;
    memcpy(out, payload, payload_bytes);
    *bytes = payload_bytes;
    return 0;
}
#define fail(n, reason) abort()
#include "silent.inc"

static qr_session_t session;

static void event(qr_action_t action, const char *json)
{
    cJSON *root = cJSON_Parse(json);
    CHECK(root);
    qr_event_t e = {.root = root, .greeting = true, .silent = true};
    qr_greeting_event(&session, action, &e);
    cJSON_Delete(root);
}

enum fault { NORMAL, ODD, ABORTED, OVERFLOW };

static bool capture(size_t count, enum fault fault)
{
    pool_t pool;
    net_t net = {.rx_pool = &pool};
    session = (qr_session_t){.active = true, .output_hz = 24000, .response_id = "r"};
    qr_greeting_begin(&session);
    event(QR_BEGIN, "{\"type\":\"response.created\",\"response\":{\"id\":\"r\"}}");
    for (size_t pos = 0; pos < count;) {
        size_t n = 1 + noise() % 512;
        if (n > count - pos) n = count - pos;
        payload = pcm + pos;
        payload_bytes = n * 2;
        pos += n;
        if (fault == ODD && pos == count) --payload_bytes;
        audio_delta(&net, "payload", 0, true);
        event(QR_AUDIO, "{\"type\":\"response.audio.delta\",\"response_id\":\"r\"}");
    }
    if (fault == ABORTED) qr_greeting_abort();
    if (fault == OVERFLOW) {
        qr_greeting_pcm(pcm, 1);
        event(QR_AUDIO, "{\"type\":\"response.audio.delta\",\"response_id\":\"r\"}");
    }
    event(QR_FINISH, "{\"type\":\"response.audio.done\",\"response_id\":\"r\"}");
    event(QR_ASSISTANT_TEXT, "{\"type\":\"response.audio_transcript.done\","
                             "\"response_id\":\"r\",\"transcript\":\"我在\"}");
    session.active = false;
    session.has_audio = session.audio_finished = true;
    event(QR_IGNORE, "{\"type\":\"response.done\",\"response\":{\"id\":\"r\",\"status\":\"completed\"}}");
    return qr_greeting_publish();
}

int main(void)
{
    qr_profile_t profile;
    qr_profile_defaults(&profile);
    CHECK(qr_cache_bind("Momo", "Momo"));
    CHECK(qr_cache_prepare(&profile));
    boundaries();
    response();
    for (size_t i = 0; i < 48000; ++i) pcm[i] = (int16_t)(noise() >> 16);
    pcm[0] = pcm[47999] = 8192;
    CHECK(oracle(48000) == 32000);
    CHECK(capture(48000, NORMAL));
    compare_cache(reference + 10, 32000);
    CHECK(!qr_greeting_publish());
    memset(pcm, 0x12, sizeof(pcm));
    CHECK(!capture(48000, ODD));
    CHECK(!capture(48000, OVERFLOW));
    CHECK(!capture(3000, ABORTED));
    compare_cache(reference + 10, 32000);
    profile.active = 2;
    qr_cache_clip_t clip;
    CHECK(qr_cache_prepare(&profile) && !qr_cache_pick(&clip));
    CHECK(!capture(3000, ABORTED) && !qr_cache_pick(&clip));
    size_t samples = oracle(3073);
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(capture(3073, NORMAL));
        compare_cache(reference + 10, samples);
    }
    // The same wake target retains a greeting. A new target must not lend
    // the previous clip even before a fresh profile has been prepared.
    CHECK(!qr_cache_bind("Momo", "Momo"));
    CHECK(qr_cache_prepare(&profile) && qr_cache_pick(&clip));
    char id[258];
    memset(id, 'a', 256);
    id[256] = 0;
    CHECK(qr_cache_bind("Momo", id) && !qr_cache_pick(&clip));
    CHECK(qr_cache_prepare(&profile) && !qr_cache_pick(&clip) && capture(3073, NORMAL));
    CHECK(!qr_cache_bind("Momo", id));
    strcpy(profile.styles[QR_VOICE_TINA], "Other tone");
    CHECK(qr_cache_prepare(&profile) && qr_cache_pick(&clip));
    compare_cache(reference + 10, samples);
    id[255] = 'B'; // Same buffer and first 255 bytes, different ID.
    CHECK(qr_cache_bind("Momo", id) && !qr_cache_pick(&clip));
    CHECK(qr_cache_prepare(&profile) && !qr_cache_pick(&clip) && capture(3073, NORMAL));
    CHECK(qr_cache_bind("Tina", id) && !qr_cache_pick(&clip));
    CHECK(qr_cache_prepare(&profile) && !qr_cache_pick(&clip) && capture(3073, NORMAL));
    strcpy(profile.styles[QR_VOICE_TINA], "New tone");
    CHECK(!qr_cache_bind("Tina", id) && qr_cache_prepare(&profile) && !qr_cache_pick(&clip));
    CHECK(capture(3073, NORMAL) && !qr_cache_bind("Tina", id));
    CHECK(qr_cache_bind("Tina", "Tina") && !qr_cache_pick(&clip));
    CHECK(qr_cache_prepare(&profile) && !qr_cache_pick(&clip));
    CHECK(capture(3073, NORMAL) && qr_cache_pick(&clip));
    id[256] = 'c';
    id[257] = 0;
    CHECK(qr_cache_bind("Tina", id) && !qr_cache_prepare(&profile) && !qr_cache_pick(&clip));
    printf("fir4: %u/%u checks PASS\n", checks, checks);
    return 0;
}

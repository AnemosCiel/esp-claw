// SPDX-License-Identifier: Apache-2.0
#include "qr_cache.h"
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#define allocate(n) heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#else
#define allocate(n) malloc(n)
#endif

enum { FRAME = 256, BLOCK = 132, MAX_PCM = 32000 };

typedef struct {
    char soul[sizeof(((qr_profile_t *)0)->soul)];
    char style[sizeof(((qr_profile_t *)0)->styles[0])];
    uint8_t active;
    qr_person_t person;
    size_t samples;
    uint8_t data[MAX_PCM / FRAME * BLOCK];
} qr_cache_bank_t;

static qr_cache_bank_t *bank;
static unsigned voice_id = QR_STYLE_COUNT;
static bool prepared;

void qr_cache_init(const char *voice)
{
    prepared = false;
    if (bank) memset(bank, 0, sizeof(*bank));
    for (voice_id = 0; voice_id < QR_STYLE_COUNT; ++voice_id) {
        if (voice && !strcmp(voice, qr_style_voices[voice_id])) break;
    }
#if !defined(ESP_PLATFORM) || defined(CONFIG_QWEN_REALTIME_ONLY)
    if (voice_id < QR_STYLE_COUNT && !bank) bank = allocate(sizeof(*bank));
#endif
}

// Compare just the persona used for this voice and user. A save of another
// user's settings or a revision increment does not change this greeting.
bool qr_cache_prepare(const qr_profile_t *p)
{
    if (!bank) return false;
    if (voice_id >= QR_STYLE_COUNT || !qr_profile_valid(p)) {
        prepared = false;
        memset(bank, 0, sizeof(*bank));
        return false;
    }
    const qr_person_t *person = p->active ? &p->people[p->active - 1] : NULL;
    if (prepared && bank->active == p->active && !strcmp(bank->soul, p->soul) &&
        !strcmp(bank->style, p->styles[voice_id]) &&
        (!person || !memcmp(&bank->person, person, sizeof(*person)))) return true;
    memset(bank, 0, sizeof(*bank));
    bank->active = p->active;
    strcpy(bank->soul, p->soul);
    strcpy(bank->style, p->styles[voice_id]);
    if (person) bank->person = *person;
    prepared = true;
    return true;
}

static void encode(uint8_t *block, const int16_t *pcm, size_t n)
{
    static const int16_t steps[] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
        34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
        157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544,
        598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878,
        2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
        6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
        18500, 20350, 22385, 24623, 27086, 29794, 32767,
    };
    static const int8_t adjust[] = {-1, -1, -1, -1, 2, 4, 6, 8};
    memset(block, 0, BLOCK);
    int predictor = pcm[0], index = 0;
    if (n > 1) while (index < 88 && steps[index] < abs(pcm[1] - predictor)) ++index;
    block[0] = (uint8_t)predictor;
    block[1] = (uint8_t)((uint16_t)predictor >> 8);
    block[2] = index;
    for (size_t i = 1; i < n; ++i) {
        int delta = abs(pcm[i] - predictor);
        int code = pcm[i] < predictor ? 8 : 0;
        int step = steps[index], change = step >> 3;
        for (int bit = 4; bit; bit >>= 1, step >>= 1) {
            if (delta >= step) {
                code |= bit;
                delta -= step;
                change += step;
            }
        }
        block[4 + (i - 1) / 2] |= code << ((i & 1) ? 0 : 4);
        predictor += (code & 8) ? -change : change;
        if (predictor > INT16_MAX) predictor = INT16_MAX;
        if (predictor < INT16_MIN) predictor = INT16_MIN;
        index += adjust[code & 7];
        if (index > 88) index = 88;
        if (index < 0) index = 0;
    }
}

bool qr_cache_put(const int16_t *pcm, size_t count, unsigned hz)
{
    if (!prepared || !pcm || !count || (hz != 16000 && hz != 24000) || count > 2 * hz) return false;
    size_t start = 0, end = count;
    while (start < end && abs(pcm[start]) < 256) ++start;
    while (end > start && abs(pcm[end - 1]) < 256) --end;
    if (end - start < hz * 80 / 1000) return false;
    // Validate on strong audio alone, then recover a quiet onset from the
    // preceding 100 ms. Near-zero noise must not extend a silent lead-in.
    size_t pad = hz / 100;
    size_t onset = start > hz / 10 ? start - hz / 10 : 0;
    while (onset < start && abs(pcm[onset]) < 16) ++onset;
#ifdef ESP_PLATFORM
    size_t old_start = start > pad ? start - pad : 0;
#endif
    start = onset > pad ? onset - pad : 0;
    end = end + pad < count ? end + pad : count;
    // No operation below can fail. Audio has released the previous snapshot.
    size_t samples = hz == 16000 ? end - start : (end - start) * 2 / 3;
    for (size_t base = 0; base < samples; base += FRAME) {
        int16_t frame[FRAME];
        size_t n = samples - base < FRAME ? samples - base : FRAME;
        if (hz == 16000) {
            encode(bank->data + base / FRAME * BLOCK, pcm + start + base, n);
            continue;
        }
        for (size_t i = 0; i < n; ++i) {
            size_t j = start + (base + i) * 3 / 2;
            // Average over each 1.5-input-sample interval.
            frame[i] = (i & 1) ? (pcm[j] + 2 * pcm[j + 1]) / 3 : (2 * pcm[j] + pcm[j + 1]) / 3;
        }
        encode(bank->data + base / FRAME * BLOCK, frame, n);
    }
    bank->samples = samples;
#ifdef ESP_PLATFORM
    ESP_LOGI("qr_cache", "head_trim_ms=%u weak_kept_ms=%u",
             (unsigned)(start * 1000 / hz), (unsigned)((old_start - start) * 1000 / hz));
#endif
    return true;
}

size_t qr_cache_pick(qr_ack_kind_t kind, qr_cache_clip_t *out)
{
    if (!out) return 0;
    *out = (qr_cache_clip_t){0};
    if (kind != QR_ACK_WAKE || !prepared || !bank->samples) return 0;
    *out = (qr_cache_clip_t){bank->data, bank->samples};
    return (out->samples + FRAME - 1) / FRAME * FRAME;
}

void qr_cache_render(const qr_cache_clip_t *clip, int16_t *mono, size_t count, size_t offset)
{
    if (!mono || !count || count > SIZE_MAX / sizeof(*mono)) return;
    memset(mono, 0, count * sizeof(*mono));
    if (!clip || !clip->data || clip->samples > MAX_PCM) return;
    while (count && offset < clip->samples) {
        size_t skip = offset % FRAME, n = FRAME - skip;
        if (n > count) n = count;
        if (n > clip->samples - offset) n = clip->samples - offset;
        qr_ack_decode(clip->data + offset / FRAME * BLOCK, skip, n, mono);
        offset += n;
        count -= n;
        mono += n;
    }
}

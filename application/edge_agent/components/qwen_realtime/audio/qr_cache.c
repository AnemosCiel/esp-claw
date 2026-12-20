// SPDX-License-Identifier: Apache-2.0
#include "qr_cache.h"
#if defined(S31_WAVE4) && S31_WAVE4 == 1
#include "qr_audio_dsp.h"
#endif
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

enum { MAX_PCM = 32000 };
_Static_assert(MAX_PCM % QR_ADPCM_FRAME == 0, "cache must hold complete IMA blocks");

typedef struct {
    char soul[sizeof(((qr_profile_t *)0)->soul)];
    char style[sizeof(((qr_profile_t *)0)->styles[0])];
    uint8_t active;
    qr_person_t person;
    size_t samples;
    uint8_t data[MAX_PCM / QR_ADPCM_FRAME * QR_ADPCM_BLOCK];
} qr_cache_bank_t;

static qr_cache_bank_t *bank;
static qr_voice_id_t voice_id = QR_VOICE_COUNT;
static bool prepared;

void qr_cache_init(const char *voice)
{
    prepared = false;
    if (bank) memset(bank, 0, sizeof(*bank));
    voice_id = qr_voice_id(voice);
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

#if defined(S31_WAVE4) && S31_WAVE4 == 1
// Called only for a validated 80..2000 ms clip. Prime once, discarding
// the 10 delayed outputs, then consume exactly count inputs including the
// 15 zero samples after the clip. Each full block starts on phase zero.
static size_t encode_cloud(const int16_t *pcm, size_t count)
{
    enum { DELAY = (QR_FIR_TAPS - 1) / 2, INPUT = QR_ADPCM_FRAME * 3 / 2 };
    _Static_assert(DELAY == 15 && INPUT % 3 == 0, "FIR phase alignment");
    static const int16_t zeros[DELAY] = {0};
    qr_resampler_t state = {0};
    // Reserve the extra sample allowed by independently rounding up the
    // capacities of the two calls at the PCM/zero boundary.
    int16_t frame[QR_ADPCM_FRAME + 1];
    qr_resample_24_to_16(&state, pcm, DELAY, frame, 100);
    size_t samples = 0;
    for (size_t base = 0; base < count; base += INPUT) {
        size_t n = count - base < INPUT ? count - base : INPUT;
        size_t available = count - base > DELAY ? count - base - DELAY : 0;
        size_t real = available < n ? available : n;
        size_t used = 0;
        if (real) used = qr_resample_24_to_16(&state, pcm + base + DELAY, real, frame, 100);
        if (real < n) used += qr_resample_24_to_16(&state, zeros, n - real, frame + used, 100);
        qr_adpcm_encode(bank->data + base / INPUT * QR_ADPCM_BLOCK, frame, used);
        samples += used;
    }
    return samples;
}
#endif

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
#if defined(S31_WAVE4) && S31_WAVE4 == 1
    size_t samples = end - start;
    if (hz == 24000) {
        samples = encode_cloud(pcm + start, samples);
    } else {
        for (size_t base = 0; base < samples; base += QR_ADPCM_FRAME) {
            size_t n = samples - base < QR_ADPCM_FRAME ? samples - base : QR_ADPCM_FRAME;
            qr_adpcm_encode(bank->data + base / QR_ADPCM_FRAME * QR_ADPCM_BLOCK, pcm + start + base, n);
        }
    }
#else
    size_t samples = hz == 16000 ? end - start : (end - start) * 2 / 3;
    for (size_t base = 0; base < samples; base += QR_ADPCM_FRAME) {
        int16_t frame[QR_ADPCM_FRAME];
        size_t n = samples - base < QR_ADPCM_FRAME ? samples - base : QR_ADPCM_FRAME;
        if (hz == 16000) {
            qr_adpcm_encode(bank->data + base / QR_ADPCM_FRAME * QR_ADPCM_BLOCK, pcm + start + base, n);
            continue;
        }
        for (size_t i = 0; i < n; ++i) {
            size_t j = start + (base + i) * 3 / 2;
            // Average over each 1.5-input-sample interval.
            frame[i] = (i & 1) ? (pcm[j] + 2 * pcm[j + 1]) / 3 : (2 * pcm[j] + pcm[j + 1]) / 3;
        }
        qr_adpcm_encode(bank->data + base / QR_ADPCM_FRAME * QR_ADPCM_BLOCK, frame, n);
    }
#endif
    bank->samples = samples;
#ifdef ESP_PLATFORM
    ESP_LOGI("qr_cache", "head_trim_ms=%u weak_kept_ms=%u",
             (unsigned)(start * 1000 / hz), (unsigned)((old_start - start) * 1000 / hz));
#endif
    return true;
}

size_t qr_cache_pick(qr_cache_clip_t *out)
{
    if (!out) return 0;
    *out = (qr_cache_clip_t){0};
    if (!prepared || !bank->samples) return 0;
    *out = (qr_cache_clip_t){bank->data, bank->samples};
    return qr_adpcm_blocks(out->samples) * QR_ADPCM_FRAME;
}

void qr_cache_render(const qr_cache_clip_t *clip, int16_t *mono, size_t count, size_t offset)
{
    qr_adpcm_render(clip && clip->samples <= MAX_PCM ? clip : NULL, mono, count, offset);
}

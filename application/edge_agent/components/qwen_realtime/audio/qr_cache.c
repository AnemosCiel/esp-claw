// SPDX-License-Identifier: Apache-2.0
#include "qr_cache.h"
#include "qr_audio_dsp.h"
#include "qr_config.h"
#include <stddef.h>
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

enum { MAX_PCM = 48000 };
_Static_assert(MAX_PCM == 3 * QR_NATIVE_RATE, "three seconds of mono PCM16");

typedef struct {
    char soul[sizeof(((qr_profile_t *)0)->soul)];
    char style[sizeof(((qr_profile_t *)0)->styles[0])];
    uint8_t active;
    qr_person_t person;
    size_t samples;
    int16_t data[MAX_PCM];
    char effective_voice[sizeof(((qr_config_t *)0)->custom_voice)];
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
    if (bank) bank->effective_voice[0] = 0;
}

bool qr_cache_bind(const char *base, const char *effective)
{
    // The config is overwritten in place at wake. Keep the previous full
    // ID in PSRAM, not a pointer into the mutable config or a truncated key.
    size_t n = effective ? strlen(effective) : 0;
    if (!n || n >= sizeof(bank->effective_voice) || qr_voice_id(base) >= QR_STYLE_COUNT) {
        qr_cache_init(NULL);
        return true;
    }
    if (bank && voice_id == qr_voice_id(base) && !strcmp(bank->effective_voice, effective)) return false;
    qr_cache_init(base);
    if (bank) memcpy(bank->effective_voice, effective, n + 1);
    return true;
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
    // A profile change discards the clip but preserves the bound voice.
    memset(bank, 0, offsetof(qr_cache_bank_t, effective_voice));
    bank->active = p->active;
    strcpy(bank->soul, p->soul);
    strcpy(bank->style, p->styles[voice_id]);
    if (person) bank->person = *person;
    prepared = true;
    return true;
}

// Prime the FIR and overwrite its first ten delayed outputs. The remaining
// inputs plus the zero tail yield (2 * count + 1) / 3 samples, at most 48000.
static size_t resample_cloud(const int16_t *pcm, size_t count)
{
    enum { DELAY = (QR_FIR_TAPS - 1) / 2 };
    _Static_assert(DELAY == 15, "FIR phase alignment");
    static const int16_t zeros[DELAY] = {0};
    qr_resampler_t state = {0};
    qr_resample_24_to_16(&state, pcm, DELAY, bank->data, 100);
    size_t n = qr_resample_24_to_16(&state, pcm + DELAY, count - DELAY, bank->data, 100);
    return n + qr_resample_24_to_16(&state, zeros, DELAY, bank->data + n, 100);
}

bool qr_cache_put(const int16_t *pcm, size_t count, unsigned hz)
{
    if (!prepared || !pcm || !count || (hz != 16000 && hz != 24000) || count > 3 * hz) return false;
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
    size_t samples = end - start;
    if (hz == 24000) {
        samples = resample_cloud(pcm + start, samples);
    } else {
        memcpy(bank->data, pcm + start, samples * sizeof(*pcm));
    }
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
    return (out->samples + QR_NATIVE_BLOCK - 1) / QR_NATIVE_BLOCK * QR_NATIVE_BLOCK;
}

void qr_cache_render(const qr_cache_clip_t *clip, int16_t *mono, size_t count, size_t offset)
{
    if (!mono || !count || count > SIZE_MAX / sizeof(*mono)) return;
    size_t n = 0;
    if (clip && clip->data && clip->samples <= MAX_PCM && offset < clip->samples) {
        n = clip->samples - offset;
        if (n > count) n = count;
        memcpy(mono, clip->data + offset, n * sizeof(*mono));
    }
    if (n < count) memset(mono + n, 0, (count - n) * sizeof(*mono));
}

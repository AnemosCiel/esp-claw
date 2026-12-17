// SPDX-License-Identifier: Apache-2.0
#include "qr_cache.h"
#include "qr_cache_storage.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#if !defined(ESP_PLATFORM) || defined(CONFIG_QWEN_REALTIME_ONLY)
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#define allocate(n) heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define progress(...) ESP_LOGI("qr_cache", __VA_ARGS__)
#else
#define allocate(n) malloc(n)
#define progress(...) ((void)0)
#endif

enum { FRAME = 256, BLOCK = 132, MIN_PCM = 1280, MAX_PCM = 19200, VERSION = 1 };
_Static_assert(QR_STYLE_COUNT * QR_CACHE_BANK <= 192 * 1024, "DATA budget");

// Fixed directory followed by variable length records. All integer fields are
// little endian on the target. A stale entry cannot authenticate a reused extent.
typedef struct {
    uint32_t signature, slot, offset, samples, crc;
} entry_t;
typedef struct {
    uint8_t magic[8];
    entry_t entries[QR_CACHE_SLOTS];
    uint8_t payload[QR_CACHE_BANK - 8 - QR_CACHE_SLOTS * sizeof(entry_t)];
} bank_t;
_Static_assert(sizeof(bank_t) == QR_CACHE_BANK, "disk layout");
static bank_t *bank;
static qr_cache_clip_t clips[QR_CACHE_SLOTS];
static void *volatile_only[QR_CACHE_SLOTS];
static unsigned voice_id = QR_STYLE_COUNT, cursor;
static uint32_t signature;
static bool prepared, mounted;
static atomic_uint available;
// Only the audio owner updates these after startup.
static unsigned prior[2];
static uint32_t random_state;

static uint32_t checksum(uint32_t crc, const void *data, size_t bytes)
{
    const uint8_t *p = data;
    crc = ~crc;
    while (bytes--) {
        crc ^= *p++;
        for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
    }
    return ~crc;
}

static size_t encoded_size(size_t samples)
{
    return (samples + FRAME - 1) / FRAME * BLOCK;
}

static uint32_t record_crc(const entry_t *e, const uint8_t *data)
{
    return checksum(checksum(0, e, offsetof(entry_t, crc)), data, encoded_size(e->samples));
}

static void reset_clips(void)
{
    atomic_store(&available, 0);
    for (unsigned i = 0; i < QR_CACHE_SLOTS; ++i) {
        free(volatile_only[i]);
        volatile_only[i] = NULL;
        clips[i] = (qr_cache_clip_t){0};
    }
    prepared = false;
    cursor = 0;
}

void qr_cache_init(const char *voice)
{
    reset_clips();
    for (voice_id = 0; voice_id < QR_STYLE_COUNT; ++voice_id) {
        if (voice && !strcmp(voice, qr_style_voices[voice_id])) break;
    }
    if (voice_id == QR_STYLE_COUNT) return;
    if (!bank) bank = allocate(sizeof(*bank));
    mounted = bank && qr_cache_storage_init();
    prior[0] = prior[1] = QR_CACHE_SLOTS;
#ifdef ESP_PLATFORM
    random_state = esp_random() | 1u;
#else
    random_state = 1;
#endif
}

// The caller has stopped playback before changing the backing store. Publish
// only validated snapshots with a single release store after all disk reads.
void qr_cache_prepare(const qr_profile_t *profile)
{
    if (!bank || voice_id >= QR_STYLE_COUNT || !profile ||
        !memchr(profile->soul, 0, sizeof(profile->soul)) ||
        !memchr(profile->styles[voice_id], 0, sizeof(profile->styles[voice_id]))) {
        reset_clips();
        return;
    }
    const char *parts[] = {qr_style_voices[voice_id], profile->soul, profile->styles[voice_id]};
    uint32_t sig = VERSION;
    for (size_t i = 0; i < 3; ++i) sig = checksum(sig, parts[i], strlen(parts[i]) + 1);
    if (prepared && sig == signature) return;
    reset_clips();
    signature = sig;
    const uint8_t magic[8] = {'Q', 'R', 'A', 'C', 'K', '1', 0, (uint8_t)voice_id};
    memset(bank, 0, sizeof(*bank));
    size_t used = mounted ? qr_cache_read_bank(voice_id, bank) : 0;
    if (used < offsetof(bank_t, payload) || used > sizeof(*bank) ||
        memcmp(bank->magic, magic, sizeof(magic))) {
        memset(bank, 0, sizeof(*bank));
        memcpy(bank->magic, magic, sizeof(magic));
        used = 0;
    }
    unsigned mask = 0;
    for (unsigned i = 0; i < QR_CACHE_SLOTS; ++i) {
        const entry_t *e = &bank->entries[i];
        if (e->signature != sig || e->slot != i || e->samples < MIN_PCM || e->samples > MAX_PCM ||
            e->offset < offsetof(bank_t, payload) || e->offset > used ||
            encoded_size(e->samples) > used - e->offset) continue;
        const uint8_t *data = (const uint8_t *)bank + e->offset;
        if (record_crc(e, data) != e->crc) continue;
        bool valid = true;
        for (size_t j = 0; j < encoded_size(e->samples); j += BLOCK) {
            if (data[j + 2] > 88 || data[j + 3]) valid = false;
        }
        if (!valid) continue;
        clips[i] = (qr_cache_clip_t){data, e->samples};
        mask |= 1u << i;
    }
    prepared = true;
    atomic_store(&available, mask);
    progress("ready=%d/%d data=%d", __builtin_popcount(mask), QR_CACHE_SLOTS, mounted);
}

int qr_cache_missing(void)
{
    if (!prepared) return -1;
    unsigned mask = atomic_load(&available);
    for (unsigned i = 0; i < QR_CACHE_SLOTS; ++i) {
        static const uint8_t order[QR_CACHE_SLOTS] = {0, 1, 9, 2, 3, 10, 4, 5, 8, 6, 7};
        unsigned slot = order[cursor];
        cursor = (cursor + 1) % QR_CACHE_SLOTS;
        if (!(mask & (1u << slot))) return (int)slot;
    }
    return -1;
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

// Find a contiguous hole, including space from expired or damaged entries.
static size_t reserve(unsigned mask, size_t bytes)
{
    size_t pos = offsetof(bank_t, payload);
    while (pos + bytes <= sizeof(*bank)) {
        size_t next = pos;
        for (unsigned i = 0; i < QR_CACHE_SLOTS; ++i) {
            if (!(mask & (1u << i)) || volatile_only[i]) continue;
            const entry_t *e = &bank->entries[i];
            size_t end = e->offset + encoded_size(e->samples);
            if (e->offset < pos + bytes && end > next) next = end;
        }
        if (next == pos) return pos;
        pos = next;
    }
    return 0;
}

bool qr_cache_put(unsigned slot, const int16_t *pcm, size_t count)
{
    unsigned mask = atomic_load(&available);
    if (!prepared || slot >= QR_CACHE_SLOTS || (mask & (1u << slot)) ||
        !pcm || !count || count > 48000) return false;
    size_t start = 0, end = count;
    while (start < end && abs(pcm[start]) < 256) ++start;
    while (end > start && abs(pcm[end - 1]) < 256) --end;
    if (end - start < 1920 || end - start > 28800) return false;
    // Keep up to 10 ms of the quiet attack and release within the time budget.
    size_t pad = (28800 - (end - start)) / 2;
    if (pad > 240) pad = 240;
    start = start > pad ? start - pad : 0;
    end = end + pad < count ? end + pad : count;
    size_t samples = (end - start) * 2 / 3, bytes = encoded_size(samples);
    size_t pos = reserve(mask, bytes);
    uint8_t *data = pos ? (uint8_t *)bank + pos : allocate(bytes);
    if (!data) return false;
    for (size_t base = 0; base < samples; base += FRAME) {
        int16_t frame[FRAME];
        size_t n = samples - base < FRAME ? samples - base : FRAME;
        for (size_t i = 0; i < n; ++i) {
            size_t j = start + (base + i) * 3 / 2;
            // Average over each 1.5-input-sample interval.
            frame[i] = (i & 1) ? (pcm[j] + 2 * pcm[j + 1]) / 3 : (2 * pcm[j] + pcm[j + 1]) / 3;
        }
        encode(data + base / FRAME * BLOCK, frame, n);
    }
    bool saved = false;
    if (pos) {
        entry_t *e = &bank->entries[slot];
        *e = (entry_t){signature, slot, pos, samples, 0};
        e->crc = record_crc(e, data);
        saved = mounted && qr_cache_write_slot(voice_id, (const uint8_t *)bank, pos, bytes,
                                               offsetof(bank_t, entries) + slot * sizeof(*e), sizeof(*e));
    } else {
        volatile_only[slot] = data;
    }
    clips[slot] = (qr_cache_clip_t){data, samples};
    mask |= 1u << slot;
    atomic_store(&available, mask);
    progress("ready=%d/%d slot=%u saved=%d", __builtin_popcount(mask), QR_CACHE_SLOTS, slot, saved);
    (void)saved;
    return true;
}

size_t qr_cache_pick(qr_ack_kind_t kind, qr_cache_clip_t *out)
{
    if (!out) return 0;
    *out = (qr_cache_clip_t){0};
    if (kind != QR_ACK_WAKE && kind != QR_ACK_INTERRUPT) return 0;
    unsigned wake = (1u << QR_CACHE_WAKE_SLOTS) - 1;
    unsigned mask = atomic_load(&available) & (kind == QR_ACK_WAKE ? wake : ~wake);
    if (!mask) return 0;
    if (mask & (mask - 1)) mask &= ~(1u << prior[kind]);
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    unsigned skip = random_state % __builtin_popcount(mask);
    while (skip--) mask &= mask - 1;
    unsigned slot = __builtin_ctz(mask);

    *out = clips[slot];
    return (out->samples + FRAME - 1) / FRAME * FRAME;
}

void qr_cache_render(const qr_cache_clip_t *clip, int16_t *mono, size_t count, size_t offset)
{
    if (!mono || !count || count > SIZE_MAX / sizeof(*mono)) return;
    memset(mono, 0, count * sizeof(*mono));
    if (!clip || !clip->data || clip->samples > MAX_PCM) return;
    // A speculative pick can be cancelled when the user continues speaking.
    // Remember only a clip that actually reached the audio renderer.
    if (offset == 0) {
        for (unsigned i = 0; i < QR_CACHE_SLOTS; ++i) {
            if (clips[i].data == clip->data) {
                prior[i < QR_CACHE_WAKE_SLOTS ? QR_ACK_WAKE : QR_ACK_INTERRUPT] = i;
                break;
            }
        }
    }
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
#else
#include <string.h>
void qr_cache_init(const char *voice) { (void)voice; }
void qr_cache_prepare(const qr_profile_t *profile) { (void)profile; }
int qr_cache_missing(void) { return -1; }
bool qr_cache_put(unsigned slot, const int16_t *pcm, size_t count)
{
    (void)slot; (void)pcm; (void)count;
    return false;
}
size_t qr_cache_pick(qr_ack_kind_t kind, qr_cache_clip_t *out)
{
    (void)kind;
    if (out) *out = (qr_cache_clip_t){0};
    return 0;
}
void qr_cache_render(const qr_cache_clip_t *clip, int16_t *mono, size_t count, size_t offset)
{
    (void)clip; (void)offset;
    if (mono && count <= SIZE_MAX / sizeof(*mono)) memset(mono, 0, count * sizeof(*mono));
}
#endif

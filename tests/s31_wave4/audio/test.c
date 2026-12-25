// SPDX-License-Identifier: Apache-2.0
#include "host.h"
#include "qr_audio.c"
#include "qr_adpcm.h"
#include "qr_config.h"

enum { N = QR_NATIVE_BLOCK, MAX_FRAMES = 24, ACK_BLOCKS = 5 };
static struct qr_audio device;
static int16_t native[N], stereo[2 * N], cloud[QR_CLOUD_BLOCK];
static int16_t output[MAX_FRAMES][N], reference[MAX_FRAMES * N], queue[MAX_FRAMES * QR_CLOUD_BLOCK];
static uint8_t ack[10 + 3 * ACK_BLOCKS * QR_ADPCM_BLOCK];
static qr_volume_state_t volume;
static jmp_buf parked;
static unsigned checks, writes, limit, mute_at, restore_at, fail_at, stale_at;
static unsigned enabled, disabled, lock_depth, off_at, on_at, interrupt_at, mute_after;
static bool pa, zero_level;

#define CHECK(expr) do { ++checks; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s (frame %u)\n", __FILE__, __LINE__, #expr, writes); exit(1); \
} } while (0)

int64_t esp_timer_get_time(void) { return 1000000 + 16000 * writes; }
void vTaskSuspend(TaskHandle_t task) { (void)task; longjmp(parked, 1); }
void vTaskDelay(unsigned ticks) { (void)ticks; }
int xSemaphoreTake(SemaphoreHandle_t lock, unsigned timeout)
{
    (void)lock; (void)timeout;
    CHECK(!lock_depth);
    ++lock_depth;
    return pdTRUE;
}
void xSemaphoreGive(SemaphoreHandle_t lock)
{
    (void)lock;
    CHECK(lock_depth == 1);
    --lock_depth;
    if (mute_after && writes == mute_after) {
        volume.muted = true;
        mute_after = 0;
    }
}
qr_volume_state_t qr_volume_get(void) { return volume; }
__attribute__((externally_visible)) const uint8_t *ack_blob(size_t *bytes) { *bytes = sizeof(ack); return ack; }

esp_err_t qr_audio_board_amp(qr_audio_board_t *board, bool on)
{
    CHECK(board == &device.board && lock_depth == 1);
    if (on) {
        CHECK(!pa && !volume.muted && volume.level && writes);
        ++enabled;
        on_at = writes;
    } else {
        ++disabled;
        off_at = writes;
    }
    pa = on;
    return ESP_OK;
}

esp_err_t qr_audio_board_write(qr_audio_board_t *board, const int16_t *pcm)
{
    CHECK(board == &device.board && !lock_depth && writes < limit);
    CHECK(device.ref.count == writes * N);
    for (size_t i = 0; i < N; ++i) {
        CHECK(pcm[2 * i] == pcm[2 * i + 1]);
        output[writes][i] = pcm[2 * i];
    }
    ++writes;
    if (writes == mute_at) {
        if (zero_level) volume.level = 0;
        else volume.muted = true;
    }
    if (writes == restore_at) {
        volume = (qr_volume_state_t){.level = 100};
    }
    if (writes == interrupt_at) {
        xSemaphoreTake(device.lock, portMAX_DELAY);
        interrupt_locked(&device, esp_timer_get_time());
        CHECK(!pa && off_at == writes);
        xSemaphoreGive(device.lock);
    }
    if (writes == stale_at) ++device.playback_epoch;
    if (writes == limit) atomic_store(&device.stopping, true);
    return writes == fail_at ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

static void reset(unsigned frames)
{
    device = (struct qr_audio){.ready = true, .mono = native, .stereo = stereo, .cloud = cloud,
                               .voice = "Momo", .workers = 1};
    device.ref = (qr_pcm_ring_t){.pcm = reference, .capacity = MAX_FRAMES * N};
    device.jitter.ring = (qr_pcm_ring_t){.pcm = queue, .capacity = MAX_FRAMES * QR_CLOUD_BLOCK};
    CHECK(qr_jitter_configure(&device.jitter, QR_NATIVE_RATE));
    CHECK(frames <= MAX_FRAMES);
    limit = frames;
    writes = enabled = disabled = fail_at = stale_at = mute_at = restore_at = 0;
    off_at = on_at = interrupt_at = mute_after = 0;
    pa = zero_level = false;
    volume = (qr_volume_state_t){.level = 100};
    memset(reference, 0x33, sizeof(reference));
}

static void play(void)
{
    if (!setjmp(parked)) playback_task(&device);
    CHECK(writes == limit && !lock_depth);
    if (!fail_at && !stale_at && !interrupt_at) {
        CHECK(device.ref.count == limit * N);
        CHECK(!memcmp(output, reference, limit * N * sizeof(int16_t)));
    }
}

static void fill_cloud(unsigned hz, int16_t value)
{
    CHECK(qr_jitter_configure(&device.jitter, hz));
    device.jitter.ring.count = limit * device.jitter.block;
    for (size_t i = 0; i < device.jitter.ring.count; ++i) queue[i] = value;
    device.jitter.finished = true;
    device.wake_hit_us = 1;
}

static void sources(void)
{
    memcpy(ack, "QRA2", 4);
    for (int i = 0; i < 3; ++i) ack[5 + 2 * i] = ACK_BLOCKS;
    for (int i = 0; i < N; ++i) native[i] = 10000;
    for (int i = 0; i < 3 * ACK_BLOCKS; ++i)
        qr_adpcm_encode(ack + 10 + i * QR_ADPCM_BLOCK, native, N);
    for (int source = 0; source <= QR_RENDER_SOURCES; ++source) {
        reset(2);
        if (source == QR_RENDER_WAKE_CACHE) {
            static int16_t cached[2 * N];
            for (int i = 0; i < 2 * N; ++i) cached[i] = 10000;
            device.clip = (qr_cache_clip_t){cached, 2 * N};
            device.cue_remaining = device.clip_samples = device.clip.samples;
            device.wake_hit_us = 1;
        } else if (source == QR_RENDER_INTERRUPT_ADPCM || source == QR_RENDER_FALLBACK_TONE) {
            device.cue_kind = QR_ACK_INTERRUPT;
            device.cue_hit_us = 1;
            device.interrupt_samples = qr_ack_samples(source == QR_RENDER_INTERRUPT_ADPCM ? "Momo" : "unknown");
            device.cue_remaining = device.interrupt_samples ? device.interrupt_samples : QR_CUE_SAMPLES;
        } else {
            fill_cloud(source == QR_RENDER_CLOUD ? QR_NATIVE_RATE : QR_CLOUD_RATE, 10000);
        }
        play();
        CHECK(enabled == 1 && pa);
        if (source == QR_RENDER_WAKE_CACHE) CHECK(!device.clip.data && !device.clip_samples);
        for (int i = 0; i < QR_RENDER_SOURCES; ++i)
            CHECK(device.stats.rendered[i] == ((i == source || (source == QR_RENDER_SOURCES && i == QR_RENDER_CLOUD)) ? 2u : 0u));
        if (source == QR_RENDER_INTERRUPT_ADPCM || source == QR_RENDER_FALLBACK_TONE) {
            CHECK(device.timing.cue_us && device.timing.interrupt_cached == (source == QR_RENDER_INTERRUPT_ADPCM));
        } else {
            CHECK(device.timing.wake_us && device.timing.wake_cached == (source == QR_RENDER_WAKE_CACHE));
        }
        if (source == QR_RENDER_FALLBACK_TONE) CHECK(output[1][4] == 532);
        else CHECK(abs(output[1][0] - 4715) <= 1);
    }
}

static void transitions(void)
{
    for (int zero = 0; zero <= 1; ++zero) {
        reset(5 + DRAIN_BLOCKS);
        fill_cloud(QR_NATIVE_RATE, 10000);
        zero_level = zero;
        mute_at = 2;
        restore_at = 3;
        play();
        CHECK(enabled == 2 && disabled == 1 && pa);
        CHECK(off_at == 3 + DRAIN_BLOCKS && on_at == off_at + 1);
        CHECK(device.far_until == qr_mic_echo_until(1000000 + (3 + DRAIN_BLOCKS) * 16000, 0, CONFIG_QR_AEC_DELAY_MS));
        CHECK(output[1][0] == 4715);
        CHECK(output[2][0] == 4698 && output[2][N - 1] == 0);
        for (int j = 1; j < N; ++j)
            CHECK(output[2][j] <= output[2][j - 1] && output[2][j - 1] - output[2][j] <= 19);
        for (unsigned i = 3; i < 3 + DRAIN_BLOCKS; ++i)
            for (int j = 0; j < N; ++j) CHECK(!output[i][j]);
        CHECK(output[3 + DRAIN_BLOCKS][0] < 20 && output[3 + DRAIN_BLOCKS][N - 1] == 4715);
    }
    reset(3);
    volume.muted = true;
    fill_cloud(QR_NATIVE_RATE, INT16_MIN);
    play();
    CHECK(!enabled && !pa && !device.stats.rendered[QR_RENDER_CLOUD]);
    for (unsigned i = 0; i < limit * N; ++i) CHECK(!reference[i]);
    reset(2);
    fill_cloud(QR_NATIVE_RATE, 0);
    play();
    CHECK(!enabled && !pa);
    reset(1);
    fill_cloud(QR_NATIVE_RATE, 10000);
    fail_at = 1;
    play();
    CHECK(!enabled && !device.stats.rendered[QR_RENDER_CLOUD] && device.ref.count == REFERENCE_DELAY);
    for (unsigned i = 0; i < REFERENCE_DELAY; ++i) CHECK(!reference[i]);
    reset(1);
    fill_cloud(QR_NATIVE_RATE, 10000);
    stale_at = 1;
    play();
    CHECK(!enabled && !device.ref.count && !device.stats.rendered[QR_RENDER_CLOUD]);
}

static void mute_races(void)
{
    // A mute between writes is visible before rendering. Permit just the
    // fade after the request. Never queue the old stream while draining.
    reset(5 + DRAIN_BLOCKS);
    fill_cloud(QR_NATIVE_RATE, 10000);
    mute_after = 2;
    play();
    CHECK(enabled == 1 && disabled == 1 && !pa && off_at == 3 + DRAIN_BLOCKS);
    CHECK(output[2][0] == 4698 && output[2][N - 1] == 0);
    for (unsigned i = 3; i < writes; ++i)
        for (int j = 0; j < N; ++j) CHECK(!output[i][j]);
    CHECK(device.stats.rendered[QR_RENDER_CLOUD] == 3);

    // The first write can already be in DMA when mute is observed. Cancel
    // immediately, but never amplify it, even after a rapid restore.
    reset(2 + DRAIN_BLOCKS);
    fill_cloud(QR_NATIVE_RATE, 10000);
    for (int i = 0; i < N; ++i) queue[(1 + DRAIN_BLOCKS) * N + i] = -8000;
    mute_at = 1;
    restore_at = 2;
    play();
    CHECK(enabled == 1 && on_at == 2 + DRAIN_BLOCKS && !disabled);
    for (unsigned i = 1; i < 1 + DRAIN_BLOCKS; ++i)
        for (int j = 0; j < N; ++j) CHECK(!output[i][j]);
    CHECK(output[1 + DRAIN_BLOCKS][N - 1] == -3858);

    // A failed or revoked fade must enter the hard stop path immediately.
    for (int fail = 0; fail < 2; ++fail) {
        reset(3);
        fill_cloud(QR_NATIVE_RATE, 10000);
        mute_at = 2;
        if (fail) fail_at = 3;
        else interrupt_at = 3;
        play();
        CHECK(output[2][0] == 4698 && output[2][N - 1] == 0);
        CHECK(!pa && enabled == 1 && disabled == 1 && off_at == 3);
        CHECK(device.mute_blocks == DRAIN_BLOCKS && device.playback_epoch == 1);
        CHECK(device.ref.count == REFERENCE_DELAY && device.stats.rendered[QR_RENDER_CLOUD] == 2);
        for (int i = 0; i < REFERENCE_DELAY; ++i) CHECK(!reference[i]);
    }

    // Never fade across a boundary from the last cue into a new cloud reply.
    reset(3);
    fill_cloud(QR_NATIVE_RATE, 10000);
    device.cue_remaining = 2 * N;
    device.cue_kind = QR_ACK_INTERRUPT;
    device.interrupt_samples = qr_ack_samples("Momo");
    mute_at = 2;
    play();
    for (int i = 0; i < N; ++i) CHECK(!output[2][i]);

    // With mute observed on an all-zero opening frame PA must stay down.
    reset(3);
    fill_cloud(QR_NATIVE_RATE, 10000);
    memset(queue, 0, N * sizeof(*queue));
    mute_at = 1;
    play();
    CHECK(!pa && !enabled);
    for (int i = 0; i < 3 * N; ++i) CHECK(!reference[i]);
}

static void edges(void)
{
    // Leading silent ADPCM block, then an audible interruption and its DMA tail.
    reset(ACK_BLOCKS + DRAIN_BLOCKS);
    memset(ack + 10, 0, QR_ADPCM_BLOCK);
    device.cue_kind = QR_ACK_INTERRUPT;
    device.cue_hit_us = 100;
    device.cue_remaining = device.interrupt_samples = qr_ack_samples("Momo");
    play();
    CHECK(device.timing.interrupt_cached && device.timing.cue_us == 1032000 - 100);
    CHECK(enabled == 1 && disabled == 1 && !pa && !device.pa_tail);
    CHECK(device.stats.rendered[QR_RENDER_INTERRUPT_ADPCM] == ACK_BLOCKS - 1);
    CHECK(device.far_until == qr_mic_echo_until(esp_timer_get_time(), 1080000, CONFIG_QR_AEC_DELAY_MS));

    reset(2);
    fill_cloud(QR_NATIVE_RATE, 10000);
    device.jitter.startup_us = 99;
    memset(queue, 0, N * sizeof(*queue));
    play();
    CHECK(device.timing.pcm_us == 1032000 - 99 && device.timing.wake_us == 1032000 - 1);
    CHECK(device.stats.rendered[QR_RENDER_CLOUD] == 1);
    reset(2);
    fill_cloud(QR_NATIVE_RATE, 10000);
    volume.level = 0;
    play();
    CHECK(!device.wake_hit_us && !device.timing.wake_us && !enabled);

    // A mute observed at the first write must not enable PA even for one tick.
    reset(3);
    fill_cloud(QR_NATIVE_RATE, 10000);
    mute_at = 1;
    play();
    CHECK(!enabled && !pa && output[0][N - 1] == 4715);
    CHECK(!output[1][N - 1] && !output[2][N - 1]);

    reset(2);
    device.cue_remaining = QR_CUE_SAMPLES;
    device.cue_kind = QR_ACK_WAKE;
    volume.level = 50;
    play();
    CHECK(output[1][4] == 266 && device.stats.rendered[QR_RENDER_FALLBACK_TONE] == 2);
    CHECK(!device.timing.cue_us && !device.timing.interrupt_cached);
}

static void switch_voice(void)
{
    // RX prepares a new voice only after the old clip is released. The
    // previous frame must already have been copied out of the PSRAM bank.
    reset(2);
    qr_profile_t profile;
    qr_profile_defaults(&profile);
    CHECK(qr_cache_bind("Momo", "Momo"));
    CHECK(qr_cache_prepare(&profile));
    for (int i = 0; i < ACK_BLOCKS * N; ++i) queue[i] = 12000;
    CHECK(qr_cache_put(queue, ACK_BLOCKS * N, QR_NATIVE_RATE));
    xSemaphoreTake(device.lock, portMAX_DELAY);
    select_clip_locked(&device);
    device.cue_remaining = device.clip_samples;
    xSemaphoreGive(device.lock);
    playback_t p = {0};
    CHECK(prepare_playback(&device, &p) && p.cached && device.clip.data);
    xSemaphoreTake(device.lock, portMAX_DELAY);
    interrupt_locked(&device, 0);
    xSemaphoreGive(device.lock);
    CHECK(!device.clip.data && !device.clip_samples && !device.cue_remaining);
    char name[] = "Cici";
    qr_audio_set_voice(&device, name);
    CHECK(qr_cache_bind(name, name));
    strcpy(name, "Tina");
    CHECK(!strcmp(device.voice, "Cici") && device.interrupt_samples == ACK_BLOCKS * N);
    qr_cache_clip_t clip;
    CHECK(qr_cache_prepare(&profile) && !qr_cache_pick(&clip));
    for (int i = 0; i < N; ++i) CHECK(native[i] == 12000);

    // Give the new voice a distinct polarity, then render it through I2S.
    for (int i = 0; i < N; ++i) native[i] = -10000;
    for (int i = ACK_BLOCKS; i < 2 * ACK_BLOCKS; ++i)
        qr_adpcm_encode(ack + 10 + i * QR_ADPCM_BLOCK, native, N);
    device.mute_blocks = 0;
    device.ref.count = 0;
    device.cue_kind = QR_ACK_INTERRUPT;
    device.cue_remaining = device.interrupt_samples;
    play();
    CHECK(output[1][0] == -4715 && device.stats.rendered[QR_RENDER_INTERRUPT_ADPCM] == 2);
}

static void custom_interrupt(void)
{
    qr_config_t cfg = {.voice = "Cici", .custom_voice = "Clone-01"};
    for (int custom = 1; custom >= 0; --custom) {
        reset(QR_CUE_SAMPLES / N);
        if (!custom) cfg.custom_voice[0] = 0;
        const char *target = qr_effective_voice(&cfg);
        CHECK(qr_cache_bind(cfg.voice, target));
        qr_audio_set_voice(&device, target);
        device.gate = (qr_mic_gate_t){.mode = QR_MIC_HANDOFF, .stop_us = 500000};
        device.cue_hit_us = 500000;
        xSemaphoreTake(device.lock, portMAX_DELAY);
        handoff_locked(&device);
        xSemaphoreGive(device.lock);
        CHECK(device.timing.handoff == QR_HANDOFF_CUE && device.cue_kind == QR_ACK_INTERRUPT);
        CHECK(device.cue_remaining == QR_CUE_SAMPLES && QR_CUE_SAMPLES * 1000 == QR_NATIVE_RATE * 80);
        play();
        // The test clip is also 80 ms. Check the actual renderer and waveform.
        CHECK(device.timing.interrupt_cached == !custom && !device.cue_remaining);
        CHECK(device.stats.rendered[QR_RENDER_FALLBACK_TONE] == (custom ? limit : 0));
        CHECK(device.stats.rendered[QR_RENDER_INTERRUPT_ADPCM] == (custom ? 0 : limit));
        if (custom) {
            CHECK(!device.voice && !device.interrupt_samples && output[1][4] == 532);
        } else {
            CHECK(!strcmp(device.voice, "Cici") && output[1][0] == -4715);
        }
    }
}

static void compression(void)
{
    // Sweep every symmetric input pair. No inversion or hard saturation,
    // even immediately below the unchanged peak limit.
    qr_render_t r = {.level = 3500};
    int prev = 0;
    for (int base = 0; base < 32768; base += N / 2) {
        for (int i = 0; i < N; i += 2) {
            native[i] = base + i / 2;
            native[i + 1] = -native[i];
        }
        CHECK(qr_render_final(&r, 100, native, stereo));
        for (int i = 0; i < N; i += 2) {
            CHECK(native[i] == -native[i + 1] && native[i] >= prev && native[i] <= 11468);
            prev = native[i];
        }
    }
    CHECK(prev == 11468 && native[N - 32] < prev);
    r = (qr_render_t){0};
    prev = 0;
    for (unsigned v = 0; v <= 100; ++v) {
        for (int i = 0; i < N; ++i) native[i] = 10000;
        CHECK(qr_render_final(&r, v, native, stereo) == (v != 0));
        for (int i = 0; i < N; ++i) {
            CHECK(native[i] >= prev && native[i] - prev <= 2);
            prev = native[i];
        }
        CHECK(prev == (int)(471590 * v / 10000));
    }
}

static void ramps(void)
{
    qr_render_t r = {0};
    const unsigned levels[] = {1, 100, 12, 255, 0, 100};
    int previous = 0;
    for (unsigned j = 0; j < sizeof(levels) / sizeof(levels[0]); ++j) {
        for (int i = 0; i < N; ++i) native[i] = (i & 1) ? INT16_MIN : INT16_MAX;
        CHECK(qr_render_final(&r, levels[j], native, stereo));
        for (int i = 0; i < N; ++i) {
            CHECK(abs(native[i]) <= 11468);
            CHECK(abs(abs(native[i]) - previous) < 50);
            previous = abs(native[i]);
        }
        CHECK(previous == (int)((levels[j] > 100 ? 100 : levels[j]) * 35 * 32768 / 10000));
    }
}

unsigned test_wake(void);

int main(void)
{
    checks += test_wake();
    sources();
    transitions();
    mute_races();
    edges();
    switch_voice();
    custom_interrupt();
    compression();
    ramps();
    printf("audio4: %u/%u checks PASS\n", checks, checks);
    return 0;
}

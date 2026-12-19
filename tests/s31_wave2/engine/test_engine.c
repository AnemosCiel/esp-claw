// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "engine_internal.h"
#include "qr_lua.h"
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static unsigned checks;
#define CHECK(test) do { \
    if (!(test)) { fprintf(stderr, "engine FAIL line %d: %s\n", __LINE__, #test); exit(1); } \
    checks++; \
} while (0)
#define WAIT(expr) do { \
    uint64_t until = e_now_us() + 3000000; \
    while (!(expr) && e_now_us() < until) pause_ms(1); \
    CHECK(expr); \
} while (0)
#define SOURCE(text) (engine_source_t){(text), sizeof(text) - 1}
static bool code(const char *value, const char *expected)
{
    return value && !strcmp(value, expected);
}

static void pause_ms(unsigned ms)
{
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000};
    nanosleep(&t, NULL);
#endif
}

static atomic_bool hold[E_VOICE_HOOK + 1], entered[E_VOICE_HOOK + 1];
static atomic_uint probes[E_VOICE_HOOK + 1];
static atomic_uint skip[E_VOICE_HOOK + 1];
static atomic_bool retry_safe, writing, violation;
static atomic_uint safeties, submitted;
static _Atomic uint64_t pending;

#ifdef ENGINE_HOST_MULTI_HEAP
static atomic_uint physical_peak[3], closed;

void engine_host_arena_cleanup(multi_heap_handle_t heap, size_t capacity)
{
    multi_heap_info_t info;
    multi_heap_get_info(heap, &info);
    if (info.allocated_blocks || info.free_blocks != 1 || info.minimum_free_bytes > capacity)
        atomic_store(&violation, true);
    unsigned index = capacity < ENGINE_COMPILE_BYTES ? 0 : capacity == ENGINE_COMPILE_BYTES ? 1 : 2;
    unsigned used = (unsigned)(capacity - info.minimum_free_bytes);
    unsigned peak = atomic_load(&physical_peak[index]);
    while (peak < used && !atomic_compare_exchange_weak(&physical_peak[index], &peak, used)) {}
    atomic_fetch_add(&closed, 1);
}

static void fragmentation_test(void)
{
    engine_arena_t arena = {0};
    CHECK(engine_arena_open(&arena, ENGINE_COMPILE_BYTES));
    multi_heap_info_t initial, holes, final;
    multi_heap_get_info(arena.heap, &initial);
    void *blocks[ENGINE_COMPILE_BYTES / 256] = {0};
    size_t count = 0;
    while (count < sizeof(blocks) / sizeof(*blocks)) {
        blocks[count] = engine_arena_resize(&arena, NULL, 256);
        if (!blocks[count]) break;
        count++;
    }
    CHECK(count > 300 && count < sizeof(blocks) / sizeof(*blocks));
    for (size_t i = 0; i < count; i += 2) engine_arena_free(&arena, blocks[i]);
    multi_heap_get_info(arena.heap, &holes);
    CHECK(holes.total_free_bytes > 40000 && holes.largest_free_block < 1024);
    CHECK(!engine_arena_resize(&arena, NULL, 1024));
    for (size_t i = 1; i < count; i += 2) engine_arena_free(&arena, blocks[i]);
    multi_heap_get_info(arena.heap, &final);
    CHECK(final.total_free_bytes == initial.total_free_bytes && final.free_blocks == 1);
    printf("fragmented free=%zu largest=%zu recovered=%zu capacity=%zu\n",
           holes.total_free_bytes, holes.largest_free_block, final.total_free_bytes, arena.capacity);
    engine_arena_close(&arena);
}
#endif

static void probe(e_probe_t point)
{
    atomic_fetch_add(&probes[point], 1);
    if (atomic_load(&hold[point])) {
        if (atomic_load(&skip[point])) {
            atomic_fetch_sub(&skip[point], 1);
            return;
        }
        atomic_store(&entered[point], true);
        while (atomic_load(&hold[point])) pause_ms(1);
    }
}

static void block(e_probe_t point)
{
    atomic_store(&entered[point], false);
    atomic_store(&hold[point], true);
}

static bool safe_outputs(void)
{
    if (atomic_load(&writing) || !engine_latched()) atomic_store(&violation, true);
    atomic_fetch_add(&safeties, 1);
    return !atomic_load(&retry_safe);
}

// Simulates the store owner. Immediate completion deliberately re-enters
// the engine. A deferred request does not return a result until the test asks.
static bool kv_submit(const engine_kv_request_t *r)
{
    if (r->slot != 2 || strcmp(r->script, "Demo_1") || !engine_kv_current(r->id))
        atomic_store(&violation, true);
    atomic_fetch_add(&submitted, 1);
    if (!strcmp(r->key, "slow")) {
        atomic_store(&pending, r->id);
    } else if (!strcmp(r->key, "full")) {
        return false;
    } else if (!strcmp(r->key, "bad")) {
        engine_kv_complete(r->id, true, "x", ENGINE_VALUE_MAX + 1);
    } else if (r->write) {
        bool ok = r->length == ENGINE_VALUE_MAX && r->value[0] == 'x' &&
                  r->value[ENGINE_VALUE_MAX - 1] == 'x';
        engine_kv_complete(r->id, ok, NULL, 0);
    } else {
        char text[] = "ok";
        engine_kv_complete(r->id, true, text, 2);
        text[0] = 'z';
        engine_kv_complete(r->id, false, NULL, 0);
    }
    return true;
}

static engine_lane_status_t status_of(unsigned lane)
{
    engine_lane_status_t status = {0};
    if (!engine_fleet_status(lane, &status)) abort();
    return status;
}

static void start(unsigned lane, const char *src)
{
    CHECK(!engine_fleet_start(lane, 2, "Demo_1", src, strlen(src)));
}

static void compile_tests(void)
{
    engine_compile_stats_t stats;
    static char entry[ENGINE_SOURCE_MAX + 1];
    memset(entry, ' ', sizeof(entry));
    memcpy(entry, "while true do end", 17);
    engine_source_t pack[5] = {
        {entry, ENGINE_SOURCE_MAX - 4 * 8}, SOURCE("return 1"), SOURCE("return 2"),
        SOURCE("return 3"), SOURCE("return 4")
    };
    unsigned before = atomic_load(&probes[E_COMPILE_CHUNK]);
    CHECK(!engine_compile(pack, 5, &stats));
    CHECK(stats.peak_bytes && stats.peak_bytes <= ENGINE_COMPILE_BYTES);
    CHECK(stats.elapsed_us < ENGINE_COMPILE_US && stats.epoch == engine_epoch());
    CHECK(atomic_load(&probes[E_COMPILE_CHUNK]) >= before + 48);
    printf("compile pack=12288 peak=%zu elapsed_us=%" PRIu64 "\n", stats.peak_bytes, stats.elapsed_us);
    pack[0].length++;
    CHECK(code(engine_compile(pack, 5, NULL), "entry_too_large"));
    CHECK(code(engine_compile(pack, 6, NULL), "invalid_source"));
    pack[0].length = SIZE_MAX;
    CHECK(code(engine_compile(pack, 1, NULL), "entry_too_large"));
    pack[0] = SOURCE("return\0x");
    CHECK(code(engine_compile(pack, 1, NULL), "invalid_source"));
    pack[0] = SOURCE("\x1bLua");
    CHECK(code(engine_compile(pack, 1, NULL), "syntax"));
    pack[0] = SOURCE("return 0");
    pack[4] = SOURCE("local =");
    CHECK(code(engine_compile(pack, 5, NULL), "syntax"));
    memcpy(entry, "return ", 7);
    memset(entry + 7, '(', 300);
    entry[307] = '1';
    memset(entry + 308, ')', 300);
    pack[0] = (engine_source_t){entry, 608};
    CHECK(code(engine_compile(pack, 1, NULL), "syntax"));
    size_t n = 0;
    for (unsigned i = 0; n + 16 < ENGINE_SOURCE_MAX; ++i)
        n += (size_t)snprintf(entry + n, sizeof(entry) - n, "a%u=1;", i);
    memset(entry + n, ' ', ENGINE_SOURCE_MAX - n);
    pack[0] = (engine_source_t){entry, ENGINE_SOURCE_MAX};
    CHECK(code(engine_compile(pack, 1, &stats), "compile_memory"));
    CHECK(stats.peak_bytes <= ENGINE_COMPILE_BYTES && stats.peak_bytes > 0);
    printf("compile memory_guard_peak=%zu\n", stats.peak_bytes);
}

typedef struct {
    const char *error;
    engine_compile_stats_t stats;
} compilation_t;

static void *compile_job(void *ptr)
{
    compilation_t *job = ptr;
    char text[512];
    memset(text, ' ', sizeof(text));
    memcpy(text, "return 42", 9);
    engine_source_t source = {text, sizeof(text)};
    job->error = engine_compile(&source, 1, &job->stats);
    return NULL;
}

static pthread_t begin_compile(compilation_t *job)
{
    // Stop on the second read. A complete, valid prefix is already parsed.
    atomic_store(&skip[E_COMPILE_CHUNK], 1);
    block(E_COMPILE_CHUNK);
    pthread_t thread;
    CHECK(!pthread_create(&thread, NULL, compile_job, job));
    WAIT(atomic_load(&entered[E_COMPILE_CHUNK]));
    engine_source_t source = SOURCE("return 42");
    CHECK(code(engine_compile(&source, 1, NULL), "busy"));
    return thread;
}

static void timeout_test(void)
{
    compilation_t job;
    pthread_t thread = begin_compile(&job);
    pause_ms(30);
    atomic_store(&hold[E_COMPILE_CHUNK], false);
    CHECK(!pthread_join(thread, NULL));
    CHECK(code(job.error, "compile_timeout"));
    CHECK(job.stats.elapsed_us >= ENGINE_COMPILE_US);
}

static void lane_tests(void)
{
    CHECK(code(engine_fleet_start(4, 0, "foo", "x", 1), "invalid_args"));
    CHECK(code(engine_fleet_start(1, 4, "foo", "x", 1), "invalid_args"));
    CHECK(code(engine_fleet_start(1, 0, "aux", "x", 1), "invalid_args"));
    CHECK(code(engine_fleet_start(1, 0, "../foo", "x", 1), "invalid_args"));
    CHECK(code(engine_fleet_start(1, 0, "foo", "x", SIZE_MAX), "invalid_source"));
    CHECK(!engine_fleet_stop(0) && !engine_fleet_stop(4));
    start(0, "secret=123; sleep(86400000)");
    WAIT(status_of(0).state == ENGINE_SLEEPING);
    CHECK(code(engine_fleet_start(0, 1, "foo", "x", 1), "busy"));
    start(1, "if secret or os or io or debug or _G or load or package or coroutine or "
             "device or string or collectgarbage or require or dofile or loadfile or "
             "gpio or file or wifi or http or tostring or args or kv.open or kv.delete or "
             "not kv.get or not kv.set or not sleep or not pcall then missing() end "
             "if pcall(function() sleep(-1) end) then missing() end "
             "local ok,a=pcall(function() sleep(0) return 42 end) "
             "if not ok or a~=42 then missing() end");
    WAIT(status_of(1).state == ENGINE_DONE);
    start(2, "local x='a' while true do x=x..x end");
    WAIT(status_of(2).state == ENGINE_FAILED);
    CHECK(code(status_of(2).error, "memory") && status_of(2).peak_bytes <= ENGINE_LANE_BYTES);
    start(3, "local =");
    WAIT(status_of(3).state == ENGINE_FAILED);
    CHECK(code(status_of(3).error, "syntax"));
    CHECK(engine_fleet_stop(0));
    WAIT(status_of(0).state == ENGINE_STOPPED);
}

static void kv_tests(void)
{
    start(0, "local x='x' for i=1,10 do x=x..x end "
             "if not kv.set('Key_1',x) or kv.get('Key_1')~='ok' then missing() end "
             "if kv.set('x',x..'x') or kv.set('x','a\\0b') or kv.get('../') "
             "or kv.set('full','x') or kv.get('bad') then missing() end");
    WAIT(status_of(0).state == ENGINE_DONE);
    CHECK(atomic_load(&submitted) == 4 && !atomic_load(&violation));
    start(0, "if kv.get('slow') then missing() end");
    WAIT(status_of(0).state == ENGINE_WAIT_KV);
    uint64_t old = atomic_load(&pending);
    CHECK(old && engine_kv_current(old));
    start(1, "return 1");
    WAIT(status_of(1).state == ENGINE_DONE);
    CHECK(engine_fleet_stop(0));
    CHECK(!engine_kv_current(old));
    WAIT(status_of(0).state == ENGINE_STOPPED);
    start(0, "if kv.get('slow')~='new' then missing() end");
    WAIT(status_of(0).state == ENGINE_WAIT_KV);
    uint64_t id = atomic_load(&pending);
    CHECK(id != old && engine_kv_current(id));
    engine_kv_complete(old, true, "old", 3);
    engine_kv_complete(id, true, "new", 3);
    WAIT(status_of(0).state == ENGINE_DONE);
    CHECK(!engine_kv_current(id));
    start(0, "if kv.get('slow') then missing() end");
    WAIT(status_of(0).state == ENGINE_WAIT_KV);
    id = atomic_load(&pending);
    WAIT(status_of(0).state == ENGINE_DONE);
    CHECK(!engine_kv_current(id));
    start(0, "kv.get('slow')");
    WAIT(status_of(0).state == ENGINE_WAIT_KV);
    id = atomic_load(&pending);
    engine_kill_all();
    CHECK(!engine_kv_current(id));
    WAIT(engine_quiescent());
    CHECK(engine_arm());
    engine_kv_complete(id, true, "old", 3);
    CHECK(!engine_kv_current(id));
}

typedef struct {
    const char *source, *error;
    uint32_t epoch;
    qr_lua_result_t result;
    bool deny_light;
    atomic_bool done;
} voice_t;

static void voice_job(void *ptr, uint32_t epoch)
{
    voice_t *voice = ptr;
    voice->epoch = epoch;
    voice->error = qr_lua_run(voice->source, strlen(voice->source), NULL, 0,
                              !voice->deny_light, &voice->result);
    atomic_store(&voice->done, true);
}

static void queue_voice(voice_t *voice, const char *source)
{
    voice->source = source;
    atomic_store(&voice->done, false);
    uint64_t until = e_now_us() + 1000000;
    bool ok = engine_voice_submit(voice_job, voice);
    while (!ok && e_now_us() < until) {
        pause_ms(1);
        ok = engine_voice_submit(voice_job, voice);
    }
    CHECK(ok);
}

static void voice_tests(void)
{
    voice_t voice = {0};
    CHECK(!engine_voice_epoch());
    CHECK(code(qr_lua_run("return 1", 8, NULL, 0, true, &voice.result), "cancelled"));
    queue_voice(&voice, "if pcall or io or os or load or kv or sleep or gpio or debug or "
                         "file or wifi or http or device.gpio or package or require or "
                         "not tostring or not device.uptime_s or not device.internal_free_kib or "
                         "not device.psram_free_kib or not device.local_time then missing() end "
                         "device.light(1,2,3);return 'ok'");
    WAIT(atomic_load(&voice.done));
    CHECK(!voice.error && !strcmp(voice.result.text, "ok"));
    CHECK(voice.result.set_light && voice.result.blue == 3 && voice.epoch == engine_epoch());
    voice.deny_light = true;
    queue_voice(&voice, "device.light(1,2,3);return 'forbidden'");
    WAIT(atomic_load(&voice.done));
    CHECK(code(voice.error, "light_denied") && !voice.result.set_light);
    voice.deny_light = false;
    unsigned before = atomic_load(&probes[E_VOICE_HOOK]);
    queue_voice(&voice, "device.light(1,2,3);while true do end");
    WAIT(atomic_load(&voice.done));
    CHECK(code(voice.error, "budget") && !voice.result.set_light);
    CHECK(atomic_load(&probes[E_VOICE_HOOK]) == before + 500);
    queue_voice(&voice, "local s='a' while true do s=s..s end");
    WAIT(atomic_load(&voice.done));
    CHECK(code(voice.error, "memory") && voice.result.peak_bytes <= 128 * 1024);
    printf("voice memory_guard_peak=%zu hooks=500\n", voice.result.peak_bytes);
    block(E_VOICE_HOOK);
    queue_voice(&voice, "local x=0; for i=1,1000 do x=x+i end return 'late'");
    WAIT(atomic_load(&entered[E_VOICE_HOOK]));
    pause_ms(110);
    atomic_store(&hold[E_VOICE_HOOK], false);
    WAIT(atomic_load(&voice.done));
    CHECK(code(voice.error, "budget") && !voice.result.text[0]);

    static char text[ENGINE_SOURCE_MAX + 1];
    memset(text, ' ', ENGINE_SOURCE_MAX);
    const char *prefix = "device.light(1,2,3);return 'prefix'";
    memcpy(text, prefix, strlen(prefix));
    before = atomic_load(&probes[E_VOICE_CHUNK]);
    queue_voice(&voice, text);
    WAIT(atomic_load(&voice.done));
    CHECK(!voice.error && voice.result.set_light && !strcmp(voice.result.text, "prefix"));
    CHECK(atomic_load(&probes[E_VOICE_CHUNK]) == before + 49);
    atomic_store(&skip[E_VOICE_CHUNK], 1);
    block(E_VOICE_CHUNK);
    queue_voice(&voice, text);
    WAIT(atomic_load(&entered[E_VOICE_CHUNK]));
    engine_kill_all();
    atomic_store(&hold[E_VOICE_CHUNK], false);
    WAIT(engine_quiescent());
    CHECK(atomic_load(&voice.done) && code(voice.error, "cancelled"));
    CHECK(!voice.result.set_light && !voice.result.text[0]);
    CHECK(engine_arm());
}

static void pressure_test(void)
{
    // The table stays live on the VM stack while all four lanes are busy.
    block(E_FLEET_SLICE);
    for (unsigned i = 0; i < ENGINE_LANES; ++i)
        start(i, "local t={} for j=1,4 do local a={} t[j]=a for i=1,1024 do a[i]=i end end "
                 "while true do pcall(function() while true do t[1][1]=t[2][2] end end) end");
    WAIT(atomic_load(&entered[E_FLEET_SLICE]));
    atomic_store(&hold[E_FLEET_SLICE], false);
    for (unsigned i = 0; i < ENGINE_LANES; ++i) {
        WAIT(status_of(i).slices >= 20);
        CHECK(status_of(i).state == ENGINE_RUNNING);
        CHECK(status_of(i).peak_bytes <= ENGINE_LANE_BYTES);
    }
    engine_pool_status_t pool;
    engine_pool_status(&pool);
    CHECK(pool.used_bytes >= 4 * 32768 && pool.used_bytes <= pool.peak_bytes);
    CHECK(pool.peak_bytes <= ENGINE_POOL_BYTES);
    printf("fleet metadata=%zu active=%zu peak=%zu\n", pool.metadata_bytes, pool.used_bytes, pool.peak_bytes);
#ifdef ENGINE_HOST_MULTI_HEAP
    CHECK(pool.reserved_bytes >= pool.metadata_bytes + 4 * ENGINE_LANE_BYTES);
    CHECK(pool.peak_reserved_bytes == pool.reserved_bytes && pool.peak_reserved_bytes <= ENGINE_POOL_BYTES);
    printf("fleet reserved_with_metadata=%zu limit=%d\n", pool.peak_reserved_bytes, ENGINE_POOL_BYTES);
#endif
    // Freeze a single round for all four samples. Keep it paused into kill_test.
    block(E_FLEET_SLICE);
    WAIT(atomic_load(&entered[E_FLEET_SLICE]));
    uint64_t low = UINT64_MAX, high = 0;
    for (unsigned i = 0; i < ENGINE_LANES; ++i) {
        uint64_t slices = status_of(i).slices;
        if (slices < low) low = slices;
        if (slices > high) high = slices;
    }
    CHECK(high - low <= 4);
    printf("fairness slices_min=%" PRIu64 " slices_max=%" PRIu64 "\n", low, high);
}

static void kill_test(void)
{
    uint32_t epoch = engine_epoch();
    unsigned safe = atomic_load(&safeties);
    unsigned feeds = atomic_load(&probes[E_FEED]);
    CHECK(feeds > 0);
    block(E_VOICE_HOOK);
    voice_t voice = {0};
    queue_voice(&voice, "device.light(1,2,3);while true do end");
    WAIT(atomic_load(&entered[E_VOICE_HOOK]));
    CHECK(!engine_voice_submit(voice_job, &voice));
    compilation_t job;
    pthread_t thread = begin_compile(&job);
    CHECK(engine_output_begin(epoch));
    atomic_store(&writing, true);
    CHECK(!engine_output_begin(epoch));
    uint64_t start_us = e_now_us();
    uint32_t phase = engine_kill_all();
    CHECK(phase != epoch && engine_latched() && !engine_epoch_valid(epoch));
    CHECK(!engine_arm() && !engine_quiescent());
    CHECK(!engine_output_begin(epoch));
    pause_ms(3);
    CHECK(atomic_load(&safeties) == safe && atomic_load(&probes[E_FEED]) == feeds);
    atomic_store(&hold[E_FLEET_SLICE], false);
    atomic_store(&hold[E_COMPILE_CHUNK], false);
    atomic_store(&hold[E_VOICE_HOOK], false);
    atomic_store(&writing, false);
    engine_output_end();
    WAIT(engine_quiescent());
    uint64_t elapsed = e_now_us() - start_us;
    CHECK(elapsed <= 200000);
    CHECK(atomic_load(&safeties) == safe + 1 && !atomic_load(&violation));
    CHECK(!pthread_join(thread, NULL));
    CHECK(code(job.error, "cancelled"));
    CHECK(atomic_load(&voice.done) && code(voice.error, "cancelled"));
    CHECK(!voice.result.text[0] && !voice.result.set_light);
    for (unsigned i = 0; i < ENGINE_LANES; ++i) CHECK(status_of(i).state == ENGINE_STOPPED);
    engine_pool_status_t pool;
    engine_pool_status(&pool);
    CHECK(pool.used_bytes == pool.metadata_bytes);
#ifdef ENGINE_HOST_MULTI_HEAP
    CHECK(pool.reserved_bytes == pool.metadata_bytes);
#endif
    CHECK(!engine_voice_submit(voice_job, &voice));
    CHECK(engine_arm() && !engine_latched());
    CHECK(!engine_arm() && !engine_output_begin(epoch));
    CHECK(code(engine_fleet_start_at(epoch, 0, 1, "x", "x", 1), "stopped"));
    CHECK(!engine_voice_submit_at(epoch, voice_job, &voice));
    engine_source_t src = SOURCE("return 1");
    CHECK(code(engine_compile_at(epoch, &src, 1, NULL), "stopped"));
    printf("kill host_api_to_quiescent_us=%" PRIu64 " active=4+voice+compile+output\n", elapsed);
    printf("compile cancelled elapsed_us=%" PRIu64 " half_round_feeds=0 prior_feeds=%u\n",
           job.stats.elapsed_us, feeds);
}

int main(int argc, char **argv)
{
    engine_config_t cfg = {.safe_outputs = safe_outputs, .kv_submit = kv_submit};
    engine_host_probe = probe;
    CHECK(engine_latched() && !engine_arm() && !engine_init(NULL));
    if (argc == 2 && !strcmp(argv[1], "--no-twdt")) {
        atomic_store(&engine_host_twdt_error, true);
        CHECK(!engine_init(&cfg));
        CHECK(engine_latched() && !engine_arm() && engine_quiescent());
        CHECK(atomic_load(&safeties) == 1 && !atomic_load(&probes[E_FEED]));
        CHECK(!engine_init(&cfg) && !engine_output_begin(engine_epoch()));
        printf("engine startup fault: %u/%u checks PASS\n", checks, checks);
        return 0;
    }
    CHECK(engine_init(&cfg) && !engine_init(&cfg));
    CHECK(engine_epoch_valid(engine_epoch()) && !engine_quiescent());
    compile_tests();
    timeout_test();
    lane_tests();
    kv_tests();
    voice_tests();
    pressure_test();
    kill_test();
    atomic_store(&retry_safe, true);
    unsigned safe = atomic_load(&safeties);
    engine_kill_all();
    WAIT(atomic_load(&safeties) > safe);
    CHECK(!engine_quiescent() && !engine_arm());
    unsigned feeds = atomic_load(&probes[E_FEED]);
    safe = atomic_load(&safeties);
    WAIT(atomic_load(&safeties) > safe);
    CHECK(atomic_load(&probes[E_FEED]) == feeds);
    atomic_store(&retry_safe, false);
    WAIT(engine_quiescent());
    uint32_t prior = engine_epoch();
    CHECK(engine_kill_all() != prior);
    WAIT(engine_quiescent());
    CHECK(engine_arm());
    atomic_store(&engine_host_twdt_error, true);
    WAIT(engine_quiescent());
    CHECK(!engine_arm() && engine_latched());
    engine_host_shutdown();
#ifdef ENGINE_HOST_MULTI_HEAP
    CHECK(!atomic_load(&violation) && atomic_load(&closed) > 20);
    CHECK(atomic_load(&physical_peak[0]) <= ENGINE_LANE_BYTES);
    CHECK(atomic_load(&physical_peak[1]) <= ENGINE_COMPILE_BYTES);
    CHECK(atomic_load(&physical_peak[2]) <= 128 * 1024);
    printf("TLSF peak incl overhead lane=%u compile=%u voice=%u coalesced=%u\n",
           atomic_load(&physical_peak[0]), atomic_load(&physical_peak[1]),
           atomic_load(&physical_peak[2]), atomic_load(&closed));
    fragmentation_test();
    CHECK(!atomic_load(&violation));
#endif
    printf("engine: %u/%u checks PASS\n", checks, checks);
    return 0;
}

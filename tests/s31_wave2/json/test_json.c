// SPDX-License-Identifier: Apache-2.0
#include "s31_json.h"

#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sched.h>
#endif

static unsigned checks;
#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { \
        fprintf(stderr, "failed at line %d: %s\n", __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

static bool accepts(const char *text, size_t len, size_t bytes, unsigned depth, unsigned nodes)
{
    cJSON *root = s31_json_parse(text, len, bytes, depth, nodes);
    bool accepted = root != NULL;
    cJSON_Delete(root);
    return accepted;
}

#define ACCEPT(text) accepts(text, sizeof(text) - 1, 32768, 16, 1024)

#ifdef _WIN32
// Put the end of each span against an inaccessible page. A mistaken
// strlen(), len + 1 read or lookahead past truncated input will fault.
static void guard_page(void)
{
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    size_t page = info.dwPageSize;
    char *base = VirtualAlloc(NULL, page * 2, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    CHECK(base);
    DWORD old;
    CHECK(VirtualProtect(base + page, page, PAGE_NOACCESS, &old));
    const char *spans[] = {"0", "1.125e+3", "false", "\"\\ud83d\\ude00\"", "[{\"k\":0}]",
                           "\"\xf0\x9f\x98\x80\"", "{}\r\n"};
    for (size_t i = 0; i < sizeof(spans) / sizeof(*spans); ++i) {
        size_t len = strlen(spans[i]);
        for (size_t n = 1; n <= len; ++n) {
            char *p = base + page - n;
            memcpy(p, spans[i], n);
            bool ok = accepts(p, n, n, 16, 32);
            if (n == len) {
                CHECK(ok);
            }
        }
    }
    CHECK(VirtualFree(base, 0, MEM_RELEASE));
}
#endif

static void syntax(void)
{
    const char *good[] = {
        "true", "false", "null", "0", "-0", "-9.125E+03", "1e-12", "1.7976931348623157e308",
        "\"\"", "\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"", "\"\\\\u0000\"", "\"\\u0001\\uffff\"",
        "\"\\ud800\\udc00\\uDBFF\\uDFFF\"", "\"\xc2\x80\xdf\xbf\xe0\xa0\x80\xed\x9f\xbf\"",
        "\"\xf0\x90\x80\x80\xf4\x8f\xbf\xbf\"", " \t\r\n{ \"a\" : [0, {}, []], \"A\":true } \n",
        "[{\"x\":0},{\"x\":1}]", "{\"a\":{\"a\":1},\"\":2}", "\"[{{}]\"",
    };
    const char *bad[] = {
        "", " \r\t", "\f{}", "{}\v", "\xef\xbb\xbf{}", "nulltrue", "0 0", "{}[]", "[]\na",
        "{", "}", "[}", "[]]", "[:]", "[,]", "[null,]", "{\"a\":1,}", "{\"a\"1}", "{a:1}",
        "{\"a\":}", "{\"x\":01}", "[1 2]", "[1,,2]", "tru", "TRUE", "//x\n{}", "NaN",
        "inf", "-Infinity", "0x20", "01", "-01", "+1", "-", ".2", "-.1", "1.", "1.e1",
        "1e", "1e+", "1E--1", "1e309", "-1e9999", "[{\"n\":1.8e308}]",
        "\"", "\"\\", "\"\\x01\"", "\"\\u0000\"", "{\"\\u0000\":0}", "\"\\u000g\"",
        "\"\\ud800\"", "\"\\udfff\"", "\"\\uD800\\uD800\"", "\"\\ud800\\u0000\"",
        "\"\\ud800x\"", "\"\\u12\"", "\"\x80\"", "\"\xc0\x80\"", "\"\xc1\xbf\"",
        "\"\xc2\"", "\"\xe0\x9f\xbf\"", "\"\xed\xa0\x80\"", "\"\xf0\x8f\xbf\xbf\"",
        "\"\xf4\x90\x80\x80\"", "\"\xf5\x80\x80\x80\"", "\"\xff\"", "\"\xe1\x80\"",
        "\"\xf1\x80\x80\"", "{\"a\x80\":1}", "{\"a\":0,\"a\":1}", "{\"\":1,\"\":2}",
        "[{\"x\":{\"a\":0,\"\\u0061\":1}}]", "{\"/\":0,\"\\/\":1}",
        "{\"\xf0\x9f\x98\x80\":0,\"\\ud83d\\ude00\":1}",
    };
    for (size_t i = 0; i < sizeof(good) / sizeof(*good); ++i) {
        CHECK(accepts(good[i], strlen(good[i]), 32768, 16, 1024));
    }
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        CHECK(!accepts(bad[i], strlen(bad[i]), 32768, 16, 1024));
    }
    for (char i = 0; i < 32; ++i) {
        char raw[] = {'"', i, '"'};
        CHECK(!accepts(raw, sizeof(raw), 3, 0, 1));
    }
    CHECK(!ACCEPT("{}\0"));
    CHECK(!ACCEPT("\"\\\0\""));
    CHECK(!ACCEPT("0\0true"));
    const char wire[] = "{\"type\":\"response.audio.delta\",\"delta\":\"YWJj\"}next";
    cJSON *root = s31_json_parse(wire, sizeof(wire) - 5, 1024, 1, 3);
    CHECK(root && cJSON_IsObject(root));
    CHECK(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "delta")), "YWJj"));
    cJSON_Delete(root);
    CHECK(!ACCEPT(wire));
}

static void uint_mode(void)
{
    const char good[] = "{\"v\":[0,4294967295,9999999999,true,false,null,\"-1.2e3\"]}";
    bool duplicate = true;
    cJSON *root = s31_json_parse_uint(good, strlen(good), sizeof(good), 2, 9, &duplicate);
    CHECK(root && !duplicate);
    cJSON *values = cJSON_GetObjectItemCaseSensitive(root, "v");
    CHECK(cJSON_GetNumberValue(cJSON_GetArrayItem(values, 2)) == 9999999999.0);
    cJSON_Delete(root);
    const char *bad[] = {
        "-0", "-1", "+1", "01", "0.0", "1e0", "1E+1", "10000000000", "[0,1.1]",
        "{\"x\":{\"v\":-2}}", "{\"x\":1,\"x\":2}tail", "null null",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        duplicate = true;
        CHECK(!s31_json_parse_uint(bad[i], strlen(bad[i]), 1024, 16, 128, &duplicate));
        CHECK(!duplicate);
    }
    duplicate = true;
    CHECK(!s31_json_parse_uint(NULL, 0, 0, 0, 0, &duplicate) && !duplicate);
    const char repeated[] = "[{\"x\":true,\"\\u0078\":null}]";
    CHECK(!s31_json_parse_uint(repeated, strlen(repeated), 1024, 16, 128, &duplicate));
    CHECK(duplicate);
    CHECK(!s31_json_parse_uint(repeated, strlen(repeated), 1024, 16, 128, NULL));
    CHECK(!s31_json_parse_uint(repeated, strlen(repeated), 1024, 16, 3, &duplicate));
    CHECK(!duplicate);
    root = s31_json_parse_uint("0", 1, 1, 0, 1, NULL);
    CHECK(root);
    cJSON_Delete(root);
}

static size_t attempts, live, fail_at;
static void *tracked_alloc(size_t size)
{
    if (++attempts == fail_at) {
        return NULL;
    }
    void *p = malloc(size);
    live += p != NULL;
    return p;
}

static void tracked_free(void *p)
{
    live -= p != NULL;
    free(p);
}

static void limits(void)
{
    cJSON_Hooks hooks = {tracked_alloc, tracked_free};
    cJSON_InitHooks(&hooks);
    CHECK(!accepts(NULL, 1, 1, 1, 1));
    CHECK(!accepts("0", SIZE_MAX, SIZE_MAX, 1, 1));
    CHECK(!accepts("0", 1, 0, 1, 1));
    CHECK(!accepts("0", 1, 1, 1, 0));
    CHECK(!accepts("{}", 2, 2, 0, 1));
    const char nested[] = "{\"k\":[0,{},[]]}";
    CHECK(!accepts(nested, strlen(nested), 100, 2, 5));
    CHECK(!accepts(nested, strlen(nested), 100, 3, 4));
    char deep[34];
    memset(deep, '[', 17);
    memset(deep + 17, ']', 17);
    CHECK(!accepts(deep, 34, 34, UINT_MAX, UINT_MAX));
    CHECK(attempts == 0);
    CHECK(accepts(deep + 1, 32, 32, 16, 16));
    CHECK(accepts("0", 1, 1, 0, 1));
    CHECK(accepts(nested, strlen(nested), strlen(nested), 3, 5));

    char profile[32768];
    memset(profile, 'a', sizeof(profile));
    profile[0] = profile[sizeof(profile) - 1] = '"';
    CHECK(accepts(profile, sizeof(profile), sizeof(profile), 0, 1));
    CHECK(!accepts(profile, sizeof(profile), sizeof(profile) - 1, 0, 1));
    size_t n = 0;
    profile[n++] = '{';
    for (unsigned i = 0; i < 1024; ++i) {
        n += (size_t)snprintf(profile + n, sizeof(profile) - n, "\"k%u\":0,", i);
    }
    profile[n - 1] = '}';
    attempts = 0;
    CHECK(!accepts(profile, n, sizeof(profile), 1, 1024));
    CHECK(attempts == 0);
    CHECK(accepts(profile, n, sizeof(profile), 1, 1025));
    profile[n - 1] = ',';
    memcpy(profile + n, "\"k0\":1}", 7);
    CHECK(!accepts(profile, n + 7, sizeof(profile), 1, 1026));
    bool duplicate = false;
    CHECK(!s31_json_parse_uint(profile, n + 7, sizeof(profile), 1, 1026, &duplicate));
    CHECK(duplicate);
    CHECK(live == 0);

    const char wide[] = "{\"a\":[],\"b\":{},\"c\":\"s\",\"d\":true,\"e\":0,\"f\":0,\"g\":0,"
                        "\"h\":0,\"i\":0,\"j\":0,\"k\":0,\"l\":0,\"m\":0,\"n\":0,\"o\":0,"
                        "\"p\":0,\"q\":0}";
    attempts = 0;
    CHECK(ACCEPT(wide));
    size_t total = attempts;
    for (fail_at = 1; fail_at <= total; ++fail_at) {
        attempts = 0;
        duplicate = true;
        CHECK(!s31_json_parse_uint(wide, strlen(wide), sizeof(wide), 16, 128, &duplicate));
        CHECK(!duplicate);
        CHECK(live == 0);
    }
    fail_at = 0;
    CHECK(!ACCEPT("{\"a\":0,\"a\":1}"));
    CHECK(!ACCEPT("1e999"));
    CHECK(live == 0);
    cJSON_InitHooks(NULL);
}

static atomic_uint active, ready;
static atomic_bool overlap, start;

// Only small objects in this test. Their allocations all belong to the
// parser, so overlapping hook invocations would expose a missing lock.
static void *probe(size_t size)
{
    if (atomic_fetch_add(&active, 1)) {
        atomic_store(&overlap, true);
    }
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
    atomic_fetch_sub(&active, 1);
    return malloc(size);
}

static void *worker(void *arg)
{
    atomic_fetch_add(&ready, 1);
    while (!atomic_load(&start)) {
    }
    for (unsigned i = 0; i < 500; ++i) {
        bool duplicate;
        const char repeated[] = "{\"x\":1,\"x\":0}";
        if (!ACCEPT("{\"a\":[true,null,1.5]}") ||
            s31_json_parse_uint(repeated, strlen(repeated), 32, 1, 3, &duplicate) ||
            !duplicate || ACCEPT("1e309")) {
            return arg;
        }
    }
    return NULL;
}

static void concurrency(void)
{
    pthread_t threads[4];
    cJSON_Hooks hooks = {probe, free};
    cJSON_InitHooks(&hooks);
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(!pthread_create(&threads[i], NULL, worker, &threads[i]));
    }
    while (atomic_load(&ready) != 4) {
    }
    atomic_store(&start, true);
    for (unsigned i = 0; i < 4; ++i) {
        void *result;
        CHECK(!pthread_join(threads[i], &result));
        CHECK(!result);
    }
    CHECK(!atomic_load(&overlap));
    cJSON_InitHooks(NULL);
}

int main(void)
{
#ifdef _WIN32
    guard_page();
#endif
    syntax();
    uint_mode();
    limits();
    concurrency();
    printf("json: %u/%u checks PASS\n", checks, checks);
    return 0;
}

// SPDX-License-Identifier: Apache-2.0
#include "skill_manifest.h"
#include "s31_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks, fixture_line;
#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { \
        fprintf(stderr, "manifest:%d case:%u failed: %s\n", __LINE__, fixture_line, #expr); \
        exit(1); \
    } \
} while (0)

static void factory_call(const skill_manifest_t *m)
{
    static const struct {
        const char *name, *valid, *invalid;
        uint8_t present;
        int32_t values[4];
    } calls[] = {
        {"device_status", "{}", "{\"x\":1}", 0, {0}},
        {"duration", "{\"seconds\":0}", "{\"seconds\":-1}", 1, {0}},
        {"local_time", "{}", "[]", 0, {0}},
        {"light_scene", "{\"scene\":\"night\"}", "{\"scene\":\"focus\",\"brightness\":101}", 1, {3}},
        {"percentage", "{\"percent\":100,\"mode\":\"discount\",\"amount\":10000000}",
         "{\"amount\":1,\"percent\":101,\"mode\":\"portion\"}", 7, {10000000, 100, 1}},
        {"unit_convert", "{\"mode\":\"mi_to_km\",\"value\":-100000}",
         "{\"mode\":\"c_to_f\",\"value\":-100001}", 3, {-100000, 3}}
    };
    for (size_t i = 0; i < sizeof(calls) / sizeof(*calls); ++i) {
        if (strcmp(calls[i].name, m->name)) continue;
        uint8_t bits;
        int32_t values[4];
        CHECK(skill_manifest_args(m, calls[i].valid, strlen(calls[i].valid), &bits, values));
        CHECK(bits == calls[i].present && !memcmp(values, calls[i].values, sizeof(values)));
        CHECK(skill_manifest_validate_args(m, bits, values));
        CHECK(!skill_manifest_args(m, calls[i].invalid, strlen(calls[i].invalid), &bits, values));
        return;
    }
    CHECK(false);
}

static void check_span(const char *stem, const char *raw, size_t len, bool trusted,
                       const char *expected, unsigned line)
{
    fixture_line = line;
    skill_manifest_t m;
    char buf[2048];
    CHECK(skill_manifest_parse(stem, raw, len, trusted, &m) == (expected != NULL));
    if (!expected) {
        CHECK(!m.name[0] && !m.allow_light && !m.count && !m.lib_count);
        CHECK(!skill_manifest_tool_json(&m, buf, sizeof(buf)));
        return;
    }
    CHECK(!strcmp(stem, m.name));
    CHECK(m.allow_light == !strcmp(stem, "light_scene"));
    skill_manifest_t copy = m;
    memset(&m, 0xa5, sizeof(m));
    if (trusted) factory_call(&copy);
    size_t n = strlen(expected);
    CHECK(n + 2 <= sizeof(buf));
    CHECK(skill_manifest_tool_json(&copy, NULL, 0) == n);
    memset(buf, '!', sizeof(buf));
    CHECK(!skill_manifest_tool_json(&copy, buf, n));
    CHECK(!buf[0] && buf[n] == '!');
    CHECK(skill_manifest_tool_json(&copy, buf, n + 1) == n);
    CHECK(!strcmp(buf, expected) && buf[n + 1] == '!');
}

#define check_manifest(stem, raw, trusted, expected, line) \
    check_span(stem, raw, sizeof(raw) - 1, trusted, expected, line)

static void calls(const skill_manifest_t *m)
{
    uint8_t bits;
    int32_t v[4];
    const char good[] = "{\"extra\":false,\"color\":\"blue\",\"n\":-2147483648,\"flag\":true}";
    CHECK(skill_manifest_args(m, good, sizeof(good) - 1, &bits, v));
    CHECK(bits == 15 && v[0] == INT32_MIN && v[1] == 1 && v[2] == 1 && !v[3]);
    CHECK(skill_manifest_validate_args(m, bits, v));
    CHECK(!skill_manifest_validate_args(m, bits | 16, v));
    CHECK(!skill_manifest_validate_args(m, bits & ~1, v));
    v[1] = 2;
    CHECK(!skill_manifest_validate_args(m, bits, v));
    v[1] = 0;
    v[2] = -1;
    CHECK(!skill_manifest_validate_args(m, bits, v));
    v[2] = 2;
    CHECK(!skill_manifest_validate_args(m, bits, v));
    const char optional[] = "{\"n\":2147483647,\"color\":\"r\\u0065d\"}";
    CHECK(skill_manifest_args(m, optional, sizeof(optional) - 1, &bits, v));
    CHECK(bits == 5 && v[0] == INT32_MAX && !v[1] && !v[2] && !v[3]);
    CHECK(!skill_manifest_validate_args(m, 1, v));
    v[3] = 1;
    CHECK(!skill_manifest_validate_args(m, bits, v));
    const char *bad[] = {
        "{}", "[]", "null", "{\"n\":0}", "{\"color\":\"red\"}", "{\"n\":0,\"color\":0}",
        "{\"n\":0,\"color\":\"RED\"}", "{\"n\":0,\"color\":\"red\\u0000\"}",
        "{\"n\":0,\"color\":\"red\",\"flag\":1}", "{\"n\":0,\"color\":\"red\",\"x\":1}",
        "{\"n\":0,\"color\":\"red\",\"\\u006e\":1}", "{\"n\":0,\"color\":\"red\"}{}",
        "{\"n\":0,\"color\":\"red\",\"extra\":null}", "{\"n\":0,\"color\":\"red\",\"N\":0}"
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        CHECK(!skill_manifest_args(m, bad[i], strlen(bad[i]), &bits, v));
        CHECK(!bits && !v[0] && !v[1] && !v[2] && !v[3]);
    }
    const char *numbers[] = {"true", "null", "\"1\"", "{}", "[]", "00", "1.0", "1e0", "1E-400",
                             "2147483647.000000000001", "-2147483649", "2147483648", "99999999999999"};
    for (size_t i = 0; i < sizeof(numbers) / sizeof(*numbers); ++i) {
        char buf[100];
        int n = snprintf(buf, sizeof(buf), "{\"n\":%s,\"color\":\"blue\"}", numbers[i]);
        CHECK(!skill_manifest_args(m, buf, (size_t)n, &bits, v));
    }
    CHECK(!skill_manifest_args(m, good, sizeof(good), &bits, v));
    CHECK(!skill_manifest_args(m, good, SIZE_MAX, &bits, v));
    CHECK(!skill_manifest_args(NULL, good, sizeof(good) - 1, &bits, v));
    CHECK(!skill_manifest_args(m, NULL, 1, &bits, v));
}

static size_t allocations, fail_at, live;

static void *allocate(size_t size)
{
    if (++allocations == fail_at) return NULL;
    void *p = malloc(size);
    if (p) ++live;
    return p;
}

static void release(void *p)
{
    if (p) --live;
    free(p);
}

int main(void)
{
#include "cases.inc"
    fixture_line = 0;
    skill_manifest_t m;
    CHECK(skill_manifest_parse("demo", demo, sizeof(demo) - 1, false, &m));
    CHECK(m.lib_count == 3 && !strcmp(m.libs[0], "math") && !strcmp(m.libs[1], "time") &&
          !strcmp(m.libs[2], "one"));
    CHECK(m.count == 4 && !strcmp(skill_manifest_enum(&m, 2, 1), "blue"));
    CHECK(!skill_manifest_enum(&m, 2, 2) && !skill_manifest_enum(&m, 4, 0));
    calls(&m);
    CHECK(!skill_manifest_parse(NULL, demo, sizeof(demo) - 1, false, &m));
    CHECK(!skill_manifest_parse("demo", NULL, 0, false, &m));
    CHECK(!skill_manifest_parse("demo", demo, sizeof(demo) - 1, false, NULL));

    cJSON_Hooks hooks = {allocate, release};
    cJSON_InitHooks(&hooks);
    CHECK(skill_manifest_parse("demo", demo, sizeof(demo) - 1, false, &m));
    CHECK(!live && allocations);
    size_t total = allocations;
    for (fail_at = 1; fail_at <= total; ++fail_at) {
        allocations = 0;
        CHECK(!skill_manifest_parse("demo", demo, sizeof(demo) - 1, false, &m));
        CHECK(!live && !m.name[0]);
    }
    cJSON_InitHooks(NULL);
    printf("6 factory manifests, sizeof=%zu\n", sizeof(m));
    printf("manifest: %u/%u checks PASS\n", checks, checks);
    return 0;
}

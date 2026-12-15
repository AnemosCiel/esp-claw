/* SPDX-License-Identifier: Apache-2.0 */
// Compile the production app_config.c against a strict two-namespace store.
// Unexpected agent keys, cross-namespace writes and erases must fail this suite.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_config.h"
#include "esp_check.h"
#include "settings_store.h"

static unsigned checks;
#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d (%s)\n", __FILE__, __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

enum { VERSION, STA, STA_PASSWORD, AP, AP_PASSWORD, BEHAVIOR, FIELD_COUNT };
static const char *const keys[] = {
    "cfg_ver", "wifi_ssid", "wifi_password", "ap_ssid", "ap_password", "ap_behavior",
};

typedef struct {
    char field[FIELD_COUNT][321];
    bool present[FIELD_COUNT];
    unsigned writes;
    esp_err_t schema_error;
} store_t;

static store_t legacy, realtime, *active;
static const char *fail_write;
static esp_err_t commit_error;

size_t host_strlcpy(char *dest, const char *src, size_t limit)
{
    size_t n = strlen(src);
    if (limit) {
        size_t copy = n < limit ? n : limit - 1;
        memcpy(dest, src, copy);
        dest[copy] = 0;
    }
    return n;
}

static unsigned field_index(const char *key)
{
    for (unsigned i = 0; i < FIELD_COUNT; ++i) {
        if (!strcmp(keys[i], key)) return i;
    }
    CHECK(0);
    return 0;
}

esp_err_t settings_store_init(const settings_store_config_t *config)
{
    CHECK(!strcmp(config->namespace_name, "app") || !strcmp(config->namespace_name, "rt_wifi"));
    active = !strcmp(config->namespace_name, "app") ? &legacy : &realtime;
    return ESP_OK;
}

esp_err_t settings_store_get_string(const char *key, char *out, size_t limit, const char *fallback)
{
    unsigned i = field_index(key);
    if (i == VERSION && active->schema_error) return active->schema_error;
    const char *src = active->present[i] ? active->field[i] : fallback;
    if (strlen(src) >= limit) return ESP_ERR_NVS_INVALID_LENGTH;
    strcpy(out, src);
    return ESP_OK;
}

static void put(store_t *store, unsigned field, const char *value)
{
    CHECK(strlen(value) < sizeof(store->field[field]));
    strcpy(store->field[field], value);
    store->present[field] = true;
}

esp_err_t settings_store_set_string(const char *key, const char *value)
{
    if (fail_write && !strcmp(fail_write, key)) return ESP_FAIL;
    put(active, field_index(key), value);
    ++active->writes;
    return ESP_OK;
}

esp_err_t settings_store_commit(void)
{
    return commit_error;
}

static void reset(void)
{
    legacy = (store_t){0};
    realtime = (store_t){0};
    fail_write = NULL;
    commit_error = ESP_OK;
}

static void seed(const char *version)
{
    reset();
    put(&legacy, VERSION, version);
    put(&legacy, STA, "station");
    put(&legacy, STA_PASSWORD, "station-test");
    put(&legacy, AP, "private-ap");
    put(&legacy, AP_PASSWORD, "private-test");
    put(&legacy, BEHAVIOR, "close_on_sta");
}

static void test_standard(void)
{
    app_config_t c, loaded;
    reset();
    CHECK(app_config_init() == ESP_OK && legacy.writes == 1);
    CHECK(!strcmp(legacy.field[VERSION], "1"));
    CHECK(app_config_load(&c) == ESP_OK);
    CHECK(!c.wifi_ssid[0] && !c.wifi_password[0] && !c.ap_ssid[0] && !c.ap_password[0]);
    CHECK(!strcmp(c.ap_behavior, "keep"));
    CHECK(app_config_init() == ESP_OK && legacy.writes == 1);
    seed("1");
    CHECK(app_config_init() == ESP_OK && !legacy.writes);
    CHECK(app_config_load(&c) == ESP_OK);
    CHECK(!strcmp(c.wifi_ssid, "station") && !strcmp(c.wifi_password, "station-test"));
    CHECK(!strcmp(c.ap_ssid, "private-ap") && !strcmp(c.ap_password, "private-test"));
    CHECK(!strcmp(c.ap_behavior, "close_on_sta"));
    strcpy(c.wifi_ssid, "updated");
    CHECK(app_config_save(&c) == ESP_OK && legacy.writes == 5 && !realtime.writes);
    CHECK(app_config_init() == ESP_OK && app_config_load(&loaded) == ESP_OK);
    CHECK(!memcmp(&loaded, &c, sizeof(c)));
    fail_write = "wifi_password";
    CHECK(app_config_save(&c) == ESP_FAIL);
    fail_write = NULL;
    commit_error = ESP_FAIL;
    CHECK(app_config_save(&c) == ESP_FAIL);
    CHECK(app_config_load(NULL) == ESP_ERR_INVALID_ARG);
    CHECK(app_config_save(NULL) == ESP_ERR_INVALID_ARG);
}

static void test_isolation(const char *version, esp_err_t error)
{
    app_config_t c;
    seed(version);
    legacy.schema_error = error;
    store_t original = legacy;
    CHECK(app_config_init() == ESP_OK && active == &realtime);
    CHECK(app_config_load(&c) == ESP_OK);
    CHECK(!c.wifi_ssid[0] && !c.wifi_password[0]);
    CHECK(!strcmp(c.ap_ssid, "private-ap") && !strcmp(c.ap_password, "private-test"));
    CHECK(!strcmp(c.ap_behavior, "keep"));
    strcpy(c.wifi_ssid, "rt-only");
    CHECK(app_config_save(&c) == ESP_OK);
    unsigned previous = realtime.writes;
    CHECK(app_config_init() == ESP_OK && realtime.writes == previous);
    CHECK(app_config_load(&c) == ESP_OK && !strcmp(c.wifi_ssid, "rt-only"));
    CHECK(!memcmp(&original, &legacy, sizeof(original)));
    put(&realtime, AP_PASSWORD, "");
    CHECK(app_config_init() == ESP_ERR_INVALID_STATE);
}

static void test_errors(void)
{
    seed("2");
    fail_write = "ap_ssid";
    CHECK(app_config_init() == ESP_FAIL && !realtime.present[VERSION]);
    fail_write = NULL;
    CHECK(app_config_init() == ESP_OK && !legacy.writes);
    put(&realtime, VERSION, "99");
    CHECK(app_config_init() == ESP_ERR_INVALID_VERSION);
    seed("2");
    put(&legacy, AP_PASSWORD, "");
    CHECK(app_config_init() == ESP_ERR_INVALID_STATE && !realtime.writes);
    put(&legacy, AP_PASSWORD, "short");
    CHECK(app_config_init() == ESP_ERR_INVALID_STATE && !realtime.writes);
    legacy.schema_error = ESP_FAIL;
    CHECK(app_config_init() == ESP_FAIL && !legacy.writes && !realtime.writes);
    reset();
    fail_write = "cfg_ver";
    CHECK(app_config_init() == ESP_FAIL && !realtime.writes);
}

_Static_assert(sizeof(app_config_t) == 213, "unexpected realtime configuration size");

static void test_stored_limits(void)
{
    const struct {
        unsigned field;
        size_t limit;
        size_t offset;
        size_t capacity;
    } cases[] = {
#define FIELD_LIMIT(field, member, limit) \
        {field, limit, offsetof(app_config_t, member), sizeof(((app_config_t *)0)->member)}
        FIELD_LIMIT(STA, wifi_ssid, 31),
        FIELD_LIMIT(STA_PASSWORD, wifi_password, 63),
        FIELD_LIMIT(AP, ap_ssid, 32),
        FIELD_LIMIT(AP_PASSWORD, ap_password, 63),
#undef FIELD_LIMIT
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        CHECK(cases[i].capacity == cases[i].limit + 2);
        for (size_t extra = 0; extra <= 2; ++extra) {
            seed("1");
            char value[66] = {0};
            memset(value, 'x', cases[i].limit + extra);
            put(&legacy, cases[i].field, value);
            store_t original = legacy;
            CHECK(app_config_init() == ESP_OK);
            app_config_t c;
            esp_err_t result = app_config_load(&c);
            if (extra == 2) {
                // With no room for the NUL, NVS must report a read error.
                CHECK(result == ESP_ERR_NVS_INVALID_LENGTH);
            } else {
                CHECK(result == ESP_OK);
                CHECK(!strcmp((const char *)&c + cases[i].offset, value));
                CHECK(app_config_validate_wifi(&c, NULL) == (extra ? ESP_ERR_INVALID_ARG : ESP_OK));
            }
            CHECK(!memcmp(&original, &legacy, sizeof(original)) && !realtime.writes);
        }
    }
}

static void test_limits(void)
{
    app_config_t c;
    app_config_load_defaults(&c);
    const char *reason = NULL;
    CHECK(app_config_validate_wifi(NULL, &reason) == ESP_ERR_INVALID_ARG && reason);
    memset(c.wifi_ssid, 's', 31);
    memset(c.ap_ssid, 'a', 32);
    memset(c.wifi_password, 'x', 63);
    memset(c.ap_password, 'y', 8);
    CHECK(app_config_validate_wifi(&c, &reason) == ESP_OK && !reason);
    c.wifi_ssid[31] = 's';
    CHECK(app_config_validate_wifi(&c, NULL) == ESP_ERR_INVALID_ARG);
    c.wifi_ssid[31] = 0;
    c.ap_ssid[32] = 'a';
    CHECK(app_config_validate_wifi(&c, NULL) == ESP_ERR_INVALID_ARG);
    c.ap_ssid[32] = 0;
    c.wifi_password[63] = 'x';
    CHECK(app_config_validate_wifi(&c, NULL) == ESP_ERR_INVALID_ARG);
    c.wifi_password[63] = 0;
    c.ap_password[7] = 0;
    CHECK(app_config_validate_wifi(&c, NULL) == ESP_ERR_INVALID_ARG);
    c.ap_password[0] = 0;
    strcpy(c.ap_behavior, "invalid");
    CHECK(app_config_validate_wifi(&c, NULL) == ESP_ERR_INVALID_ARG);
}

int main(void)
{
    test_standard();
    test_isolation("2", ESP_OK);
    test_isolation("too-long-to-fit", ESP_OK);
    test_isolation("1", ESP_ERR_NVS_TYPE_MISMATCH);
    test_errors();
    test_stored_limits();
    test_limits();
    printf("app_config: %u/%u checks PASS\n", checks, checks);
    return 0;
}

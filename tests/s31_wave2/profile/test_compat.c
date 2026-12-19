/* SPDX-License-Identifier: Apache-2.0 */
/* Build with -DCONFIG_QWEN_REALTIME_ONLY=0, this directory and the Qwen
 * config include path, qr_profile.c and qr_profile_nvs.c only. */
#include "qr_profile.h"
#include "nvs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(!QR_PROFILE_DATA && sizeof(qr_profile_t) == 2356 &&
               sizeof(((qr_profile_t *)0)->revision) == 4 &&
               QR_MEMORY_COUNT == 4 && QR_MEMORY_BYTES == 96, "Full firmware ABI");

static unsigned checks, commits;
static unsigned char record[2364];
#define CHECK(e) do { ++checks; if (!(e)) { fprintf(stderr, "FAIL line %d\n", __LINE__); exit(1); } } while (0)

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out)
{
    CHECK(!strcmp(name, "qwen_profile"));
    if (!commits && mode == NVS_READONLY) return ESP_ERR_NVS_NOT_FOUND;
    *out = mode == NVS_READONLY ? 1 : 2;
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *dst, size_t *size)
{
    CHECK(h == 1 && !strcmp(key, "profiles") && *size == sizeof(record));
    memcpy(dst, record, *size);
    return ESP_OK;
}

esp_err_t nvs_get_used_entry_count(nvs_handle_t h, size_t *used)
{
    CHECK(h == 1);
    *used = 0;
    return ESP_OK;
}

esp_err_t nvs_get_stats(const char *partition, nvs_stats_t *stats)
{
    CHECK(!partition);
    stats->available_entries = 206;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *src, size_t size)
{
    CHECK(h == 2 && !strcmp(key, "profiles") && size == sizeof(record));
    memcpy(record, src, size);
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    CHECK(h == 2);
    ++commits;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h)
{
    CHECK(h == 1 || h == 2);
}

int main(void)
{
    qr_profile_t p, stale;
    CHECK(qr_profile_load(&p) == QR_PROFILE_OK && p.active == 1 && !p.revision);
    stale = p;
    p.active = 3;
    memset(p.people[2].memories[3], 'x', 96);
    strcpy(p.styles[2], "style");
    CHECK(qr_profile_save(&p) == QR_PROFILE_OK && p.revision == 1 && commits == 1);
    CHECK(!memcmp(record, "QRP1", 4) && record[4] == 1 && record[8] == 3);
    CHECK(!strcmp((char *)record + 2068 + 2 * 97, "style"));
    CHECK(qr_profile_save(&stale) == QR_PROFILE_CONFLICT && commits == 1);
    CHECK(qr_profile_load(&p) == QR_PROFILE_OK && strlen(p.people[2].memories[3]) == 96);
    CHECK(!qr_profile_apply(&p, "请忘记第五条记忆"));
    CHECK(qr_profile_apply(&p, "请忘记第四条记忆"));
    qr_profile_session_active(true);
    CHECK(qr_profile_save_when_idle(&p) == QR_PROFILE_BUSY && commits == 1);
    qr_profile_session_active(false);
    CHECK(qr_profile_save_when_idle(&p) == QR_PROFILE_OK && commits == 2);
    record[8] ^= 1;
    CHECK(qr_profile_load(&p) == QR_PROFILE_INVALID && !p.active && !p.revision);
    printf("profile_compat: %u/%u checks PASS\n", checks, checks);
    return 0;
}

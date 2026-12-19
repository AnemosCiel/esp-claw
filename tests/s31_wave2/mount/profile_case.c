// SPDX-License-Identifier: Apache-2.0
// The only mocked profile dependency is the read-only legacy NVS namespace.
#include "nvs.h"
#include "qr_profile.h"
#include "store_priv.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Freeze the old ESP ABI separately from the byte decoder in qr_profile_nvs.c.
typedef struct {
    char magic[4];
    uint32_t revision;
    uint8_t active;
    char soul[241];
    struct {
        char relation[121], care[97], memories[4][97];
    } people[3];
    char styles[3][97];
    uint32_t crc;
} qrp1_t;

_Static_assert(sizeof(qrp1_t) == 2364 && offsetof(qrp1_t, crc) == 2360, "QRP1 layout");
_Static_assert(QR_PROFILE_DATA && QR_MEMORY_COUNT == 10, "dedicated S31 profile required");

static qrp1_t old = {
    .magic = {'Q', 'R', 'P', '1'}, .revision = UINT32_MAX, .active = 3, .soul = "共同底色",
    .people = {
        {"朋友", "安静", {"茶", "音乐", "旅行", "电影"}},
        {"同学", "耐心", {"花", "钢琴", "猫", "游泳"}},
        {"家人", "倾听", {"书", "健康", "散步", "园艺"}},
    },
    .styles = {"直接", "活泼", "轻柔"},
};

// Every fresh process starts with NVS forbidden. Even the importing boot
// may open and read exactly once, during its first migrate call only.
static enum { FORBIDDEN, ALLOWED, OPENED, READ_BLOB, CLOSED } access_state;

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out)
{
    assert(access_state == ALLOWED && mode == NVS_READONLY && !strcmp(name, "qwen_profile"));
    *out = 1;
    access_state = OPENED;
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *dst, size_t *size)
{
    assert(access_state == OPENED && h == 1 && !strcmp(key, "profiles"));
    assert(dst && *size >= sizeof(old));
    memcpy(dst, &old, sizeof(old));
    *size = sizeof(old);
    access_state = READ_BLOB;
    return ESP_OK;
}

esp_err_t nvs_get_used_entry_count(nvs_handle_t h, size_t *used)
{
    (void)h;
    (void)used;
    abort(); // Only valid on a missing NVS key.
}

void nvs_close(nvs_handle_t h)
{
    assert(access_state == READ_BLOB && h == 1);
    access_state = CLOSED;
}

void txn_profile_migrate(void)
{
    assert(access_state == FORBIDDEN);
    old.crc = ds_crc32(&old, offsetof(qrp1_t, crc));
    access_state = ALLOWED;
    assert(qr_profile_migrate() == QR_PROFILE_OK && !strcmp(qr_profile_diag(), "ok"));
    assert(access_state == CLOSED);
}

void txn_profile_verify(void)
{
    qr_profile_t p;
    assert(qr_profile_migrate() == QR_PROFILE_OK && !strcmp(qr_profile_diag(), "ok"));
    assert(qr_profile_load(&p) == QR_PROFILE_OK && qr_profile_valid(&p));
    assert(p.revision == old.revision && p.active == old.active && !strcmp(p.soul, old.soul));
    for (unsigned i = 0; i < 3; ++i) {
        assert(!strcmp(p.styles[i], old.styles[i]));
        assert(!strcmp(p.people[i].relation, old.people[i].relation));
        assert(!strcmp(p.people[i].care, old.people[i].care));
        for (unsigned j = 0; j < QR_MEMORY_COUNT; ++j) {
            assert(!strcmp(p.people[i].memories[j], j < 4 ? old.people[i].memories[j] : ""));
        }
    }

    // Output only for cross-process byte comparisons in run.py.
    char raw[DATA_FILE_MAX];
    size_t len;
    assert(data_read("profile/people.json", raw, sizeof(raw), &len) == DATA_OK && len);
    FILE *out = fopen("people.json", "wb");
    assert(out && fwrite(raw, 1, len, out) == len && fclose(out) == 0);
}

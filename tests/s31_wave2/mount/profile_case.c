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
static unsigned nvs_reads;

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
    ++nvs_reads;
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
    assert(access_state == CLOSED && nvs_reads == 1);
}

static void dump_profile(const char *name)
{
    // Output only for cross-process byte comparisons in run.py.
    char raw[DATA_FILE_MAX];
    size_t len;
    assert(data_read("profile/people.json", raw, sizeof(raw), &len) == DATA_OK && len);
    FILE *out = fopen(name, "wb");
    assert(out && fwrite(raw, 1, len, out) == len && fclose(out) == 0);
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

    dump_profile("people.json");
}

static const qr_profile_t replacement = {
    .active = 2, .soul = "全新档案",
    .styles = {[1] = "简明"},
    .people = {[1] = {.relation = "搭档", .care = "鼓励", .memories = {[9] = "骑行"}}},
};

void txn_profile_recreate(void)
{
    qr_profile_t edited = replacement;
    qr_profile_result_t rc = qr_profile_save_when_idle(&edited);
    if (rc != QR_PROFILE_OK) {
        fprintf(stderr, "profile_recreate: qr_profile_save_when_idle returned %s (%d), diag=%s\n",
                rc == QR_PROFILE_CONFLICT ? "QR_PROFILE_CONFLICT" : "error", rc, qr_profile_diag());
        exit(1);
    }
    assert(edited.revision == 1);
}

unsigned txn_profile_check(bool deleted)
{
    qr_profile_t p;
    const qr_profile_t guest = {0};
    const qr_profile_t *expected = deleted ? &guest : &replacement;
    assert(qr_profile_migrate() == QR_PROFILE_OK);
    assert(qr_profile_load(&p) == QR_PROFILE_OK && qr_profile_valid(&p));
    assert(p.revision == (deleted ? 0u : 1u) && p.active == expected->active);
    assert(!strcmp(p.soul, expected->soul));
    for (unsigned i = 0; i < QR_STYLE_COUNT; ++i) assert(!strcmp(p.styles[i], expected->styles[i]));
    for (unsigned i = 0; i < QR_PROFILE_COUNT; ++i) {
        assert(!strcmp(p.people[i].relation, expected->people[i].relation));
        assert(!strcmp(p.people[i].care, expected->people[i].care));
        for (unsigned j = 0; j < QR_MEMORY_COUNT; ++j) {
            assert(!strcmp(p.people[i].memories[j], expected->people[i].memories[j]));
        }
    }
    assert(access_state == FORBIDDEN && !nvs_reads);
    if (!deleted) dump_profile("recreated.json");
    return (unsigned)p.revision;
}

unsigned txn_profile_nvs_reads(void)
{
    return nvs_reads;
}

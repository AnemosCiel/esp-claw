// SPDX-License-Identifier: Apache-2.0
#include "store_priv.h"

#include <string.h>

// Little-endian v1. Only the occupied payload is persisted. All disk input
// is checked before it can determine a string length, offset or move size.
typedef struct {
    char key[DATA_KV_KEY_MAX + 1];
    uint8_t reserved;
    uint16_t size;
} entry_t;

typedef struct {
    uint32_t crc;
    char magic[4];
    uint64_t revision;
    uint16_t used;
    uint8_t count, slot;
    char script[DATA_SCRIPT_MAX + 1];
    uint8_t reserved[3];
    entry_t entries[DATA_KV_KEYS];
    uint8_t values[DATA_KV_TOTAL_MAX];
} kv_t;

_Static_assert(sizeof(entry_t) == 36 && offsetof(kv_t, values) == 632,
               "KV layout must match on host and target");

static bool valid_key(const char *key)
{
    if (!key || !*key) return false;
    for (size_t n = 0; key[n]; ++n) {
        char c = key[n];
        if (n >= DATA_KV_KEY_MAX || (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') &&
            !(c >= '0' && c <= '9') && c != '_')) return false;
    }
    return true;
}

bool ds_domain_valid(uint8_t slot, const char *script, const char *key)
{
    if (slot > 3 || !script) return false;
    size_t n = 0;
    while (script[n]) {
        if (n == DATA_SCRIPT_MAX) return false;
        ++n;
    }
    return ds_stem_valid(script, n) && valid_key(key);
}

static void domain_path(const ds_domain_t *domain, char *rel)
{
    static const char digits[] = "0123456789abcdef";
    memcpy(rel, "kv/0_", 5);
    rel[3] += domain->slot;
    char *p = rel + 5;
    for (const char *s = domain->script; *s; ++s) {
        uint8_t byte = (uint8_t)*s;
        *p++ = digits[byte >> 4];
        *p++ = digits[byte & 15];
    }
    strcpy(p, ".bin");
}

static uint32_t checksum(const kv_t *kv, size_t size)
{
    return ds_crc32((const uint8_t *)kv + sizeof(kv->crc), size - sizeof(kv->crc));
}

static bool valid_blob(const kv_t *kv, size_t size, const ds_domain_t *domain)
{
    if (size < offsetof(kv_t, values) || kv->used > DATA_KV_TOTAL_MAX ||
        size != offsetof(kv_t, values) + kv->used || kv->crc != checksum(kv, size) ||
        memcmp(kv->magic, "DKV1", 4) || !kv->revision || kv->slot != domain->slot ||
        !memchr(kv->script, 0, sizeof(kv->script)) || strcmp(kv->script, domain->script) ||
        kv->count > DATA_KV_KEYS) return false;
    size_t used = 0;
    for (size_t i = 0; i < kv->count; ++i) {
        const entry_t *entry = &kv->entries[i];
        if (entry->size > DATA_KV_VALUE_MAX || entry->reserved ||
            !memchr(entry->key, 0, sizeof(entry->key)) || !valid_key(entry->key)) return false;
        for (size_t j = 0; j < i; ++j) {
            if (!strcmp(kv->entries[j].key, entry->key)) return false;
        }
        used += entry->size;
    }
    return used == kv->used;
}

static data_status_t access_kv(kv_t *kv, const ds_domain_t *domain, bool write,
                               void *data, size_t *len, ds_guard_t guard)
{
    char path[DS_NAME_CAP];
    domain_path(domain, path);
    size_t size;
    data_status_t rc = ds_read(path, kv, sizeof(*kv), &size);
    if (rc == DATA_NOT_FOUND && write) {
        memcpy(kv->magic, "DKV1", 4);
        kv->slot = domain->slot;
        strcpy(kv->script, domain->script);
    } else if (rc == DATA_OK) {
        if (!valid_blob(kv, size, domain)) return DATA_IO;
    } else {
        return rc;
    }

    size_t i = 0, offset = 0;
    while (i < kv->count && strcmp(kv->entries[i].key, domain->key)) {
        offset += kv->entries[i++].size;
    }
    bool found = i < kv->count;
    size_t old = found ? kv->entries[i].size : 0;
    uint8_t *value = kv->values + offset;
    if (!write) {
        if (!found) return DATA_NOT_FOUND;
        if (*len < old) return DATA_LIMIT;
        *len = old;
        if (old) memcpy(data, value, old);
        return DATA_OK;
    }
    if (!data && !found) return DATA_OK;
    if (data && found && old == *len && (!old || !memcmp(value, data, old))) return DATA_OK;
    size_t used = kv->used - old + *len;
    if (i >= DATA_KV_KEYS || used > DATA_KV_TOTAL_MAX || kv->revision == UINT64_MAX) return DATA_LIMIT;
    if (!found) {
        ++kv->count;
        strcpy(kv->entries[i].key, domain->key);
    }
    memmove(value + *len, value + old, kv->used - offset - old);
    if (*len) memcpy(value, data, *len);
    if (!data) {
        --kv->count;
        memmove(kv->entries + i, kv->entries + i + 1, (kv->count - i) * sizeof(entry_t));
        memset(&kv->entries[kv->count], 0, sizeof(entry_t));
    } else {
        kv->entries[i].size = (uint16_t)*len;
    }
    kv->used = (uint16_t)used;
    ++kv->revision;
    size = offsetof(kv_t, values) + used;
    kv->crc = checksum(kv, size);
    return ds_update(path, kv, size, kv->revision, false, false, guard);
}

data_status_t ds_kv(const ds_domain_t *domain, bool write, void *data, size_t *len,
                    ds_guard_t guard)
{
    kv_t *kv = ds_alloc(sizeof(*kv));
    if (!kv) return DATA_BUSY;
    data_status_t rc = access_kv(kv, domain, write, data, len, guard);
    ds_free(kv, sizeof(*kv));
    return rc;
}

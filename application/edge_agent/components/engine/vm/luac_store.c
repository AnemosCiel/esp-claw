// SPDX-License-Identifier: Apache-2.0
#include "luac_store.h"

#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"

#define TAG "luac"
enum { SECTOR = 4096, MAGIC = 0x4341554c, FORMAT = 1, PAGES = 1 + LUAC_MAX_BYTES / SECTOR };

// One small chunk per sector, with up to four additional (non-contiguous)
// sectors for a larger chunk. The header is the last write, never a shared
// directory sector. A torn write is just a cache miss on the next boot.
typedef struct {
    uint32_t magic;
    luac_info_t info;
    uint8_t pages[PAGES], format;
    uint16_t reserved;
    uint32_t crc;
} slot_t;
_Static_assert(sizeof(slot_t) == 60 && LUAC_SLOTS >= 48, "luac record layout");

typedef struct {
    slot_t slots[LUAC_SLOTS];
    bool used[LUAC_SLOTS];
} index_t;

static const esp_partition_t *partition;
static index_t *index_ram;
static SemaphoreHandle_t mutex;

static uint32_t crc(const void *bytes, size_t len)
{
    return esp_rom_crc32_le(0, bytes, len);
}

uint32_t luac_source_crc(const char *src, size_t len)
{
    return crc(src, len);
}

static unsigned pages(const slot_t *s)
{
    return (sizeof(*s) + s->info.bc_len + SECTOR - 1) / SECTOR;
}

static slot_t *lookup(skill_kind_t kind, const char *name)
{
    for (unsigned i = 0; i < LUAC_SLOTS; ++i) {
        slot_t *s = &index_ram->slots[i];
        if (s->info.bc_len && s->info.kind == kind && !strcmp(s->info.name, name)) return s;
    }
    return NULL;
}

static bool transfer(const slot_t *s, uint8_t *buf, bool write)
{
    size_t left = s->info.bc_len;
    for (unsigned i = 0; left; ++i) {
        size_t skip = i ? 0 : sizeof(*s);
        size_t n = left < SECTOR - skip ? left : SECTOR - skip;
        size_t base = s->pages[i] * SECTOR;
        if (write) {
            if (esp_partition_erase_range(partition, base, SECTOR) != ESP_OK ||
                esp_partition_write(partition, base + skip, buf, n) != ESP_OK) return false;
        } else if (esp_partition_read(partition, base + skip, buf, n) != ESP_OK) return false;
        buf += n;
        left -= n;
    }
    return true;
}

static bool read_chunk(const slot_t *s, void *buf)
{
    return transfer(s, buf, false) && crc(buf, s->info.bc_len) == s->info.bc_crc32;
}

static bool valid(const slot_t *s, unsigned first)
{
    if (s->magic != MAGIC || s->format != FORMAT || s->pages[0] != first ||
        s->crc != crc(s, offsetof(slot_t, crc)) || !s->info.bc_len ||
        s->info.bc_len > LUAC_MAX_BYTES || s->info.kind > SKILL_LIB ||
        s->info.name[ENGINE_SCRIPT_MAX] || !skill_name_valid(s->info.name)) return false;
    for (unsigned i = 0; i < pages(s); ++i) {
        unsigned p = s->pages[i];
        if (p >= LUAC_SLOTS || index_ram->used[p] || (i && p <= s->pages[i - 1])) return false;
    }
    return true;
}

static void mark(const slot_t *s, bool used)
{
    for (unsigned i = 0; i < pages(s); ++i) index_ram->used[s->pages[i]] = used;
}

bool luac_store_init(void)
{
    static StaticSemaphore_t storage;
    partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x82, "luac");
    if (!partition || partition->size < LUAC_SLOTS * SECTOR) {
        ESP_LOGW(TAG, "luac partition missing or too small; loading Lua source from DATA");
        return false;
    }
    index_ram = heap_caps_calloc(1, sizeof(*index_ram), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *buf = heap_caps_malloc(LUAC_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!index_ram || !buf) {
        free(index_ram);
        free(buf);
        index_ram = NULL;
        ESP_LOGW(TAG, "no memory for bytecode index; loading Lua source from DATA");
        return false;
    }
    mutex = xSemaphoreCreateMutexStatic(&storage);
    for (unsigned i = 0; i < LUAC_SLOTS; ++i) {
        slot_t s;
        if (index_ram->used[i] || esp_partition_read(partition, i * SECTOR, &s, sizeof(s)) != ESP_OK ||
            !valid(&s, i) || !read_chunk(&s, buf)) continue;
        index_ram->slots[i] = s;
        mark(&s, true);
    }
    free(buf);
    return true;
}

bool luac_available(void)
{
    return index_ram != NULL;
}

bool luac_load(skill_kind_t kind, const char *name, uint32_t expected_src_crc32,
               void *out_buf, size_t cap, size_t *out_len)
{
    *out_len = 0;
    if (!index_ram || !name) return false;
    xSemaphoreTake(mutex, portMAX_DELAY);
    slot_t *s = lookup(kind, name);
    bool ok = s && s->magic == MAGIC && s->info.src_crc32 == expected_src_crc32;
    if (ok && out_buf) {
        ok = cap >= s->info.bc_len;
        if (ok && !read_chunk(s, out_buf)) {
            // Retain ownership of these sectors for deletion or repair, but
            // never report a bad chunk as a cache hit or skip its recompile.
            s->magic = 0;
            ok = false;
        }
    }
    if (ok) *out_len = s->info.bc_len;
    xSemaphoreGive(mutex);
    return ok;
}

// Erasing the header releases the whole chain. Payload sectors are erased
// just before reuse, so deleting a file never requires a second erase pass.
static bool invalidate(slot_t *s)
{
    if (!s) return true;
    if (esp_partition_erase_range(partition, s->pages[0] * SECTOR, SECTOR) != ESP_OK) return false;
    mark(s, false);
    memset(s, 0, sizeof(*s));
    return true;
}

bool luac_delete(skill_kind_t kind, const char *name)
{
    if (!index_ram) return true;
    xSemaphoreTake(mutex, portMAX_DELAY);
    bool ok = invalidate(lookup(kind, name));
    xSemaphoreGive(mutex);
    return ok;
}

static const char *publish(slot_t *next, uint8_t *data)
{
    slot_t *old = lookup(next->info.kind, next->info.name);
    if (old && old->magic == MAGIC && old->info.src_crc32 == next->info.src_crc32 &&
        old->info.bc_crc32 == next->info.bc_crc32) return NULL;
    if (old) mark(old, false);
    unsigned count = 0;
    for (unsigned i = 0; i < LUAC_SLOTS && count < pages(next); ++i) {
        if (!index_ram->used[i]) next->pages[count++] = i;
    }
    if (old) mark(old, true);
    if (count < pages(next)) return "bytecode_full";
    unsigned first = next->pages[0];
    next->crc = crc(next, offsetof(slot_t, crc));
    if (old && old->pages[0] != first) {
        if (!invalidate(old)) return "bytecode_io";
    } else if (old) {
        mark(old, false);
        memset(old, 0, sizeof(*old));
    }
    if (!transfer(next, data, true) ||
        esp_partition_write(partition, first * SECTOR, next, sizeof(*next)) != ESP_OK)
        return "bytecode_io";
    index_ram->slots[first] = *next;
    mark(next, true);
    return NULL;
}

const char *luac_store(skill_kind_t kind, const char *name, const luac_chunk_t *chunk)
{
    if (!index_ram) return NULL;
    if ((unsigned)kind > SKILL_LIB || !skill_name_valid(name) || !chunk->data ||
        !chunk->size || chunk->size > LUAC_MAX_BYTES) return "invalid_bytecode";
    slot_t s = {.magic = MAGIC, .format = FORMAT, .info = {
        .kind = kind, .src_crc32 = chunk->src_crc32, .bc_len = chunk->size,
        .bc_crc32 = crc(chunk->data, chunk->size),
    }};
    strcpy(s.info.name, name);
    xSemaphoreTake(mutex, portMAX_DELAY);
    const char *err = publish(&s, chunk->data);
    xSemaphoreGive(mutex);
    return err;
}

const char *luac_compile_and_store(skill_kind_t kind, const char *name, const char *src,
                                   size_t src_len, size_t *out_bc_bytes)
{
    luac_chunk_t chunk;
    const char *err = luac_prepare(engine_epoch(), src, src_len, &chunk);
    if (!err) err = luac_store(kind, name, &chunk);
    *out_bc_bytes = err ? 0 : chunk.size;
    free(chunk.data);
    return err;
}

luac_stats_t luac_stats(void)
{
    luac_stats_t result = {0};
    if (!index_ram) return result;
    result.total_bytes = LUAC_SLOTS * SECTOR;
    xSemaphoreTake(mutex, portMAX_DELAY);
    for (unsigned i = 0; i < LUAC_SLOTS; ++i) {
        if (index_ram->used[i]) result.used_bytes += SECTOR;
        if (index_ram->slots[i].magic == MAGIC) ++result.entries;
    }
    xSemaphoreGive(mutex);
    return result;
}

size_t luac_list(luac_info_t *items, size_t cap)
{
    if (!index_ram) return 0;
    size_t n = 0;
    xSemaphoreTake(mutex, portMAX_DELAY);
    for (unsigned i = 0; i < LUAC_SLOTS && n < cap; ++i) {
        const slot_t *s = &index_ram->slots[i];
        if (s->magic == MAGIC) items[n++] = s->info;
    }
    xSemaphoreGive(mutex);
    return n;
}

int luac_load_binary(lua_State *L, skill_kind_t kind, const char *name, uint32_t sum)
{
    if (!index_ram) return LUAC_MISS;
    size_t size;
    uint8_t *buf = heap_caps_malloc(LUAC_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return LUAC_MISS;
    int status = LUAC_MISS;
    if (luac_load(kind, name, sum, buf, LUAC_MAX_BYTES, &size)) {
        status = luaL_loadbufferx(L, (const char *)buf, size, name, "b");
        if (status == LUA_ERRSYNTAX) {
            lua_pop(L, 1);
            status = LUAC_MISS;
        }
    }
    free(buf);
    return status;
}

int luac_load_chunk(lua_State *L, skill_kind_t kind, const char *name, const char *src, size_t len)
{
    int status = luac_load_binary(L, kind, name, luac_source_crc(src, len));
    if (status != LUAC_MISS) return status;
    // No partition, an unsaved draft, or a wake snapshot older than the slot.
    size_t bom = skill_skip_bom(src, len);
    return luaL_loadbufferx(L, src + bom, len - bom, name, "t");
}

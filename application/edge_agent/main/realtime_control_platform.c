// SPDX-License-Identifier: Apache-2.0
#include "realtime_control_platform.h"

#include "sdkconfig.h"
#include "claw_paths.h"
#include "esp_mac.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "psa/crypto.h"

static SemaphoreHandle_t backend_mutex;

void s31_control_init(void)
{
    static StaticSemaphore_t storage;
    backend_mutex = xSemaphoreCreateMutexStatic(&storage);
}

static bool backend_lock(void)
{
    return backend_mutex && xSemaphoreTake(backend_mutex, pdMS_TO_TICKS(1000)) == pdTRUE;
}

static void backend_unlock(void)
{
    xSemaphoreGive(backend_mutex);
}

// IDF 6.1 WL_Flash::init may rewrite both state areas before FatFs sees
// format_if_mount_failed. Accept only an existing, recoverable WL v2 volume.
// The SDK structs are private C++ types. These are their on-disk fields,
// also emitted by wl_fatfsgen.py, omitting config padding after its CRC.
static bool valid_wl_volume(const esp_partition_t *p)
{
    enum { SECTOR = 4096, RECORD = 16, VERSION = 2 };
    struct {
        uint32_t start, size, page, sector, rate, record, version, buffer, crc;
    } cfg;
    struct {
        uint32_t pos, sectors, moves, count, rate, block, version, device, reserved[7], crc;
    } state;
    _Static_assert(sizeof(cfg) == 36 && sizeof(state) == 64, "unexpected WL v2 layout");
    if (CONFIG_WL_SECTOR_SIZE != SECTOR || p->erase_size != SECTOR || p->size % SECTOR)
        return false;
    size_t sectors = p->size / SECTOR;
    size_t span = (sizeof(state) + sectors * RECORD + SECTOR - 1) / SECTOR;
    if (sectors <= 2 * span + 2) return false;
    size_t blocks = sectors - 1 - 2 * span; // WL max_pos includes the dummy sector.
    if (esp_partition_read(p, p->size - SECTOR, &cfg, sizeof(cfg)) != ESP_OK ||
        cfg.start || cfg.size != p->size || cfg.page != SECTOR || cfg.sector != SECTOR ||
        cfg.rate != 16 || cfg.record != RECORD || cfg.version != VERSION ||
        esp_rom_crc32_le(UINT32_MAX, (const uint8_t *)&cfg, sizeof(cfg) - 4) != cfg.crc)
        return false;
    // Match WL_Flash::init: A wins whenever its CRC is valid, even if its
    // version is incompatible. Only a bad CRC on A permits fallback to B.
    for (size_t copy = 0; copy < 2; ++copy) {
        size_t offset = (blocks + copy * span) * SECTOR;
        if (esp_partition_read(p, offset, &state, sizeof(state)) != ESP_OK) return false;
        if (esp_rom_crc32_le(UINT32_MAX, (const uint8_t *)&state, sizeof(state) - 4) != state.crc)
            continue;
        return state.version == VERSION && state.block == SECTOR && state.sectors == blocks &&
               state.pos < blocks && state.moves < blocks - 1 && state.rate == cfg.rate;
    }
    return false;
}

static const char *workspace(const char **root)
{
    static const char mount[] = "/lua_data";
    static char scripts[48];
    if (!scripts[0]) {
        const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                            ESP_PARTITION_SUBTYPE_ANY, "storage");
        if (!p || p->subtype != ESP_PARTITION_SUBTYPE_DATA_FAT || p->readonly)
            return "storage_unavailable";
        if (!valid_wl_volume(p)) return "storage_invalid_or_uninitialized";
        const esp_vfs_fat_mount_config_t config = {
            .format_if_mount_failed = false, .max_files = 3, .allocation_unit_size = 4096
        };
        wl_handle_t handle = WL_INVALID_HANDLE;
        if (esp_vfs_fat_spiflash_mount_rw_wl(mount, p->label, &config, &handle) != ESP_OK) {
            if (handle != WL_INVALID_HANDLE) wl_unmount(handle);
            return "storage_mount_failed";
        }
        if (claw_paths_set(CLAW_PATH_DATA, mount) != ESP_OK ||
            claw_paths_join(CLAW_PATH_DATA, "scripts", scripts, sizeof(scripts)) != ESP_OK) {
            scripts[0] = 0;
            esp_vfs_fat_spiflash_unmount_rw_wl(mount, handle);
            return "storage_path_failed";
        }
    }
    *root = scripts;
    return qr_script_seed(scripts);
}

static bool device_code(char code[65])
{
    static const char hex[] = "0123456789abcdef";
    uint8_t input[sizeof("esp-claw/control/v1") + 6] = "esp-claw/control/v1";
    uint8_t digest[32];
    size_t length;
    if (esp_efuse_mac_get_default(input + sizeof(input) - 6) != ESP_OK ||
        psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_compute(PSA_ALG_SHA_256, input, sizeof(input), digest, sizeof(digest),
                         &length) != PSA_SUCCESS || length != sizeof(digest)) return false;
    for (size_t i = 0; i < length; ++i) {
        code[2 * i] = hex[digest[i] >> 4];
        code[2 * i + 1] = hex[digest[i] & 15];
    }
    code[64] = 0;
    return true;
}

bool s31_control_open(control_session_t *s, control_transport_t transport,
                      bool authorized, control_send_t send, void *ctx)
{
    static char code[65];
    if (!s || !authorized || !send || (unsigned)transport > CONTROL_WIFI || !backend_lock()) {
        control_close(s);
        return false;
    }
    // The shared identity is immutable after the first successful derivation.
    bool ready = code[0] || device_code(code);
    backend_unlock();
    const control_ops_t ops = {
        .device_code = code, .workspace = workspace, .send = send, .ctx = ctx,
        .lock = backend_lock, .unlock = backend_unlock,
    };
    return control_open(s, transport, ready, &ops);
}

// SPDX-License-Identifier: Apache-2.0
#include "realtime_lua_cli.h"
#include "sdkconfig.h"

#if CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "claw_paths.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "realtime_lua_wire.h"

static int usb_fd;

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

static bool send_line(const char *line)
{
    char buf[LUA_WIRE_LINE + 2];
    int n = snprintf(buf, sizeof(buf), "\n%s\n", line);
    return n > 0 && (size_t)n < sizeof(buf) && write(usb_fd, buf, n) == n;
}

static void cli_worker(void *arg)
{
    lua_wire_t *wire = arg;
    char line[LUA_WIRE_LINE];
    size_t used = 0;
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        char c;
        if (read(usb_fd, &c, 1) != 1) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        TickType_t now = xTaskGetTickCount();
        if (now - last > pdMS_TO_TICKS(10000)) {
            used = 0;
            wire->token[0] = 0;
        }
        last = now;
        if (c == '\n' || c == '\r') {
            if (used && used < sizeof(line)) {
                line[used] = 0;
                lua_wire_line(wire, line, workspace, send_line);
            }
            used = 0;
        } else if (c < ' ' || c > '~' || used >= sizeof(line) - 1) {
            used = sizeof(line); // Discard the entire malformed frame.
            wire->token[0] = 0;
        } else {
            line[used++] = c;
        }
    }
}

void realtime_lua_cli_start(void)
{
    // Secondary VFS already owns the FIFO. Without an installed driver its
    // O_NONBLOCK path only polls the absent ring buffer. Normal single-byte
    // reads poll the FIFO directly and return EWOULDBLOCK when empty.
    usb_fd = open("/dev/secondary", O_RDWR);
    lua_wire_t *wire = heap_caps_calloc(1, sizeof(*wire), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    // FAT writes require an internal stack. No storage access before a request.
    if (usb_fd >= 0 && wire &&
        xTaskCreate(cli_worker, "lua_files", 6144, wire, 1, NULL) == pdPASS) return;
    free(wire);
    if (usb_fd >= 0) close(usb_fd);
    ESP_LOGW("lua_files", "Local USB file commands unavailable");
}
#else
void realtime_lua_cli_start(void) {}
#endif

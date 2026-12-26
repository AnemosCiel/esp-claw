// SPDX-License-Identifier: Apache-2.0
#include "qr_script_store.h"

#include <stdio.h>
#include <string.h>
#include "data_catalog.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "qr_modules.h"
#include "skill_registry.h"

#define BUILTINS(X) X(device_status) X(light_scene) X(local_time) X(local_weather) X(timer_alarm) X(wake_guard)
#define DECLARE(id) extern const char id[] asm("_binary_" #id "_lua_start");
#define ENTRY(id) {#id, id},
BUILTINS(DECLARE)
static const skill_builtin_t defaults[] = { BUILTINS(ENTRY) };
enum { COUNT = sizeof(defaults) / sizeof(defaults[0]) };

const char *qr_script_check_name(const char *stem)
{
    return skill_name_valid(stem) ? NULL : "invalid_name";
}

// This private record tracks installation versions only. Permissions come
// exclusively from the header of the script that is actually being run.
const char *qr_script_seed(void)
{
    uint32_t versions[COUNT] = {0};
    size_t len;
    data_status_t rc = data_kv_get(3, "_builtins", "versions", versions, sizeof(versions), &len);
    if (rc != DATA_NOT_FOUND && rc != DATA_OK) return data_status_name(rc);
    bool dirty = false;
    for (unsigned i = 0; i < COUNT; i++) {
        const char *src = defaults[i].source;
        size_t size = strlen(src);
        uint32_t version = esp_rom_crc32_le(0, (const uint8_t *)src, size);
        char path[DATA_CATALOG_PATH];
        snprintf(path, sizeof(path), "scripts/%s.lua", defaults[i].name);
        data_catalog_entry_t live = {0};
        rc = data_catalog_read(path, 0, NULL, 0, &live);
        if (rc != DATA_NOT_FOUND && rc != DATA_OK) return data_status_name(rc);
        if (rc == DATA_NOT_FOUND || (versions[i] != version && live.crc32 != version &&
                                      (!versions[i] || live.crc32 == versions[i]))) {
            data_catalog_edit_t edit = {.rel = path, .data = src, .size = size, .expected_rev = live.rev};
            rc = data_catalog_apply(&edit, NULL, NULL, NULL);
            if (rc != DATA_OK) return data_status_name(rc);
        }
        dirty |= versions[i] != version;
        versions[i] = version;
    }
    if (dirty) {
        rc = data_kv_set(3, "_builtins", "versions", versions, sizeof(versions));
        if (rc != DATA_OK) return data_status_name(rc);
    }
    return NULL;
}

void qr_skills_registry_init(void)
{
    qr_modules_register();
    const char *error = skill_registry_init(defaults, COUNT);
    if (error) ESP_LOGW("qr_script_store", "Skill registry unavailable: %s", error);
}

// SPDX-License-Identifier: Apache-2.0
#include "s31_runtime.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "data_store.h"
#include "engine.h"
#include "esp_log.h"
#include "qr_output.h"
#include "qr_profile.h"
#include "qr_script_store.h"
#include "realtime_control_platform.h"
#if S31_WAVE3
#include "skill_registry.h"
#endif
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#else
#include <pthread.h>
#endif

static const char *const TAG = "s31_runtime";
// Published by boot before the first command can enter.
static bool initialized, seeded;

// A configuration names a future run. The engine owns an independent copy
// of the running source and its identity. Never hold this lock across I/O.
typedef struct { char name[ENGINE_SCRIPT_MAX + 1]; } assignment_t;
static assignment_t configured[ENGINE_LANES];
#ifdef ESP_PLATFORM
static portMUX_TYPE config_lock = portMUX_INITIALIZER_UNLOCKED;
#else
static pthread_mutex_t config_lock = PTHREAD_MUTEX_INITIALIZER;
#endif

static assignment_t assignment(unsigned lane, const assignment_t *update)
{
#ifdef ESP_PLATFORM
    portENTER_CRITICAL(&config_lock);
#else
    pthread_mutex_lock(&config_lock);
#endif
    if (update) configured[lane] = *update;
    assignment_t copy = configured[lane];
#ifdef ESP_PLATFORM
    portEXIT_CRITICAL(&config_lock);
#else
    pthread_mutex_unlock(&config_lock);
#endif
    return copy;
}

_Static_assert((int)ENGINE_SCRIPT_MAX == (int)DATA_SCRIPT_MAX &&
               (int)ENGINE_SCRIPT_MAX == (int)QR_SCRIPT_NAME_MAX &&
               (int)ENGINE_KEY_MAX == (int)DATA_KV_KEY_MAX &&
               (int)ENGINE_VALUE_MAX == (int)DATA_KV_VALUE_MAX &&
               (int)ENGINE_SOURCE_MAX == (int)QR_SCRIPT_MAX,
               "Engine and DATA admission limits must agree");

static bool submit_kv(const engine_kv_request_t *req)
{
    return data_kv_submit(req->id, req->slot, req->script, req->key, req->write,
                          req->value, req->length, engine_kv_complete);
}

#if S31_WAVE3 && defined(ESP_PLATFORM)
static void registry_worker(void *done)
{
    qr_skills_registry_init();
    xSemaphoreGive((SemaphoreHandle_t)done);
    vTaskSuspend(NULL);
}

static void load_registry(void)
{
    // Keep the 20 KiB internal main stack out of Lua compilation. Pin this
    // higher priority worker to the boot core and reap it from main, avoiding
    // the extra cleanup task allocated by a self-deleting WithCaps task.
    StaticSemaphore_t storage;
    SemaphoreHandle_t done = xSemaphoreCreateBinaryStatic(&storage);
    TaskHandle_t worker;
    if (!done || xTaskCreatePinnedToCoreWithCaps(registry_worker, "skill_boot", 40960, done,
            3, &worker, xPortGetCoreID(), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGW(TAG, "No skill boot worker, continuing without skills");
        return;
    }
    xSemaphoreTake(done, portMAX_DELAY);
    vTaskDeleteWithCaps(worker);
}
#endif

void s31_runtime_init(void)
{
    if (data_store_start() == DATA_OK) {
        const char *error = s31_seed_defaults();
        seeded = !error;
        if (error) ESP_LOGW(TAG, "Scripts unavailable: %s", error);
        if (qr_profile_migrate() != QR_PROFILE_OK) {
            ESP_LOGW(TAG, "Guest mode: %s", qr_profile_diag());
        }
    } else {
        ESP_LOGW(TAG, "Guest mode, DATA unavailable: %s", data_store_reason());
    }
    // A failed mount must never take away the safety channel or guest voice.
    data_kv_set_guard(engine_kv_current);
    initialized = engine_init(&(engine_config_t){
        .safe_outputs = qr_light_safe_off, .kv_submit = submit_kv,
    });
    if (!initialized) ESP_LOGE(TAG, "Engine unavailable, script execution disabled");
#if S31_WAVE3
    // The registry chooses firmware fallback when DATA is unavailable.
#ifdef ESP_PLATFORM
    if (initialized) load_registry();
#else
    if (initialized) qr_skills_registry_init();
#endif
#endif
}

static const char *admit(uint32_t epoch, unsigned lane, const char *script, bool configure)
{
    if (!engine_epoch_valid(epoch)) return "stopped";
    if (!seeded || !data_store_ready()) return "storage_unavailable";
    // Factory names are reserved for writes, but may be read and run.
    const char *name_error = qr_script_check_name(script);
    if (name_error && strcmp(name_error, "reserved")) return name_error;
#ifdef ESP_PLATFORM
    char *src = heap_caps_malloc(ENGINE_SOURCE_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    char *src = malloc(ENGINE_SOURCE_MAX);
#endif
    if (!src) return "memory";
    size_t size = 0;
#if S31_WAVE3
    // The catalog verifies both file integrity and the exact stored spelling.
    // A case alias on FAT must not select a different KV namespace.
    skill_entry_t entry;
    const char *error = skill_registry_read(SKILL_SCRIPT, script, 0, src, ENGINE_SOURCE_MAX, &entry);
    if (!error) size = entry.size;
#else
    char path[sizeof("scripts/.lua") + ENGINE_SCRIPT_MAX];
    snprintf(path, sizeof(path), "scripts/%s.lua", script);
    data_status_t status = data_read(path, src, ENGINE_SOURCE_MAX, &size);
    const char *error = status == DATA_OK ? NULL : data_status_name(status);
#endif
    if (!error) {
        const engine_source_t input = {.data = src, .length = size};
        error = engine_compile_at(epoch, &input, 1, NULL);
    }
    // Role and KV namespace come from the physical instance number. Neither
    // script text nor a voice-tool argument can select another domain.
    if (!error && configure) {
        assignment_t update = {0};
        memcpy(update.name, script, strlen(script) + 1);
        if (engine_epoch_valid(epoch)) assignment(lane, &update);
        else error = "stopped";
    } else if (!error) {
        error = engine_fleet_start_at(epoch, lane, (uint8_t)lane, script, src, size);
    }
    free(src);
    return error;
}

static const char *instance(uint32_t epoch, const char *args, char *out, size_t cap)
{
    if (*args < '1' || *args > '0' + ENGINE_LANES || args[1] != ' ') return "invalid_args";
    unsigned lane = (unsigned)(args[0] - '1');
    args += 2;
    if (!strncmp(args, "set ", 4)) {
        const char *error = admit(epoch, lane, args + 4, true);
        if (error) return error;
        snprintf(out, cap, "{\"configured\":true}");
    } else if (!strcmp(args, "start") || !strncmp(args, "start ", 6)) {
        if (!engine_epoch_valid(epoch)) return "stopped";
        assignment_t selected = assignment(lane, NULL);
        if (!args[5] && !selected.name[0]) return "not_configured";
        // An explicit name overrides this run only. Re-read and recompile
        // even a configured name, since the file may have changed or gone.
        const char *error = admit(epoch, lane, args[5] ? args + 6 : selected.name, false);
        if (error) return error;
        snprintf(out, cap, "{\"accepted\":true}");
    } else if (!strcmp(args, "stop")) {
        bool active = engine_fleet_stop(lane);
        snprintf(out, cap, "{\"requested\":%s}", active ? "true" : "false");
    } else if (!strcmp(args, "get") || !strcmp(args, "status")) {
        static const char *const names[] = {
            "idle", "queued", "running", "sleeping", "wait_kv", "done", "stopped", "failed",
        };
        engine_lane_status_t status;
        if (!engine_fleet_status(lane, &status) ||
            (unsigned)status.state >= sizeof(names) / sizeof(*names)) return "unavailable";
        assignment_t selected = assignment(lane, NULL);
        bool active = status.state >= ENGINE_QUEUED && status.state <= ENGINE_WAIT_KV;
        int n = snprintf(out, cap, "{\"slot\":%u,\"state\":\"%s\",\"slices\":\"%" PRIu64
                         "\",\"peak_bytes\":%u,\"configured_script\":\"%s\","
                         "\"running_script\":\"%s\",\"last_error\":\"%s\"}",
                         lane + 1, names[status.state], status.slices, (unsigned)status.peak_bytes,
                         selected.name, active ? status.script : "", status.error ? status.error : "");
        if (n < 0 || (size_t)n >= cap) return "response_too_large";
    } else {
        return "invalid_args";
    }
    return NULL;
}

static bool decimal(const char **input, uint64_t *value)
{
    const char *p = *input;
    if (*p < '0' || *p > '9') return false;
    uint64_t n = 0;
    do {
        unsigned digit = (unsigned)(*p++ - '0');
        if (n > (UINT64_MAX - digit) / 10) return false;
        n = n * 10 + digit;
    } while (*p >= '0' && *p <= '9');
    *input = p;
    *value = n;
    return true;
}

static const char *cap_list(const char *args, char *out, size_t cap)
{
    uint64_t cursor = 0, expected = 0;
    bool supplied = false;
    if (*args && (*args++ != ' ' || !decimal(&args, &cursor))) return "invalid_args";
    if (*args) {
        if (*args++ != ' ' || !decimal(&args, &expected) || *args) return "invalid_args";
        supplied = true;
    }
    size_t count = engine_fleet_cap_count();
    if (cursor >= count) return "invalid_cursor";
    // Hash the public descriptors in binding order, independent of addresses,
    // so changed firmware cannot silently continue a previous page sequence.
    uint32_t rev = 2166136261u;
    for (size_t i = 0; i < count; ++i) {
        engine_cap_info_t info;
        if (!engine_fleet_cap_at(i, &info)) return "unavailable";
        const char *fields[] = {info.module ? info.module : "", info.name};
        for (size_t j = 0; j < 2; ++j) {
            const unsigned char *p = (const unsigned char *)fields[j];
            do { rev = (rev ^ *p) * 16777619u; } while (*p++);
        }
        rev = (rev ^ info.requires_mask) * 16777619u;
    }
    if (!rev) rev = 1;
    if (supplied && expected != rev) return "rev_conflict";

    size_t end = (size_t)cursor + 2;
    if (end > count) end = count;
    size_t used = (size_t)snprintf(out, cap, "{\"capabilities\":[");
    for (size_t i = (size_t)cursor; i < end; ++i) {
        engine_cap_info_t info;
        if (!engine_fleet_cap_at(i, &info)) return "unavailable";
        if (used >= cap) return "response_too_large";
        int n = snprintf(out + used, cap - used,
                         "%s{\"name\":\"%s%s%s\",\"mode\":\"fleet\",\"requires\":%u}",
                         i == cursor ? "" : ",", info.module ? info.module : "",
                         info.module ? "." : "", info.name, info.requires_mask);
        if (n < 0 || (size_t)n >= cap - used) return "response_too_large";
        used += (size_t)n;
    }
    int n = snprintf(out + used, cap - used, "],\"next\":%u,\"rev\":\"%" PRIu32 "\"}",
                     end == count ? 0 : (unsigned)end, rev);
    return n < 0 || (size_t)n >= cap - used ? "response_too_large" : NULL;
}

bool s31_runtime_command(const char *line, char *out, size_t cap)
{
    return s31_runtime_command_at(engine_epoch(), line, out, cap);
}

bool s31_runtime_command_at(uint32_t epoch, const char *line, char *out, size_t cap)
{
    if (!line || !out || cap < 192) return false;
    bool kill = !strcmp(line, "kill-all") || !strcmp(line, "all stop");
    bool arm = !strcmp(line, "arm") || !strcmp(line, "all arm");
    bool status = !strcmp(line, "all status");
    bool list = !strncmp(line, "cap list", 8) && (!line[8] || line[8] == ' ');
    if (!kill && !arm && !status && !list && strncmp(line, "instance ", 9)) return false;
    const char *error = NULL;
    if (!initialized) {
        error = "engine_unavailable";
    } else if (list) {
        error = cap_list(line + 8, out, cap);
    } else if (kill || arm || status) {
        // The latch is synchronous. Physical shutdown has its own completion
        // condition, so a queued stop is never reported as a completed stop.
        if (kill) engine_kill_all();
        if (arm && !engine_arm_at(epoch)) error = epoch == engine_epoch() ? "not_quiescent" : "stopped";
        if (!error) {
            bool latched = engine_latched();
            bool quiet = latched && engine_quiescent();
            snprintf(out, cap, "{\"latched\":%s,\"quiescent\":%s}",
                     latched ? "true" : "false", quiet ? "true" : "false");
        }
    } else {
        error = instance(epoch, line + 9, out, cap);
    }
    if (error) snprintf(out, cap, "{\"error\":\"%s\"}", error);
    return true;
}

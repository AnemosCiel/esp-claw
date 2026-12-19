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
#include "realtime_control_platform.h"

static const char *const TAG = "s31_runtime";
// Published by boot before the first command can enter.
static bool initialized, seeded;

_Static_assert((int)ENGINE_SCRIPT_MAX == (int)DATA_SCRIPT_MAX &&
               (int)ENGINE_KEY_MAX == (int)DATA_KV_KEY_MAX &&
               (int)ENGINE_VALUE_MAX == (int)DATA_KV_VALUE_MAX &&
               (int)ENGINE_SOURCE_MAX == (int)QR_SCRIPT_MAX,
               "Engine and DATA admission limits must agree");

static bool submit_kv(const engine_kv_request_t *req)
{
    return data_kv_submit(req->id, req->slot, req->script, req->key, req->write,
                          req->value, req->length, engine_kv_complete);
}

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
}

static const char *start(unsigned lane, const char *script)
{
    uint32_t epoch = engine_epoch();
    if (!engine_epoch_valid(epoch)) return "stopped";
    if (!seeded || !data_store_ready()) return "storage_unavailable";
    size_t len = strlen(script);
    if (!len || len > ENGINE_SCRIPT_MAX ||
        script[strspn(script, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_")]) {
        return "invalid_name";
    }
    char path[sizeof("scripts/.lua") + ENGINE_SCRIPT_MAX];
    snprintf(path, sizeof(path), "scripts/%s.lua", script);
    char *src = malloc(ENGINE_SOURCE_MAX);
    if (!src) return "memory";
    size_t size = 0;
    data_status_t status = data_read(path, src, ENGINE_SOURCE_MAX, &size);
    const char *error = status == DATA_OK ? NULL : data_status_name(status);
    if (!error) {
        const engine_source_t input = {.data = src, .length = size};
        error = engine_compile_at(epoch, &input, 1, NULL);
    }
    // Role and KV namespace come from the physical instance number. Neither
    // script text nor a voice-tool argument can select another domain.
    if (!error) error = engine_fleet_start_at(epoch, lane, (uint8_t)lane, script, src, size);
    free(src);
    return error;
}

static const char *instance(const char *args, char *out, size_t cap)
{
    if (*args < '1' || *args > '0' + ENGINE_LANES || args[1] != ' ') return "invalid_args";
    unsigned lane = (unsigned)(args[0] - '1');
    args += 2;
    if (!strncmp(args, "start ", 6)) {
        const char *error = start(lane, args + 6);
        if (error) return error;
        snprintf(out, cap, "{\"accepted\":true}");
    } else if (!strcmp(args, "stop")) {
        bool active = engine_fleet_stop(lane);
        snprintf(out, cap, "{\"requested\":%s}", active ? "true" : "false");
    } else if (!strcmp(args, "get")) {
        static const char *const names[] = {
            "idle", "queued", "running", "sleeping", "wait_kv", "done", "stopped", "failed",
        };
        engine_lane_status_t status;
        if (!engine_fleet_status(lane, &status) ||
            (unsigned)status.state >= sizeof(names) / sizeof(*names)) return "unavailable";
        snprintf(out, cap, "{\"slot\":%u,\"state\":\"%s\",\"slices\":\"%" PRIu64
                 "\",\"peak_bytes\":%u}", lane + 1, names[status.state],
                 status.slices, (unsigned)status.peak_bytes);
    } else {
        return "invalid_args";
    }
    return NULL;
}

bool s31_runtime_command(const char *line, char *out, size_t cap)
{
    if (!line || !out || cap < 192) return false;
    bool kill = !strcmp(line, "kill-all") || !strcmp(line, "all stop");
    bool arm = !strcmp(line, "arm") || !strcmp(line, "all arm");
    bool status = !strcmp(line, "all status");
    if (!kill && !arm && !status && strncmp(line, "instance ", 9)) return false;
    const char *error = NULL;
    if (!initialized) {
        error = "engine_unavailable";
    } else if (kill || arm || status) {
        // The latch is synchronous. Physical shutdown has its own completion
        // condition, so a queued stop is never reported as a completed stop.
        if (kill) engine_kill_all();
        if (arm && !engine_arm()) error = "not_quiescent";
        if (!error) {
            bool latched = engine_latched();
            bool quiet = latched && engine_quiescent();
            snprintf(out, cap, "{\"latched\":%s,\"quiescent\":%s}",
                     latched ? "true" : "false", quiet ? "true" : "false");
        }
    } else {
        error = instance(line + 9, out, cap);
    }
    if (error) snprintf(out, cap, "{\"error\":\"%s\"}", error);
    return true;
}

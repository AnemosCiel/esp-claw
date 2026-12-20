// SPDX-License-Identifier: Apache-2.0
// Included by the Wave 2 fixture so both exercise the same request envelope,
// seeded storage mocks, safety latch, real compiler and pthread Fleet workers.
#include "skill_registry.h"

static unsigned registry_calls;
void qr_skills_registry_init(void)
{
    CHECK(booted && current && engine_epoch_valid(engine_epoch()));
    CHECK(seed_checks == (unsigned)mounted && profile_checks == (unsigned)mounted);
    ++registry_calls;
}

const char *skill_registry_read(skill_kind_t kind, const char *name, uint64_t rev,
                                void *buf, size_t cap, skill_entry_t *info)
{
    CHECK(registry_calls == 1 && kind == SKILL_SCRIPT && !rev && buf &&
          cap == ENGINE_SOURCE_MAX && info);
    if (!strcmp(name, "Hold")) return "invalid_name";
    char path[sizeof("scripts/.lua") + ENGINE_SCRIPT_MAX];
    snprintf(path, sizeof(path), "scripts/%s.lua", name);
    data_status_t status = data_read(path, buf, cap, &info->size);
    return status == DATA_OK ? NULL : data_status_name(status);
}

static const char *string_field(cJSON *obj, const char *field)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, field));
    CHECK(value);
    return value;
}

static void check_caps(void)
{
    const char *names[] = {"pcall", "sleep", "kv.get", "kv.set"};
    unsigned masks[] = {0, 1, 2, 4};
    char line[64] = "cap list", rev[24] = {0};
    CHECK(engine_fleet_cap_count() == 4 && !engine_fleet_cap_at(0, NULL));
    engine_cap_info_t info;
    CHECK(!engine_fleet_cap_at(4, &info));
    for (unsigned page = 0; page < 2; ++page) {
        cJSON *obj = send_command(line);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(obj, "ok")));
        cJSON *result = cJSON_GetObjectItemCaseSensitive(obj, "result");
        cJSON *items = cJSON_GetObjectItemCaseSensitive(result, "capabilities");
        CHECK(cJSON_IsArray(items) && cJSON_GetArraySize(items) == 2);
        const char *current_rev = string_field(result, "rev");
        CHECK(*current_rev && strlen(current_rev) < sizeof(rev) &&
              !current_rev[strspn(current_rev, "0123456789")]);
        if (!page) strcpy(rev, current_rev);
        else CHECK(!strcmp(rev, current_rev));
        for (unsigned i = 0; i < 2; ++i) {
            cJSON *entry = cJSON_GetArrayItem(items, (int)i);
            CHECK(!strcmp(string_field(entry, "name"), names[page * 2 + i]));
            CHECK(!strcmp(string_field(entry, "mode"), "fleet"));
            CHECK(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(entry, "requires"))
                  == masks[page * 2 + i]);
        }
        CHECK(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(result, "next"))
              == (page ? 0 : 2));
        snprintf(line, sizeof(line), "cap list 2 %s", rev);
        cJSON_Delete(obj);
    }
    expect("cap list 2 0", ERROR_JSON("rev_conflict"));
    expect("cap list 4", ERROR_JSON("invalid_cursor"));
    expect("cap list 18446744073709551616", ERROR_JSON("invalid_args"));
    expect("cap list 0 18446744073709551616", ERROR_JSON("invalid_args"));
    expect("cap list  1", ERROR_JSON("invalid_args"));
    expect("cap list -1", ERROR_JSON("invalid_args"));
    expect("cap list 1 2 3", ERROR_JSON("invalid_args"));
    char out[192];
    CHECK(s31_runtime_command("cap list 3", out, sizeof(out)));
    CHECK(strstr(out, "kv.set") && strstr(out, "\"next\":0") && !strstr(out, "kv.get"));
}

static void check_selection(const char *cmd, const char *configured, const char *running,
                            const char *last_error)
{
    cJSON *obj = send_command(cmd);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(obj, "ok")));
    cJSON *result = cJSON_GetObjectItemCaseSensitive(obj, "result");
    CHECK(!strcmp(string_field(result, "configured_script"), configured));
    CHECK(!strcmp(string_field(result, "running_script"), running));
    CHECK(!strcmp(string_field(result, "last_error"), last_error));
    cJSON_Delete(obj);
}

static void *delayed_set(void *arg)
{
    CHECK(s31_runtime_command("instance 3 set slow", arg, 256));
    return NULL;
}

static void check_wave3(void)
{
    CHECK(registry_calls == 1);
    check_caps();
    char out[256];
    uint32_t old = engine_epoch();
    uint32_t first_stop = engine_kill_all();
    WAIT(engine_quiescent());
    uint32_t second_stop = engine_kill_all();
    WAIT(engine_quiescent());
    CHECK(!engine_arm_at(first_stop));
    CHECK(s31_runtime_command_at(first_stop, "all arm", out, sizeof(out)));
    CHECK(!strcmp(out, ERROR_JSON("stopped")) && engine_latched());
    CHECK(engine_arm_at(second_stop));
    unsigned before = atomic_load(&accesses);
    CHECK(s31_runtime_command_at(old, "instance 3 start hold", out, sizeof(out)));
    CHECK(!strcmp(out, ERROR_JSON("stopped")) && state_of(2) == ENGINE_IDLE);
    CHECK(s31_runtime_command_at(old, "instance 3 start", out, sizeof(out)));
    CHECK(!strcmp(out, ERROR_JSON("stopped")) && before == atomic_load(&accesses));
    expect("instance 3 start", ERROR_JSON("not_configured"));
    check_selection("instance 3 status", "", "", "");
    if (!mounted) {
        expect("instance 3 set hold", ERROR_JSON("storage_unavailable"));
        return;
    }
    expect("instance 3 set hold", "{\"configured\":true}");
    CHECK(state_of(2) == ENGINE_IDLE);
    // A set blocked in storage must neither hold the configuration lock nor
    // publish after a second control session has killed and rearmed.
    pthread_t reader;
    CHECK(!pthread_create(&reader, NULL, delayed_set, out));
    WAIT(atomic_load(&reading));
    check_selection("instance 3 get", "hold", "", "");
    stop_and_arm();
    atomic_store(&release_read, true);
    CHECK(!pthread_join(reader, NULL));
    CHECK(!strcmp(out, ERROR_JSON("stopped")));
    atomic_store(&reading, false);
    atomic_store(&release_read, false);
    expect("instance 3 set ../bad", ERROR_JSON("invalid_name"));
    expect("instance 3 set cOm1", ERROR_JSON("invalid_name"));
    expect("instance 3 set Hold", ERROR_JSON("invalid_name"));
    expect("instance 3 set abcdefghijklmnopqrstuvwxyz1234567", ERROR_JSON("invalid_name"));
    expect("instance 3 set absent", ERROR_JSON("not_found"));
    expect("instance 3 set bad", ERROR_JSON("syntax"));
    check_selection("instance 3 get", "hold", "", "");
    expect("instance 4 start", ERROR_JSON("not_configured"));
    hold_deleted = true;
    expect("instance 3 start", ERROR_JSON("not_found"));
    hold_deleted = false;
    expect("instance 3 start", ACCEPTED);
    WAIT(state_of(2) == ENGINE_SLEEPING);
    check_selection("instance 3 status", "hold", "hold", "");
    expect("instance 3 set crash", "{\"configured\":true}");
    check_selection("instance 3 get", "crash", "hold", "");
    expect("instance 3 stop", "{\"requested\":true}");
    WAIT(state_of(2) == ENGINE_STOPPED);
    check_selection("instance 3 get", "crash", "", "cancelled");
    expect("instance 3 start hold", ACCEPTED);
    WAIT(state_of(2) == ENGINE_SLEEPING);
    check_selection("instance 3 get", "crash", "hold", "");
    stop_and_arm();
    expect("instance 3 start", ACCEPTED);
    WAIT(state_of(2) == ENGINE_FAILED);
    engine_lane_status_t state;
    CHECK(engine_fleet_status(2, &state) && state.error && *state.error);
    check_selection("instance 3 get", "crash", "", state.error);
    expect("instance 3 set abcdefghijklmnopqrstuvwxyz123456", "{\"configured\":true}");
    expect("instance 3 start", ACCEPTED);
    WAIT(state_of(2) == ENGINE_SLEEPING);
    check_selection("instance 3 get", "abcdefghijklmnopqrstuvwxyz123456",
                    "abcdefghijklmnopqrstuvwxyz123456", "");
    // Exercise the boundary deterministically, independent of VM heap usage.
    e_lock();
    e_service.lanes[2].status.slices = UINT64_MAX;
    e_unlock();
    CHECK(s31_runtime_command("instance 3 get", out, 192));
    CHECK(!strcmp(out, ERROR_JSON("response_too_large")));
    stop_and_arm();
}

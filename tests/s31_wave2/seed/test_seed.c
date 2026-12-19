// SPDX-License-Identifier: Apache-2.0
#include "realtime_control_platform.h"
#include "claw_paths.h"
#include "store_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks, writes, marks;
static bool ready, fail_path, fail_read, fail_mark;
static unsigned stop_at;
static const char *cut;
static control_session_t session;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

const char *claw_paths_get(claw_path_root_t root)
{
    return root == CLAW_PATH_DATA && !fail_path ? "data" : NULL;
}

esp_err_t claw_paths_join(claw_path_root_t root, const char *rel, char *out, size_t cap)
{
    const char *base = claw_paths_get(root);
    if (!base) return ESP_ERR_INVALID_STATE;
    int n = snprintf(out, cap, "%s/%s", base, rel);
    return n > 0 && (size_t)n < cap ? ESP_OK : ESP_ERR_INVALID_ARG;
}

// Replace task dispatch with synchronous calls into the actual transaction code.
data_status_t data_test_cut(const char *stage)
{
    if (cut && ((marks && !strcmp(cut, "marker") && !strcmp(stage, "after_prepare")) ||
                (writes == 8 && !strcmp(cut, "file") && !strcmp(stage, "after_publish"))))
        _Exit(77); // No cleanup. The next process must recover the durable PREPARE.
    return DATA_OK;
}

void *ds_alloc(size_t n) { return calloc(1, n); }
void ds_free(void *p, size_t n) { (void)n; free(p); }
data_status_t ds_fault(const char *reason)
{
    fprintf(stderr, "store fault: %s\n", reason);
    ready = false;
    return DATA_READ_ONLY;
}

bool data_store_ready(void) { return ready; }
const char *data_status_name(data_status_t status)
{
    return status == DATA_EXISTS ? "exists" : "store_error";
}

data_status_t data_marked(data_marker_t marker, bool *done)
{
    CHECK(ready && marker == DATA_SEED_DONE && done);
    if (fail_read) return DATA_IO;
    return ds_marker(marker, false, done);
}

data_status_t data_mark(data_marker_t marker)
{
    CHECK(ready && marker == DATA_SEED_DONE && writes == 18);
    ++marks;
    if (fail_mark) return DATA_FULL;
    bool done = false;
    return ds_marker(marker, true, &done);
}

data_status_t data_write(const char *rel, const void *buf, size_t len, uint64_t revision,
                         bool create_only)
{
    CHECK(ready && ds_public_path(rel) && create_only && revision == 1 && len && buf);
    if (++writes == stop_at) return DATA_IO;
    return ds_update(rel, buf, len, revision, create_only, false, (ds_guard_t){0});
}

// Keep the platform's real workspace callback. Wire framing has its own suite.
void control_close(control_session_t *s)
{
    if (s) memset(s, 0, sizeof(*s));
}

bool control_open(control_session_t *s, control_transport_t transport, bool authorized,
                  const control_ops_t *ops)
{
    CHECK(transport == CONTROL_USB && authorized && ops->workspace);
    s->ops = *ops;
    return true;
}

static bool send_line(void *ctx, const char *data, size_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
    return true;
}

static char result[CONTROL_RESPONSE_MAX];
static void command(const char *line, const char *expected)
{
    char input[128];
    CHECK(strlen(line) < sizeof(input));
    strcpy(input, line);
    const char *error = lua_command(&session.upload, input, session.ops.workspace, result, sizeof(result));
    CHECK(expected ? error && !strcmp(error, expected) : !error);
}

static void upload(const char *expected)
{
    command("script begin demo 1 e8b7be43", NULL);
    command("script data 0 61", NULL);
    command("script commit", expected);
}

static void verify_cli(void)
{
    command("script list", NULL);
    CHECK(strstr(result, "\"duration\"") && strstr(result, "\"espclaw_duration\""));
    command("lib list", NULL);
    CHECK(strstr(result, "\"espclaw_units\""));
    command("script begin ../bad 1 e8b7be43", "invalid_name");
    command("script begin ESPCLAW_units 1 e8b7be43", "reserved");
    CHECK(qr_script_save("wrong/scripts", false, "demo", "x", 1));
    CHECK(qr_script_save("data/scripts", false, "demo", "\x1bLua", 4));
    CHECK(!writes);
    upload(NULL);
    upload("exists");
    command("lib begin 1_Custom 1 e8b7be43", NULL);
    command("lib data 0 61", NULL);
    command("lib commit", NULL);
    CHECK(writes == 3);
    ready = false;
    upload("storage_unavailable");
    command("script list", "storage_unavailable");
    CHECK(writes == 3);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    const char *mode = argv[1];
    s31_control_init();
    CHECK(!s31_control_open(&session, CONTROL_USB, false, send_line, NULL));
    CHECK(s31_control_open(&session, CONTROL_USB, true, send_line, NULL));
    CHECK(s31_seed_defaults());
    ready = true;
    CHECK(ds_recover() == DATA_OK);
    command("script list", "storage_unavailable");
    upload("storage_unavailable");
    fail_path = true;
    CHECK(s31_seed_defaults());
    fail_path = false;
    fail_read = true;
    CHECK(s31_seed_defaults());
    fail_read = false;
    CHECK(!writes && !marks);
    if (!strcmp(mode, "migration")) {
        bool migrated = false;
        CHECK(ds_marker(DATA_QRP1_DONE, true, &migrated) == DATA_OK && migrated);
    }
    stop_at = !strcmp(mode, "cut") ? 8 : 0;
    fail_mark = !strcmp(mode, "mark");
    cut = mode;
    const char *error = s31_seed_defaults();
    if (stop_at || fail_mark || !strcmp(mode, "conflict")) {
        CHECK(error && marks == (unsigned)fail_mark);
        if (stop_at) CHECK(writes == stop_at);
        unsigned before = writes;
        upload("storage_unavailable");
        CHECK(qr_script_save("data/scripts", false, "demo", "x", 1));
        CHECK(writes == before);
        bool done = true;
        CHECK(data_marked(DATA_SEED_DONE, &done) == DATA_OK && !done);
    } else {
        CHECK(!error);
        bool first = !strcmp(mode, "seed") || !strcmp(mode, "migration");
        CHECK(writes == (first ? 18u : 0u) && marks == (unsigned)first);
        CHECK(!s31_seed_defaults());
        CHECK(writes == (first ? 18u : 0u) && marks == (unsigned)first);
        bool migrated = false;
        CHECK(ds_marker(DATA_QRP1_DONE, false, &migrated) == DATA_OK);
        CHECK(migrated == (!strcmp(mode, "migration") || !strcmp(mode, "migrated")));
        if (!strcmp(mode, "cli")) verify_cli();
        if (!strcmp(mode, "delete")) {
            CHECK(ds_update("scripts/duration.lua", NULL, 0, 2, false, true, (ds_guard_t){0}) == DATA_OK);
            CHECK(!s31_seed_defaults() && !writes);
            CHECK(qr_script_save("data/scripts", false, "duration", "x", 1));
        }
    }
    printf("%u\n", checks);
    return 0;
}

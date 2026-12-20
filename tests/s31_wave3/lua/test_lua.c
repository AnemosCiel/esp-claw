// SPDX-License-Identifier: Apache-2.0
#include "engine_internal.h"
#include "qr_lua.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(test) do { \
    if (!(test)) { fprintf(stderr, "line %d: %s\n", __LINE__, #test); exit(1); } \
    ++checks; \
} while (0)

// Single-threaded deterministic worker, simulated clock and registry authority.
// Job ownership, epoch transitions and the VM itself use production code.
static skill_view_t view;
static skill_manifest_t manifest;
static qr_lua_result_t out;
static const char *error;
static uint64_t clock_us;
static unsigned chunks, hooks, live_checks, revoke_at;
static bool revoked;
static enum { NORMAL, REVOKE, KILL, TIMEOUT, TICK } action;
static e_probe_t trigger;
static unsigned trigger_at;

void e_lock(void) {}
void e_unlock(void) {}
void e_notify(e_worker_t worker) { (void)worker; }
bool e_workers_start(void) { return true; }
bool e_voice_owner(void) { return true; }
uint64_t e_now_us(void) { return clock_us; }
static bool safe(void) { return true; }

bool skill_view_live(const skill_view_t *v)
{
    if (++live_checks == revoke_at) revoked = true;
    return v == &view && !revoked;
}

static void probe(e_probe_t point)
{
    unsigned n = point == E_VOICE_CHUNK ? ++chunks : ++hooks;
    if (action == TICK && point == E_VOICE_CHUNK) clock_us += 25000;
    if (point != trigger || n != trigger_at) return;
    if (action == REVOKE) revoked = true;
    if (action == KILL) engine_kill_all();
    if (action == TIMEOUT) clock_us += 100000;
}
void (*engine_host_probe)(e_probe_t point) = probe;

static void setup(const char *source)
{
    manifest = (skill_manifest_t){ .name = "demo_calc" };
    view = (skill_view_t){ .manifest = &manifest, .source = source, .size = strlen(source) };
    revoked = false;
    action = NORMAL;
    revoke_at = 0;
}

static void library(const char *name, const char *source)
{
    unsigned i = manifest.lib_count++;
    strcpy(manifest.libs[i], name);
    view.libraries[i] = source;
    view.library_sizes[i] = strlen(source);
}

static void job(void *ctx, uint32_t epoch)
{
    (void)ctx;
    (void)epoch;
    const qr_lua_arg_t args[] = {
        { .name = "a", .type = QR_LUA_INT, .number = 17 },
        { .name = "b", .type = QR_LUA_INT, .number = 25 },
    };
    error = qr_lua_run_bundle(&view, args, 2, &out);
}

static void expect(const char *failure, const char *text)
{
    chunks = hooks = live_checks = 0;
    memset(&out, 0x5a, sizeof(out));
    error = "job_missing";
    CHECK(engine_voice_submit(job, NULL));
    e_voice_step();
    if ((failure && (!error || strcmp(error, failure))) || (!failure && error)) {
        fprintf(stderr, "expected %s, got %s\n", failure ? failure : "OK", error ? error : "OK");
        exit(1);
    }
    CHECK(out.peak_bytes <= 128 * 1024);
    CHECK(!strcmp(out.text, text));
    if (failure) CHECK(!out.set_light && !out.red && !out.green && !out.blue);
    if (engine_latched()) {
        CHECK(!e_safety_step());
        CHECK(engine_arm());
    }
}

static void modules(void)
{
    setup("local m=require('calc'); if require('calc')==m and calls==1 then "
          "return tostring(m.add(args.a,args.b)) end");
    library("calc", "calls=(calls or 0)+1; return {add=function(a,b) return a+b end}");
    expect(NULL, "42");
    expect(NULL, "42");
    setup("return require('one')");
    library("one", "return require('two')");
    library("two", "return require('three')");
    library("three", "return require('four')");
    library("four", "return 'four'");
    expect(NULL, "four");
    manifest.lib_count = 5;
    expect("invalid_source", "");
    manifest.lib_count = 3;
    expect("lib_denied", "");
    setup("require('a'); require('a'); require('b'); require('b'); return tostring(n)");
    library("a", "n=(n or 0)+1; return false");
    library("b", "n=n+1");
    expect(NULL, "2");
    setup("return require('a')");
    view.libraries[0] = "return 'undeclared'";
    view.library_sizes[0] = strlen(view.libraries[0]);
    expect("lib_denied", "");
    CHECK(chunks == 2);
    library("a", "return 'first'");
    library("a", "return 'second'");
    expect("invalid_source", "");
    setup("return require('a')");
    library("a", "return require('a')");
    expect("lib_cycle", "");
    library("b", "return require('a')");
    view.libraries[0] = "return require('b')";
    expect("lib_cycle", "");
    setup("return 'lazy'");
    library("a", "while true do end");
    expect(NULL, "lazy");
    setup("return require('a')");
    library("a", "return )");
    expect("syntax", "");
    view.libraries[0] = "\033Lua";
    view.library_sizes[0] = 4;
    expect("syntax", "");
}

static void sandbox(void)
{
    const char *bad[] = { "'../a'", "'a.lua'", "'/a'", "'a\\0b'", "'A'", "42", "{}", "",
                          "'a',1", "'os'", "'io'", "'debug'", "'package'", "'a'..'/x'" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        char source[96];
        snprintf(source, sizeof(source), "return require(%s)", bad[i]);
        setup(source);
        library("a", "return 'bad'");
        expect("lib_denied", "");
    }
    setup("return require('a')");
    library("a", "if os or io or debug or package or load or loadfile or dofile or "
                 "loadstring or pcall or xpcall or coroutine or _G or collectgarbage or "
                 "setmetatable or getmetatable then return 'unsafe' end return 'safe'");
    expect(NULL, "safe");
    strcpy(manifest.libs[0], "../a");
    expect("invalid_source", "");
    memset(manifest.libs[0], 'a', sizeof(manifest.libs[0]));
    expect("invalid_source", "");
    setup("return require('a')");
    library("a", "device.light(1,2,3); return 'lit'");
    expect("light_denied", "");
    manifest.allow_light = true;
    strcpy(manifest.name, "light_scene");
    expect("light_denied", "");
    setup("device.light(1,2,3); return 'lit'");
    manifest.allow_light = true;
    expect("light_denied", "");
    strcpy(manifest.name, "light_scene");
    expect(NULL, "lit");
    CHECK(out.set_light && out.red == 1 && out.green == 2 && out.blue == 3);
    revoke_at = live_checks; // revoke on the last check before copying the result
    expect("cancelled", "");
    CHECK(revoked);
}

static void limits(void)
{
    char padded[12289];
    memset(padded, ' ', sizeof(padded));
    setup("return tostring(require('calc').add(args.a,args.b))");
    const char *calc = "return {add=function(a,b) return a+b end}";
    memcpy(padded, calc, strlen(calc));
    library("calc", calc);
    view.libraries[0] = padded;
    view.library_sizes[0] = 12288 - view.size;
    expect(NULL, "42");
    CHECK(chunks == 51); // entry + 48 library chunks + EOF for each source
    ++view.library_sizes[0];
    expect("invalid_source", "");
    view.library_sizes[0] = SIZE_MAX;
    expect("invalid_source", "");
    view.library_sizes[0] = 0;
    expect("invalid_source", "");
    view.library_sizes[0] = 20;
    padded[10] = 0;
    expect("invalid_source", "");
    view.libraries[0] = NULL;
    expect("invalid_source", "");
    setup("return 'ok'");
    view.size = SIZE_MAX;
    expect("invalid_source", "");
    setup("return require('a')");
    library("a", "local t={} for i=1,10000 do t[i]={} end return 'big'");
    expect("memory", "");
    CHECK(out.peak_bytes > 100000);
    setup("local x=0 for i=1,14000 do x=x+i end return require('a')");
    library("a", "local y=0 for i=1,14000 do y=y+i end return 'too late'");
    expect("budget", "");
    CHECK(hooks == 500 && chunks == 4);
}

static void interrupts(void)
{
    setup("return require('a')");
    library("a", "return 'late'");
    action = TICK;
    expect("budget", "");
    CHECK(chunks == 4 && hooks == 0);
    setup("return require('loop')");
    char loop[1025];
    memset(loop, ' ', sizeof(loop));
    strcpy(loop + 980, "while true do end");
    library("loop", loop);
    revoked = true;
    expect("cancelled", "");
    CHECK(!chunks && !out.peak_bytes);
    for (int i = REVOKE; i <= TIMEOUT; ++i) {
        for (int j = 0; j < 2; ++j) {
            revoked = false;
            action = i;
            trigger = j ? E_VOICE_HOOK : E_VOICE_CHUNK;
            trigger_at = j ? 2 : 4; // second hook or second library chunk
            expect(i == TIMEOUT ? "budget" : "cancelled", "");
            CHECK(j ? hooks == 2 : (chunks == 4 && !hooks));
        }
    }
    setup("return 'stale'");
    CHECK(engine_voice_submit(job, NULL));
    engine_kill_all();
    e_voice_step();
    CHECK(error && !strcmp(error, "cancelled") && !out.peak_bytes && !out.text[0]);
}

int main(void)
{
    CHECK(engine_init(&(engine_config_t){ .safe_outputs = safe }));
    modules();
    sandbox();
    limits();
    interrupts();
    printf("lua3: %u/%u checks PASS\n", checks, checks);
    return 0;
}

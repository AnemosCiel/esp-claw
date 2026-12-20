// SPDX-License-Identifier: Apache-2.0
// Single Host command owner. RX may interrupt a compile at a real VM probe.
// Store, voice, fleet and safety all use their own pthread workers.
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "data_store.h"
#include "engine_internal.h"
#include "nvs.h"
#include "qr_output.h"
#include "qr_skills.h"
#include "realtime_control_platform.h"
#include "realtime_lua_cli.h"
#include "s31_runtime.h"

void nor_load(void);
void nor_save(void);
void nor_stats(void);

static unsigned legacy_opens;

// Factory install without a legacy profile. No host files supply user data.
esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out)
{
    assert(!strcmp(name, "qwen_profile") && mode == NVS_READONLY && out);
    ++legacy_opens;
    return ESP_ERR_NVS_NOT_FOUND;
}

void runtime_log(const char *tag, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    fprintf(stderr, "%s: ", tag);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
}

bool qr_light_safe_off(void) { return true; }

static ctrl_link_t *usb;
static unsigned interrupt_chunk;
static qr_skill_set_t wake;

static int transmit(void *ctx, const char *data, size_t len)
{
    (void)ctx;
    // Exercise ctrl_link's partial-write handling on every large reply.
    size_t n = len > 61 ? 61 : len;
    return fwrite(data, 1, n, stdout) == n ? (int)n : -1;
}

static void feed(const char *frame)
{
    size_t left = strlen(frame);
    assert(left && frame[left - 1] == '\n');
    while (left) {
        size_t n = left > 64 ? 64 : left;
        ctrl_link_feed(usb, frame, n, (uint32_t)(e_now_us() / 1000));
        frame += n;
        left -= n;
    }
}

static void marker(const char *name)
{
    puts(name);
    assert(!fflush(stdout));
}

static void probe(e_probe_t point)
{
    if (point != E_COMPILE_CHUNK || !interrupt_chunk || --interrupt_chunk) return;
    // Re-enter RX and TX only. The real Client supplies a priority STOP,
    // and must receive its latch acknowledgement before compilation resumes.
    char request[CONTROL_REQUEST_MAX + 3];
    marker("!compile");
    assert(fgets(request, sizeof(request), stdin) && request[0] == '>');
    feed(request + 1);
    assert(engine_latched() && !engine_quiescent());
    assert(ctrl_link_transmit(usb, transmit, NULL));
    marker("!end");
}

static void dump_bytes(const char *data, size_t size)
{
    static const char digits[] = "0123456789abcdef";
    putchar(' ');
    for (size_t i = 0; i < size; ++i) {
        unsigned c = (unsigned char)data[i];
        putchar(digits[c >> 4]);
        putchar(digits[c & 15]);
    }
}

static void snapshot(bool acquire)
{
    if (acquire) {
        skill_registry_release(wake.snapshot);
        wake.snapshot = skill_registry_acquire();
        char tools[QR_TOOLS_MAX_BYTES + 1];
        assert(qr_skills_append(&wake, tools, sizeof(tools), QR_TOOLS_MAX_BYTES, false));
    }
    for (size_t i = 0; i < skill_snapshot_count(wake.snapshot); ++i) {
        const skill_view_t *v = skill_snapshot_at(wake.snapshot, i);
        printf("%s %d", v->manifest->name, skill_view_live(v));
        dump_bytes(v->source, v->size);
        for (unsigned j = 0; j < v->manifest->lib_count; ++j) {
            dump_bytes(v->libraries[j], v->library_sizes[j]);
        }
        putchar('\n');
    }
}

typedef struct {
    qr_skill_call_t call;
    char result[QR_SKILL_OUTPUT_CAP];
} invocation_t;

static void voice(void *ctx, uint32_t epoch)
{
    invocation_t *job = ctx;
    assert(engine_voice_epoch() == epoch);
    // No real light is attached. Leave the output callback unbound.
    qr_skill_invoke(&job->call, NULL, job->result, sizeof(job->result));
}

static bool voice_idle(void)
{
    e_lock();
    bool idle = !e_service.voice_job;
    e_unlock();
    return idle;
}

static void wait_for(bool (*ready)(void))
{
    uint64_t end = e_now_us() + 3000000;
    while (!ready()) {
        assert(e_now_us() < end);
        nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
    }
}

static void invoke(char *name)
{
    char *args = strchr(name, ' ');
    assert(args);
    *args++ = 0;
    args[strcspn(args, "\n")] = 0;
    invocation_t job = {0};
    if (!qr_skill_parse(&wake, name, args, &job.call)) {
        puts("{\"ok\":false,\"error\":\"invalid_call\"}");
    } else if (!engine_voice_submit(voice, &job)) {
        puts("{\"ok\":false,\"error\":\"unavailable\"}");
    } else {
        // Keep the wake reference and the borrowed context through retirement.
        wait_for(voice_idle);
        qr_skill_recheck(&job.call, job.result, sizeof(job.result));
        puts(job.result);
    }
}

int main(void)
{
#ifdef _WIN32
    assert(_setmode(_fileno(stdin), _O_BINARY) != -1);
    assert(_setmode(_fileno(stdout), _O_BINARY) != -1);
#endif
    nor_load();
    engine_host_probe = probe;
    s31_control_init();
    s31_runtime_init();
    bool ready = data_store_ready();
    assert(!engine_latched());
    skill_snapshot_t *boot = skill_registry_acquire();
    bool migrated = false;
    if (ready) assert(data_marked(DATA_QRP1_DONE, &migrated) == DATA_OK);
    printf("%zu %u %d %d %d %s\n", skill_snapshot_count(boot), legacy_opens, migrated,
           ready, data_store_volume_ready(), data_store_reason());
    nor_stats();
    skill_registry_release(boot);
    usb = calloc(1, ctrl_link_size());
    control_session_t *session = calloc(1, sizeof(*session));
    assert(usb && session && s31_usb_attach(usb, session, NULL));
    marker("!end");

    // '>' carries unmodified NDJSON including LF. Other opcodes are isolated
    // test controls, never supplied to the product command parser.
    char request[CONTROL_REQUEST_MAX + 3];
    while (fgets(request, sizeof(request), stdin)) {
        assert(strchr(request, '\n'));
        switch (*request) {
        case '>':
            feed(request + 1);
            while (ctrl_link_command(usb) || ctrl_link_transmit(usb, transmit, NULL)) {}
            break;
        case 'D': ctrl_link_disconnect(usb); break;
        case 'W': snapshot(true); break;
        case 'S': snapshot(false); break;
        case 'I': invoke(request + 1); break;
        case 'K': assert(!interrupt_chunk); interrupt_chunk = 2; break;
        case 'Q': {
            ctrl_link_disconnect(usb);
            skill_registry_release(wake.snapshot);
            engine_kill_all();
            wait_for(engine_quiescent);
            engine_host_shutdown();
            bool seeded;
            assert(ready == data_store_ready());
            if (ready) assert(data_marked(DATA_SEED_DONE, &seeded) == DATA_OK && seeded);
            else assert(!legacy_opens);
            nor_save();
            free(session);
            free(usb);
            marker("!end");
            return 0;
        }
        default: abort();
        }
        marker("!end");
    }
    return 2;
}

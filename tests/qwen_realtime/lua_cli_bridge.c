// SPDX-License-Identifier: Apache-2.0
#include "realtime_control.h"
#include <assert.h>
#include <stdio.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static const char *scripts;
static control_session_t sessions[CONTROL_WIFI + 1];
static bool locked, acquired;

static bool lock_workspace(void)
{
    assert(!locked && !acquired);
    locked = acquired = true;
    return true;
}

static void unlock_workspace(void)
{
    assert(locked);
    locked = false;
}

static const char *workspace(const char **root)
{
    assert(locked);
    *root = scripts;
    return qr_script_seed(scripts);
}

static bool send_line(void *ctx, const char *data, size_t len)
{
    (void)ctx;
    assert(!locked);
    acquired = false; // A coalesced request can acquire once for its own response.
    return fwrite(data, 1, len, stdout) == len;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 ||
        _setmode(_fileno(stdout), _O_BINARY) == -1) return 2;
#endif
    scripts = argv[1];
    const control_ops_t ops = {
        .device_code = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
        .workspace = workspace, .send = send_line,
        .lock = lock_workspace, .unlock = unlock_workspace
    };
    // Test-only header keeps adapter metadata separate from raw protocol bytes.
    char header[80], data[8192];
    while (fgets(header, sizeof(header), stdin)) {
        unsigned id, now, len;
        char op;
        if (sscanf(header, "%c %u %u %u", &op, &id, &now, &len) != 4 ||
            id > CONTROL_WIFI || len > sizeof(data) || fread(data, 1, len, stdin) != len) return 2;
        control_session_t *s = &sessions[id];
        if (op == 'O' || op == 'D') {
            control_close(s);
            if (control_open(s, (control_transport_t)id, op == 'O', &ops) != (op == 'O')) return 3;
            if (op == 'D' && control_feed(s, data, len, now)) return 4;
        } else if (op != 'F' || !control_feed(s, len ? data : NULL, len, now)) {
            return 5;
        }
        assert(!locked && !acquired);
        if (puts("") < 0 || fflush(stdout)) return 1;
    }
    return ferror(stdin) ? 1 : 0;
}

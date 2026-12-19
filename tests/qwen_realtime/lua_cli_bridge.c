// SPDX-License-Identifier: Apache-2.0
#include "realtime_lua_wire.h"
#include <stdio.h>
#include <string.h>

static const char *scripts;

static const char *workspace(const char **root)
{
    *root = scripts;
    return qr_script_seed(scripts);
}

static bool send_line(const char *line)
{
    return puts(line) >= 0;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    scripts = argv[1];
    lua_wire_t wire = {0};
    char line[LUA_WIRE_LINE + 2];
    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        lua_wire_line(&wire, line, workspace, send_line);
        // Mark the end of each batch, even for silently ignored input.
        if (puts("") < 0 || fflush(stdout)) return 1;
    }
    return ferror(stdin) ? 1 : 0;
}

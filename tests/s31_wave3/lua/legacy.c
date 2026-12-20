// SPDX-License-Identifier: Apache-2.0
#include "qr_lua.h"
#include <string.h>

int main(void)
{
    qr_lua_result_t out;
    const char script[] = "return tostring(require)";
    return qr_lua_run(script, sizeof(script) - 1, NULL, 0, false, &out) ||
           strcmp(out.text, "nil") || out.set_light;
}

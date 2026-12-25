// SPDX-License-Identifier: Apache-2.0
#include <assert.h>
#include <limits.h>
#include "lua.h"
#include "qr_wake_guard.h"

_Static_assert(sizeof(lua_Integer) > sizeof(int), "test requires wide Lua integers");

int main(void)
{
    // A premature cast can turn these inputs into a plausible in-range duration.
    const lua_Integer wrap = (lua_Integer)UINT_MAX + 1;
    assert(qr_guard_minutes(true, LUA_MAXINTEGER) == 480);
    assert(qr_guard_minutes(true, LUA_MININTEGER) == 5);
    assert(qr_guard_minutes(true, wrap + 60) == 480);
    assert(qr_guard_minutes(true, 60 - wrap) == 5);
    assert(qr_guard_minutes(false, LUA_MAXINTEGER) == 0);
    assert(qr_guard_minutes(false, LUA_MININTEGER) == 0);
    return 0;
}

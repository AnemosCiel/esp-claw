// SPDX-License-Identifier: Apache-2.0
#define _POSIX_C_SOURCE 200809L
#include <time.h>
time_t simulated_now;
#undef time
#define time(dest) simulated_now
#include "qr_lua.c"

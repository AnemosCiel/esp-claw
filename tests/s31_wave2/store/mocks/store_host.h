// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
void host_volume(const char *name);
void host_mount_fault(bool fault);
void host_fail_allocation(void);

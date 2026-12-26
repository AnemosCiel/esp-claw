// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "ctrl_link.h"

// Called once at boot. On success the workers own link until reset.
bool ctrl_usb_start(ctrl_link_t *link);
void ctrl_usb_post(unsigned session, const char *json);

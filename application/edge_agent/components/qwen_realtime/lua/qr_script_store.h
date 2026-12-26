// SPDX-License-Identifier: Apache-2.0
#pragma once

enum { QR_SCRIPT_MAX = 12288, QR_SCRIPT_NAME_MAX = 32 };
const char *qr_script_seed(void);
void qr_skills_registry_init(void);
const char *qr_script_check_name(const char *stem);

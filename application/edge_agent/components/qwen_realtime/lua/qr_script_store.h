// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>

// Storage only. The skill VM enforces its own lower execution limit.
enum { QR_SCRIPT_MAX = 12288, QR_SCRIPT_NAME_MAX = 32 };
typedef bool (*qr_script_visit_t)(bool library, const char *stem, void *ctx);

// root is the absolute DATA/scripts path from claw_paths. Production seeding
// is boot-only, following recovery. Only standalone host fixtures use local I/O.
// NULL on success, otherwise a static error code. No function replaces a file.
const char *qr_script_seed(const char *root);
#if defined(S31_WAVE3) && S31_WAVE3 == 1
// Boot only, after engine initialization, even when DATA is unavailable.
void qr_skills_registry_init(void);
#endif
const char *qr_script_check_name(const char *stem);
const char *qr_script_save(const char *root, bool library, const char *stem,
                           const char *source, size_t length);
// stem is borrowed during the callback only. Return false to stop enumeration.
const char *qr_script_list(const char *root, qr_script_visit_t visit, void *ctx);

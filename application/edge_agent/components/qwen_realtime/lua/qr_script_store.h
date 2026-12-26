// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>

// Storage only. The skill VM enforces its own lower execution limit.
enum { QR_SCRIPT_MAX = 12288, QR_SCRIPT_NAME_MAX = 32 };
typedef bool (*qr_script_visit_t)(bool library, const char *stem, void *ctx);

// root is the absolute DATA/scripts path from claw_paths. Production seeding
// is boot-only, following recovery. Only standalone host fixtures use local I/O.
// NULL on success, otherwise a static error code. Only complete, stale
// trusted skill pairs are replaced, atomically at boot.
const char *qr_script_seed(const char *root);
// Boot only, after engine initialization, even when DATA is unavailable.
void qr_skills_registry_init(void);
const char *qr_script_check_name(const char *stem);
const char *qr_script_save(const char *root, bool library, const char *stem,
                           const char *source, size_t length);
// stem is borrowed during the callback only. Return false to stop enumeration.
const char *qr_script_list(const char *root, qr_script_visit_t visit, void *ctx);

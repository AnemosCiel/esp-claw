// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

bool s31_utf8(const char *text, size_t len);

/**
 * Parse one immutable UTF-8 JSON span. len excludes any terminator. Only
 * space, tab, CR and LF are allowed around the value. All limits are inclusive.
 * Depth counts open arrays/objects (scalar root 0, empty object 1), capped at
 * 16. Nodes count the root and each value, including containers, excluding keys.
 * Reject NUL, malformed Unicode, duplicate decoded keys (case sensitive) and
 * non-finite numbers. Returns NULL on rejection or allocation failure.
 * Caller owns the result and releases it with cJSON_Delete().
 *
 * Task context only. Calls through this API serialize cJSON parsing. Do not
 * concurrently use raw cJSON parsers, GetErrorPtr, setlocale or change hooks.
 */
cJSON *s31_json_parse(const char *text, size_t len, size_t max_bytes,
                      unsigned max_depth, unsigned max_nodes);

/**
 * Same contract, but every number must be an unsigned decimal integer
 * literal of at most ten digits. Callers enforce field-specific ranges.
 * If provided, duplicate is set to false on entry and true only on a
 * duplicate-key rejection.
 */
cJSON *s31_json_parse_uint(const char *text, size_t len, size_t max_bytes,
                           unsigned max_depth, unsigned max_nodes, bool *duplicate);

#ifdef __cplusplus
}
#endif

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ctrl_link ctrl_link_t;

typedef struct {
    uint32_t internal_free, internal_min, internal_largest;
    uint32_t psram_free, psram_min;
    uint32_t dropped_frames, stalls, overflows, max_gap_ms;
} ctrl_metrics_t;

typedef void (*ctrl_metrics_fn)(ctrl_metrics_t *out);
// A short write consumes only its positive return value. Zero retries within
// the per-frame budget. A negative return invalidates the current session.
typedef int (*ctrl_write_fn)(void *ctx, const char *data, size_t len);

typedef struct {
    void *ctx;
    const char *device_code; // Immutable, 64 lower-case hexadecimal bytes.
    uint32_t (*epoch)(void);
    uint32_t (*kill)(void);
    bool (*quiescent)(void);
    void (*reset)(void *ctx);
    bool (*cli)(unsigned session, const char *line, size_t len);
    void (*closed)(unsigned session);
    // Command owner only. Write one business result object to out. Return a
    // fixed transport error or NULL. The command may be tokenized in place.
    const char *(*command)(void *ctx, unsigned session, uint32_t epoch, char *command, char *out, size_t cap);
    ctrl_metrics_fn metrics; // Optional on Host.
} ctrl_link_ops_t;

// Allocate once with calloc (PSRAM on target). The caller owns the memory and
// must join all workers before freeing it. One caller per role, concurrently.
size_t ctrl_link_size(void);
bool ctrl_link_init(ctrl_link_t *link, const ctrl_link_ops_t *ops);

// RX owner. Feed NULL/0 on idle polls. A physical disconnect invalidates the
// session and partial frame; the next ordinary command needs device.info.
void ctrl_link_feed(ctrl_link_t *link, const void *bytes, size_t len, uint32_t now_ms);
void ctrl_link_disconnect(ctrl_link_t *link);

// Command and TX owners respectively. Return true when work was consumed.
bool ctrl_link_command(ctrl_link_t *link);
bool ctrl_link_transmit(ctrl_link_t *link, ctrl_write_fn write, void *ctx);
unsigned ctrl_link_session(ctrl_link_t *link);
void ctrl_link_tx_line(ctrl_link_t *link, unsigned session, const char *line, ctrl_write_fn write, void *ctx);

// SPDX-License-Identifier: Apache-2.0
#include "ctrl_diag.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char *const labels[] = {
    "handshake", "disconnect", "command", "kill_all", "invalid_frame",
    "queue_full", "timeout", "tx_failed", "reply_dropped"
};

void ctrl_diag_init(ctrl_diag_t *d)
{
    d->next = 0;
    atomic_init(&d->version, 0);
    atomic_init(&d->lo, 0);
    atomic_init(&d->hi, 0);
    for (unsigned i = 0; i < CTRL_LOG_COUNT; ++i) {
        atomic_init(&d->ring[i].ms, 0);
        atomic_init(&d->ring[i].event, 0);
    }
}

void ctrl_diag_event(ctrl_diag_t *d, ctrl_event_t event, uint32_t now_ms)
{
    if (d->next == UINT64_MAX) return;
    // Single writer. Only aligned atomic loads and stores are needed.
    unsigned version = atomic_load(&d->version);
    atomic_store(&d->version, version + 1);
    unsigned i = d->next++ % CTRL_LOG_COUNT;
    atomic_store(&d->ring[i].ms, now_ms);
    atomic_store(&d->ring[i].event, (unsigned)event);
    atomic_store(&d->lo, (uint32_t)d->next);
    atomic_store(&d->hi, (uint32_t)(d->next >> 32));
    atomic_store(&d->version, version + 2);
}

static bool cursor(const char *p, uint64_t *value)
{
    *value = 0;
    if (!*p) return true;
    if (*p++ != ' ' || !*p) return false;
    for (; *p; ++p) {
        unsigned v = (unsigned)(*p - '0');
        if (v > 9 || *value > (UINT64_MAX - v) / 10) return false;
        *value = *value * 10 + v;
    }
    return true;
}

bool ctrl_diag_read(const ctrl_diag_t *d, const char *line, ctrl_metrics_fn metrics,
                    char *out, size_t cap)
{
    const char *args;
    if (!strncmp(line, "diag", 4) && (!line[4] || line[4] == ' ')) args = line + 4;
    else if (!strncmp(line, "monitor", 7) && (!line[7] || line[7] == ' ')) args = line + 7;
    else return false;

    uint64_t after;
    if (!cursor(args, &after)) {
        snprintf(out, cap, "{\"error\":\"invalid_cursor\"}");
        return true;
    }

    // Snapshot a page in a bounded number of attempts, never delaying RX.
    struct { unsigned ms, event; } page[16];
    uint64_t first, total, end, overflow;
    for (int tries = 0;; ++tries) {
        if (tries == 4) {
            snprintf(out, cap, "{\"error\":\"busy\"}");
            return true;
        }
        unsigned version = atomic_load(&d->version);
        if (version & 1) continue;
        total = (uint64_t)atomic_load(&d->hi) << 32 | atomic_load(&d->lo);
        overflow = total > CTRL_LOG_COUNT ? total - CTRL_LOG_COUNT : 0;
        first = after < overflow ? overflow : after;
        end = first < total && total - first > 16 ? first + 16 : total;
        for (uint64_t n = first; n < end; ++n) {
            unsigned i = n % CTRL_LOG_COUNT;
            page[n - first].ms = atomic_load(&d->ring[i].ms);
            page[n - first].event = atomic_load(&d->ring[i].event);
        }
        if (atomic_load(&d->version) == version) break;
    }
    if (after > total) {
        snprintf(out, cap, "{\"error\":\"invalid_cursor\"}");
        return true;
    }

    ctrl_metrics_t m = {0};
    if (metrics) metrics(&m);
    int len = snprintf(out, cap,
        "{\"cursor\":\"%" PRIu64 "\",\"more\":%s,\"overflow\":%" PRIu64 ",\"lost\":%" PRIu64
        ",\"heap\":{\"internal_free\":%" PRIu32 ",\"internal_min\":%" PRIu32
        ",\"internal_largest\":%" PRIu32 ",\"psram_free\":%" PRIu32 ",\"psram_min\":%" PRIu32 "}"
        ",\"audio\":{\"dropped_frames\":%" PRIu32 ",\"stalls\":%" PRIu32
        ",\"overflows\":%" PRIu32 ",\"max_gap_ms\":%" PRIu32 "},\"events\":[",
        end, end < total ? "true" : "false", overflow, first - after,
        m.internal_free, m.internal_min, m.internal_largest, m.psram_free, m.psram_min,
        m.dropped_frames, m.stalls, m.overflows, m.max_gap_ms);
    if (len < 0 || (size_t)len >= cap) goto large;
    size_t used = (size_t)len;
    for (uint64_t n = first; n < end; ++n) {
        len = snprintf(out + used, cap - used,
                       "%s{\"seq\":\"%" PRIu64 "\",\"ms\":%u,\"event\":\"%s\"}",
                       n == first ? "" : ",", n + 1, page[n - first].ms, labels[page[n - first].event]);
        if (len < 0 || (size_t)len >= cap - used) goto large;
        used += (size_t)len;
    }
    if (cap - used < 3) goto large;
    memcpy(out + used, "]}", 3);
    return true;
large:
    snprintf(out, cap, "{\"error\":\"response_too_large\"}");
    return true;
}

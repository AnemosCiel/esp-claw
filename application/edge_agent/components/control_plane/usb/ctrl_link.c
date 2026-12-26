// SPDX-License-Identifier: Apache-2.0
#include "ctrl_link.h"

#include <stdatomic.h>
#include <string.h>
#include "../diag/ctrl_diag.h"
#include "../wire/ctrl_wire.h"

// Each ring has exactly one producer and one consumer. A producer never
// overwrites an unread slot, including during session changes. Counters wrap
// modulo unsigned and every capacity is a power of two.
typedef struct {
    atomic_uint head, tail;
} queue_t;

typedef struct {
    unsigned session, upload;
    uint32_t epoch;
    ctrl_request_t request;
} job_t;

typedef struct {
    unsigned session;
    char data[256];
} ack_t;

// A hello supersedes every previous hello. Keep the newest stop ACK here
// too if the reserved FIFO is full, even if it is full of stale sessions.
typedef struct {
    atomic_uint version, session, consumed;
    atomic_uchar data[256];
} latest_t;

typedef struct {
    unsigned session;
    char data[CTRL_BODY_MAX + 2];
} result_t;

struct ctrl_link {
    ctrl_link_ops_t ops;
    ctrl_diag_t diag;
    // Single writers only (RX for session/upload, TX for failed).
    atomic_uint session, upload, failed;

    // RX. Decode in persistent scratch, not on ctrl_rx's 6 KiB stack.
    unsigned seen;
    bool authorized, idle;
    uint32_t last_ms;
    size_t used;
    char line[CTRL_LINE_MAX + 1];
    ctrl_request_t request;
    queue_t jobs, urgent, errors;
    job_t job[4];
    ack_t stop[4], error[8];
    latest_t hello, pending_stop;

    // Command worker owns upload state and normal replies.
    unsigned current_upload;
    uint32_t current_epoch;
    queue_t results;
    result_t result[2];

    // Only TX touches the writer and its line alignment.
    bool need_lf;
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void queue_init(queue_t *q)
{
    atomic_init(&q->head, 0);
    atomic_init(&q->tail, 0);
}

static bool full(queue_t *q, unsigned count)
{
    unsigned head = atomic_load(&q->head);
    return head - atomic_load(&q->tail) == count;
}

static bool empty(queue_t *q)
{
    return atomic_load(&q->head) == atomic_load(&q->tail);
}

static void publish(queue_t *q)
{
    atomic_store(&q->head, atomic_load(&q->head) + 1);
}

static void consume(queue_t *q)
{
    atomic_store(&q->tail, atomic_load(&q->tail) + 1);
}

static void latest_init(latest_t *m)
{
    atomic_init(&m->version, 0);
    atomic_init(&m->session, 0);
    atomic_init(&m->consumed, 0);
    for (size_t i = 0; i < COUNT(m->data); ++i) atomic_init(&m->data[i], 0);
}

static void replace(latest_t *m, unsigned session, const char *data)
{
    unsigned v = atomic_load(&m->version);
    atomic_store(&m->version, v + 1);
    atomic_store(&m->session, session);
    for (size_t i = 0;; ++i) {
        atomic_store(&m->data[i], (unsigned char)data[i]);
        if (!data[i]) break;
    }
    atomic_store(&m->version, v + 2);
}

static bool snapshot(latest_t *m, ack_t *ack)
{
    unsigned v = atomic_load(&m->version);
    if ((v & 1) || v == atomic_load(&m->consumed)) return false;
    ack->session = atomic_load(&m->session);
    for (size_t i = 0; i < COUNT(ack->data); ++i) {
        ack->data[i] = (char)atomic_load(&m->data[i]);
        if (!ack->data[i]) break;
    }
    if (v != atomic_load(&m->version)) return false;
    atomic_store(&m->consumed, v);
    return true;
}

size_t ctrl_link_size(void)
{
    return sizeof(ctrl_link_t);
}

bool ctrl_link_init(ctrl_link_t *l, const ctrl_link_ops_t *ops)
{
    if (!l || !ops || !ops->device_code || strlen(ops->device_code) != 64 ||
        strspn(ops->device_code, "0123456789abcdef") != 64 ||
        !ops->epoch || !ops->kill || !ops->quiescent || !ops->reset || !ops->command) return false;
    memset(l, 0, sizeof(*l));
    l->ops = *ops;
    atomic_init(&l->session, 1);
    atomic_init(&l->upload, 1);
    atomic_init(&l->failed, 0);
    l->seen = 1;
    l->idle = true;
    queue_init(&l->jobs);
    queue_init(&l->urgent);
    latest_init(&l->hello);
    latest_init(&l->pending_stop);
    queue_init(&l->errors);
    queue_init(&l->results);
    ctrl_diag_init(&l->diag);
    return true;
}

static void log_event(ctrl_link_t *l, ctrl_event_t event)
{
    ctrl_diag_event(&l->diag, event, l->last_ms);
}

static bool live(ctrl_link_t *l, unsigned session)
{
    return session == atomic_load(&l->session) && session != atomic_load(&l->failed);
}

static void expire_upload(ctrl_link_t *l)
{
    atomic_store(&l->upload, atomic_load(&l->upload) + 1);
}

static void reset_rx(ctrl_link_t *l)
{
    if (l->ops.closed) l->ops.closed(l->seen);
    ++l->seen;
    if (l->seen == atomic_load(&l->failed)) ++l->seen;
    atomic_store(&l->session, l->seen);
    l->authorized = false;
    l->used = 0;
    l->idle = true;
    expire_upload(l);
}

void ctrl_link_disconnect(ctrl_link_t *l)
{
    reset_rx(l);
    log_event(l, CTRL_DISCONNECTED);
}

// RX never formats user text or calls stdio. Only validated IDs (<=48),
// the device code (64 hex) and fixed protocol literals enter small replies.
static void prefix(char *out, const char *id)
{
    strcpy(out, "{\"v\":1,\"request_id\":");
    if (*id) {
        strcat(out, "\"");
        strcat(out, id);
        strcat(out, "\"");
    } else {
        strcat(out, "null");
    }
}

static void failure(char *out, const char *id, const char *error)
{
    prefix(out, id);
    strcat(out, ",\"ok\":false,\"error\":{\"code\":\"");
    strcat(out, error);
    strcat(out, "\",\"message\":\"");
    strcat(out, error);
    strcat(out, "\"}}\n");
}

static void reject(ctrl_link_t *l, const char *error)
{
    expire_upload(l);
    log_event(l, !strcmp(error, "BUSY") ? CTRL_BUSY : CTRL_REJECTED);
    if (full(&l->errors, COUNT(l->error))) {
        log_event(l, CTRL_REPLY_DROPPED);
        return;
    }
    ack_t *ack = &l->error[atomic_load(&l->errors.head) % COUNT(l->error)];
    ack->session = l->seen;
    failure(ack->data, l->request.id, error);
    publish(&l->errors);
}

static void stop(ctrl_link_t *l)
{
    // Latch and notify safety before doing anything involving replies or
    // diagnostics. This runs even if all queues are full or no hello arrived.
    uint32_t epoch = l->ops.kill();
    log_event(l, CTRL_STOP);
    ack_t fallback;
    bool overflow = full(&l->urgent, COUNT(l->stop));
    ack_t *ack = overflow ? &fallback : &l->stop[atomic_load(&l->urgent.head) % COUNT(l->stop)];
    ack->session = l->seen;
    char *out = ack->data;
    prefix(out, l->request.id);
    strcat(out, ",\"ok\":true,\"result\":");
    if (epoch <= 1) strcat(out, "{\"error\":\"engine_unavailable\"}}\n");
    else strcat(out, l->ops.quiescent() ? "{\"latched\":true,\"quiescent\":true}}\n"
                                        : "{\"latched\":true,\"quiescent\":false}}\n");
    if (overflow) {
        if (atomic_load(&l->pending_stop.version) != atomic_load(&l->pending_stop.consumed))
            log_event(l, CTRL_REPLY_DROPPED);
        replace(&l->pending_stop, l->seen, out);
    } else {
        publish(&l->urgent);
    }
}

static void handshake(ctrl_link_t *l)
{
    reset_rx(l);
    char out[256];
    prefix(out, l->request.id);
    strcat(out, ",\"ok\":true,\"result\":{\"phase\":\"local\",\"firmware\":\"esp-claw\",\"code\":\"");
    strcat(out, l->ops.device_code);
    strcat(out, "\"}}\n");
    l->authorized = true;
    log_event(l, CTRL_CONNECTED);
    replace(&l->hello, l->seen, out);
}

static void receive(ctrl_link_t *l)
{
    if (l->ops.cli && l->used <= CTRL_LINE_MAX) {
        l->line[l->used] = 0;
        if (l->ops.cli(l->seen, l->line, l->used)) return;
    }
    const char *error = ctrl_wire_decode(l->line, l->used, &l->request);
    const char *cmd = l->request.command;
    if (error) {
        reject(l, error);
        return;
    }
    if (!strcmp(cmd, "kill-all") || !strcmp(cmd, "all stop")) {
        stop(l);
        return;
    }
    if (!*cmd) {
        handshake(l);
        return;
    }
    if (!l->authorized || full(&l->jobs, COUNT(l->job))) {
        reject(l, l->authorized ? "BUSY" : "HANDSHAKE_REQUIRED");
        return;
    }

    job_t *job = &l->job[atomic_load(&l->jobs.head) % COUNT(l->job)];
    job->session = l->seen;
    job->epoch = l->ops.epoch();
    job->upload = atomic_load(&l->upload);
    job->request = l->request;
    publish(&l->jobs);
    // A monitor must be able to catch up without producing its own events.
    if (strncmp(cmd, "diag", 4) && strncmp(cmd, "monitor", 7)) log_event(l, CTRL_REQUEST);
}

void ctrl_link_feed(ctrl_link_t *l, const void *bytes, size_t len, uint32_t now_ms)
{
    const char *p = bytes;
    if (!l || (!p && len)) return;
    if (!l->idle && now_ms - l->last_ms >= 10000) {
        l->last_ms = now_ms;
        l->used = 0;
        l->idle = true;
        expire_upload(l);
        log_event(l, CTRL_TIMEOUT);
    }
    for (;;) {
        if (l->seen == atomic_load(&l->failed)) {
            reset_rx(l);
            log_event(l, CTRL_TX_FAILED);
        }
        if (!len) break;
        l->last_ms = now_ms;
        l->idle = false;
        const char *lf = memchr(p, '\n', len);
        size_t n = lf ? (size_t)(lf - p) : len;
        // Saturate at max+1 and drain through LF. Never accept a suffix
        // of an oversized line as a fresh command.
        if (l->used <= CTRL_LINE_MAX && n <= CTRL_LINE_MAX - l->used) {
            memcpy(l->line + l->used, p, n);
            l->used += n;
        } else {
            l->used = CTRL_LINE_MAX + 1;
        }
        if (!lf) break;
        if (l->used) receive(l);
        l->used = 0;
        p = lf + 1;
        len -= n + 1;
    }
}

static void sync_upload(ctrl_link_t *l)
{
    unsigned upload = atomic_load(&l->upload);
    uint32_t epoch = l->ops.epoch();
    if (l->current_upload != upload || l->current_epoch != epoch) {
        l->ops.reset(l->ops.ctx);
        l->current_upload = upload;
        l->current_epoch = epoch;
    }
}

static void execute(ctrl_link_t *l, job_t *job, char *out)
{
    ctrl_request_t *req = &job->request;
    prefix(out, req->id);
    strcat(out, ",\"ok\":true,\"result\":");
    char *body = out + strlen(out);
    size_t cap = CTRL_BODY_MAX - (size_t)(body - out);
    const char *error = NULL;
    *body = 0;
    if (job->epoch != l->ops.epoch()) {
        strcpy(body, "{\"error\":\"stopped\"}");
    } else if (!ctrl_diag_read(&l->diag, req->command, l->ops.metrics, body, cap)) {
        error = l->ops.command(l->ops.ctx, job->session, job->epoch, req->command, body, cap);
    }
    const char *end = memchr(body, 0, cap);
    if (!error && (!end || end == body || end[-1] != '}')) error = "RESPONSE_TOO_LARGE";
    if (!error && (*body != '{' || strpbrk(body, "\r\n"))) error = "INVALID_RESPONSE";
    if (error) {
        l->ops.reset(l->ops.ctx);
        size_t n = strspn(error, "ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789");
        failure(out, req->id, n && n <= 48 && !error[n] ? error : "INTERNAL_ERROR");
    } else {
        strcat(body, "}\n");
    }
}

bool ctrl_link_command(ctrl_link_t *l)
{
    // Expire even when a backed-up TX ring prevents command dispatch.
    sync_upload(l);
    if (empty(&l->jobs)) return false;
    job_t *job = &l->job[atomic_load(&l->jobs.tail) % COUNT(l->job)];
    if (live(l, job->session)) {
        if (full(&l->results, COUNT(l->result))) return false;
        result_t *reply = &l->result[atomic_load(&l->results.head) % COUNT(l->result)];
        reply->session = job->session;
        sync_upload(l);
        if (live(l, job->session)) {
            // Expired jobs may still be ordinary, valid commands. Isolate
            // their upload context so delayed begin/data cannot resurrect
            // an upload, even if the whole sequence predated the timeout.
            execute(l, job, reply->data);
            if (job->upload != atomic_load(&l->upload)) l->ops.reset(l->ops.ctx);
            if (live(l, job->session)) publish(&l->results);
        }
    }
    consume(&l->jobs);
    return true;
}

static bool send_frame(ctrl_link_t *l, unsigned session, const char *data,
                       ctrl_write_fn write, void *ctx)
{
    size_t remaining = strlen(data);
    unsigned stalls = 0;
    while (remaining) {
        if (!live(l, session)) return false;
        size_t len = remaining > 256 ? 256 : remaining;
        int sent = write(ctx, data, len);
        if (sent < 0 || (size_t)sent > len) return false;
        if (!sent) {
            if (++stalls == 3) return false;
            continue;
        }
        remaining -= (size_t)sent;
        data += sent;
    }
    return true;
}

bool ctrl_link_transmit(ctrl_link_t *l, ctrl_write_fn write, void *ctx)
{
    if (!write) return false;
    queue_t *q = NULL;
    unsigned session;
    const char *data;
    ack_t pending;
    if (!empty(&l->urgent)) {
        q = &l->urgent;
        ack_t *ack = &l->stop[atomic_load(&q->tail) % COUNT(l->stop)];
        session = ack->session;
        data = ack->data;
    } else if (snapshot(&l->pending_stop, &pending) || snapshot(&l->hello, &pending)) {
        session = pending.session;
        data = pending.data;
    } else if (!empty(&l->errors)) {
        q = &l->errors;
        ack_t *ack = &l->error[atomic_load(&q->tail) % COUNT(l->error)];
        session = ack->session;
        data = ack->data;
    } else if (!empty(&l->results)) {
        q = &l->results;
        result_t *reply = &l->result[atomic_load(&q->tail) % COUNT(l->result)];
        session = reply->session;
        data = reply->data;
    } else {
        return false;
    }

    ctrl_link_tx_line(l, session, data, write, ctx);
    if (q) consume(q);
    return true;
}

unsigned ctrl_link_session(ctrl_link_t *l) { return atomic_load(&l->session); }

void ctrl_link_tx_line(ctrl_link_t *l, unsigned session, const char *data, ctrl_write_fn write, void *ctx)
{
    if (live(l, session)) {
        bool ok = (!l->need_lf || send_frame(l, session, "\n", write, ctx)) &&
                  send_frame(l, session, data, write, ctx);
        l->need_lf = !ok;
        if (!ok) {
            // An old, slow write may fail after RX has already accepted a
            // new hello. Never close the later session in that case.
            atomic_store(&l->failed, session);
        }
    }
}

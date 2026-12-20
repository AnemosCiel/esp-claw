// SPDX-License-Identifier: Apache-2.0
#include "qr_voice_job.h"

#include <stdlib.h>
#include <string.h>
#include "qr_light.h"
#include "qr_retry.h"
#ifdef QR_SCRIPT_SKILLS
#include "engine.h"
#endif
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "mbedtls/platform_util.h"
#endif

typedef struct {
    qr_tool_batch_t batch;
#if defined(S31_WAVE3) && S31_WAVE3 == 1
    skill_snapshot_t *snapshot;
    unsigned running; // Only the serial VM worker and its synchronous guard.
#endif
    char results[QR_CALL_LIMIT][QR_RESULT_CAP];
    char reply[QR_REPLY_CAP];
} voice_payload_t;

// Atomic control stays in internal RAM. Only the bounded snapshot and JSON
// buffers live in PSRAM. A cancelled worker can only touch its own snapshot.
struct qr_voice_job {
    qr_voice_lane_t *lane;
    atomic_uint refs;
    atomic_int state;
    uint32_t epoch;
    int64_t deadline_us;
    int64_t resume_us;
    bool light_ok;
    unsigned sent;
    voice_payload_t *payload;
};

enum { RUNNING, READY, QUEUED, PAUSED, RESUMING, SENT, DROPPED };

void qr_voice_init(qr_voice_lane_t *lane, const atomic_int *fault, const atomic_uint *packets,
                   int64_t (*now_us)(void))
{
    atomic_init(&lane->active, NULL);
    atomic_init(&lane->tx, NULL);
    lane->fault = fault;
    lane->packets = packets;
    lane->now_us = now_us;
}

uint32_t qr_voice_epoch(void)
{
#ifdef QR_SCRIPT_SKILLS
    return engine_epoch();
#else
    return 1; // Compatibility build has no script engine.
#endif
}

static bool valid_epoch(uint32_t epoch)
{
#ifdef QR_SCRIPT_SKILLS
    return engine_epoch_valid(epoch);
#else
    return epoch == 1;
#endif
}

static bool current(const qr_voice_job_t *job)
{
    const qr_voice_lane_t *lane = job->lane;
    return lane->now_us() < job->deadline_us && valid_epoch(job->epoch) &&
           atomic_load(lane->fault) == NET_OK && atomic_load(&lane->active) == job;
}

static void release(qr_voice_job_t *job)
{
    if (!job || atomic_fetch_sub(&job->refs, 1) != 1) return;
#if defined(S31_WAVE3) && S31_WAVE3 == 1
    skill_registry_release(job->payload->snapshot);
#endif
#ifdef ESP_PLATFORM
    mbedtls_platform_zeroize(job->payload, sizeof(*job->payload));
#endif
    free(job->payload);
    free(job);
}

void qr_voice_cancel(qr_voice_lane_t *lane)
{
    // RX never borrows a TX/VM pointer. Outstanding references prevent ABA
    // even when a new socket immediately reuses the same service and fault slot.
    release(atomic_exchange(&lane->active, NULL));
    release(atomic_exchange(&lane->tx, NULL));
}

// Synchronous on the single voice worker (single TX task in compatibility
// builds). That task owns a job reference until all RMT work has finished.
static qr_voice_job_t *executing;

static bool light_current(bool before_submit)
{
    qr_voice_job_t *job = executing;
    if (!job || (before_submit && atomic_load(job->lane->packets)) || !current(job)) return false;
#ifdef QR_SCRIPT_SKILLS
    if (engine_voice_epoch() != job->epoch) return false;
#endif
#if defined(S31_WAVE3) && S31_WAVE3 == 1
    const qr_call_t *call = &job->payload->batch.calls[job->payload->running];
    if (call->kind == QR_SKILL && !qr_skill_live(&call->skill)) return false;
#endif
    return true;
}

static bool guarded_light(uint8_t red, uint8_t green, uint8_t blue)
{
    return light_current(true) && qr_light_set_guarded(red, green, blue, light_current);
}

#ifdef QR_SCRIPT_SKILLS
static void execute(void *ctx, uint32_t epoch)
{
    qr_voice_job_t *job = ctx;
    voice_payload_t *p = job->payload;
    bool valid = epoch == job->epoch && epoch == engine_voice_epoch() && current(job);
    executing = job;
    job->light_ok = true;
    for (unsigned i = 0; valid && i < p->batch.count; ++i) {
#if defined(S31_WAVE3) && S31_WAVE3 == 1
        p->running = i;
#endif
        job->light_ok &= qr_tool_run(&p->batch.calls[i], p->batch.authorized,
                                     guarded_light, p->results[i]);
        valid = current(job);
    }
    executing = NULL;
    atomic_store(&job->state, valid ? READY : DROPPED);
    release(job);
}
#endif

qr_voice_state_t qr_voice_submit(qr_voice_lane_t *lane, qr_session_t *s,
                                 uint32_t epoch, int64_t deadline_us)
{
    if (atomic_load(&lane->active) || !valid_epoch(epoch) || atomic_load(lane->fault) != NET_OK ||
        lane->now_us() >= deadline_us) return QR_VOICE_STALE;
#ifdef ESP_PLATFORM
    qr_voice_job_t *job = heap_caps_calloc(1, sizeof(*job), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (job) job->payload = heap_caps_calloc(1, sizeof(*job->payload), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    qr_voice_job_t *job = calloc(1, sizeof(*job));
    if (job) job->payload = calloc(1, sizeof(*job->payload));
#endif
    if (!job || !job->payload) {
        free(job);
        return QR_VOICE_ALLOC;
    }
    atomic_init(&job->refs, 1);
    atomic_init(&job->state, RUNNING);
    if (!qr_tools_take(s, &job->payload->batch)) {
        release(job);
        return QR_VOICE_STALE;
    }
#if defined(S31_WAVE3) && S31_WAVE3 == 1
    // RX may retire a socket and the entire wake before the VM or TX
    // returns. The last owner drops this reference, including on cancellation.
    job->payload->snapshot = s->skills.snapshot;
    skill_registry_retain(job->payload->snapshot);
#endif
    job->lane = lane;
    job->epoch = epoch;
    job->deadline_us = deadline_us;
    s->voice_pending = true;
    atomic_store(&lane->active, job);
#ifdef QR_SCRIPT_SKILLS
    atomic_fetch_add(&job->refs, 1);
    if (engine_voice_submit_at(epoch, execute, job)) return QR_VOICE_PENDING;
    release(job); // Admission refused. RX still owns the job.
    // A live busy lane returns one failure per ID. Kill/arm and stale turns
    // are discarded by poll, never converted into a fresh admission.
    for (unsigned i = 0; i < job->payload->batch.count; ++i) {
        strcpy(job->payload->results[i], "{\"ok\":false,\"error\":\"voice_busy\"}");
    }
#endif
    atomic_store(&job->state, READY);
    return QR_VOICE_PENDING;
}

bool qr_voice_holds(const qr_voice_lane_t *lane)
{
    qr_voice_job_t *job = atomic_load(&lane->active); // RX owns the reference.
    return job && atomic_load(&job->state) >= QUEUED;
}

qr_voice_state_t qr_voice_poll(qr_voice_lane_t *lane, qr_session_t *s, int64_t arrival_us)
{
    qr_voice_job_t *job = atomic_load(&lane->active);
    if (!job) return QR_VOICE_IDLE;
    int state = atomic_load(&job->state);
    if (!s->voice_pending || !current(job) || state == DROPPED) {
        qr_voice_cancel(lane);
        s->voice_pending = false;
        return QR_VOICE_STALE;
    }
    if ((state == READY || state == PAUSED) && !atomic_load(lane->packets)) {
        atomic_store(&job->state, QUEUED);
        atomic_fetch_add(&job->refs, 1);
        atomic_store(&lane->tx, job);
    } else if ((state == SENT && !arrival_us) ||
               ((state == RESUMING || state == SENT) && arrival_us >= job->resume_us)) {
        // The final send can still be returning when the peer responds.
        // TX owns its own reference and is joined before socket replacement.
        s->voice_pending = false;
        s->awaiting_reply = true;
        s->followup.light_ok = job->light_ok;
        release(atomic_exchange(&lane->active, NULL));
        return QR_VOICE_RESUMED;
    }
    return QR_VOICE_PENDING;
}

bool qr_voice_transmit(qr_voice_lane_t *lane, bool (*send)(void *, const char *, size_t), void *ctx)
{
    if (atomic_load(lane->packets)) return true;
    qr_voice_job_t *job = atomic_exchange(&lane->tx, NULL);
    if (!job) return true;
    voice_payload_t *p = job->payload;
    bool ok = true;
#ifndef QR_SCRIPT_SKILLS
    if (!job->sent) job->light_ok = true;
#endif
    // Give queued VAD/cancellation priority between writes. RX requeues
    // the same reference after parsing. Never repeat an acknowledged ID.
    for (; job->sent < p->batch.count; ++job->sent) {
        unsigned i = job->sent;
        if (!current(job)) goto done;
        if (atomic_load(lane->packets)) {
            atomic_store(&job->state, PAUSED);
            goto done;
        }
#ifndef QR_SCRIPT_SKILLS
        // Non-S31 builds expose only the fixed, non-VM light command.
        executing = job;
        job->light_ok &= qr_tool_run(&p->batch.calls[i], false, guarded_light, p->results[i]);
        executing = NULL;
#endif
        size_t len = qr_tool_encode(&p->batch.calls[i], p->results[i], p->reply, sizeof(p->reply));
        if (!current(job)) goto done;
#if defined(S31_WAVE3) && S31_WAVE3 == 1
        // Deletion can race execution, queueing, a paused write or encoding.
        // Refresh a stale catalog or replace a stale success, never rerun Lua.
        qr_call_t *call = &p->batch.calls[i];
        if (call->kind == QR_SKILL && qr_skill_recheck(&call->skill, p->results[i], QR_RESULT_CAP)) {
            len = qr_tool_encode(call, p->results[i], p->reply, sizeof(p->reply));
            if (!current(job)) goto done;
            if (!qr_skill_live(&call->skill)) {
                len = qr_tool_encode(call, "{\"ok\":false,\"error\":\"skill_revoked\"}",
                                     p->reply, sizeof(p->reply));
            }
        }
        if (atomic_load(lane->packets)) {
            atomic_store(&job->state, PAUSED);
            goto done;
        }
#endif
        if (!len || !send(ctx, p->reply, len)) {
            ok = false;
            goto done;
        }
    }
    if (current(job)) {
        if (atomic_load(lane->packets)) {
            atomic_store(&job->state, PAUSED);
            goto done;
        }
        static const char resume[] = "{\"type\":\"response.create\"}";
        job->resume_us = lane->now_us();
        atomic_store(&job->state, RESUMING);
        ok = send(ctx, resume, sizeof(resume) - 1);
        if (ok) atomic_store(&job->state, SENT);
    }
done:
    if (!ok) atomic_store(&job->state, DROPPED);
    release(job);
    return ok;
}

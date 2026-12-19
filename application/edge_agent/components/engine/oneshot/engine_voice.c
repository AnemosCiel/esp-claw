// SPDX-License-Identifier: Apache-2.0
#include "engine_internal.h"

bool engine_voice_submit(engine_voice_job_t job, void *ctx)
{
    return engine_voice_submit_at(engine_epoch(), job, ctx);
}

bool engine_voice_submit_at(uint32_t epoch, engine_voice_job_t job, void *ctx)
{
    if (!job) return false;
    e_lock();
    bool accepted = engine_epoch_valid(epoch) && !e_service.voice_job;
    if (accepted) {
        e_service.voice_epoch = epoch;
        e_service.voice_ctx = ctx;
        e_service.voice_job = job;
    }
    e_unlock();
    if (accepted) e_notify(E_VOICE);
    return accepted;
}

uint32_t engine_voice_epoch(void)
{
    if (engine_epoch() <= 1 || !e_voice_owner()) return 0;
    return e_service.voice_epoch;
}

void e_voice_step(void)
{
    e_lock();
    engine_voice_job_t job = e_service.voice_job;
    void *ctx = e_service.voice_ctx;
    uint32_t epoch = e_service.voice_epoch;
    e_unlock();
    if (!job) return;
    // An accepted context must also be released on cancellation. The callback
    // observes its original epoch, never a refreshed post-arm generation.
    job(ctx, epoch);
    e_lock();
    e_service.voice_ctx = NULL;
    e_service.voice_epoch = 0;
    e_service.voice_job = NULL;
    e_unlock();
}

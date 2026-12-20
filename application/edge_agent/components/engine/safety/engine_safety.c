// SPDX-License-Identifier: Apache-2.0
#include "engine_internal.h"

e_service_t e_service;

bool engine_init(const engine_config_t *cfg)
{
    static atomic_flag once = ATOMIC_FLAG_INIT;
    if (!cfg || !cfg->safe_outputs || atomic_flag_test_and_set(&once)) return false;
    e_service.cfg = *cfg;
    if (!e_workers_start()) {
        // Startup has no live workers. A missing watchdog must never turn
        // into an unmonitored scheduler, even if an arm request arrives.
        bool safe = cfg->safe_outputs();
        e_lock();
        e_service.watchdog_fault = true;
        if (safe) e_service.safe_phase = 1;
        atomic_store(&e_service.phase, 1);
        e_unlock();
        return false;
    }
    atomic_store(&e_service.phase, 2);
    return true;
}

uint32_t engine_epoch(void)
{
    return atomic_load(&e_service.phase);
}

bool engine_epoch_valid(uint32_t epoch)
{
    return epoch && !(epoch & 1u) && epoch == engine_epoch();
}

bool engine_latched(void)
{
    return !engine_epoch_valid(engine_epoch());
}

bool engine_output_begin(uint32_t epoch)
{
    e_lock();
    bool allowed = engine_epoch_valid(epoch) && !e_service.output_active;
    if (allowed) e_service.output_active = true;
    e_unlock();
    return allowed;
}

void engine_output_end(void)
{
    e_lock();
    e_service.output_active = false;
    bool notify = engine_latched();
    e_unlock();
    if (notify) e_notify(E_SAFETY);
}

static uint32_t latch_locked(void)
{
    uint32_t phase = engine_epoch();
    // Never wrap a stale admission token back into use.
    if (phase > 1 && phase != UINT32_MAX) {
        phase += (phase & 1u) ? 2u : 1u;
        atomic_store(&e_service.phase, phase);
    }
    return phase;
}

uint32_t engine_kill_all(void)
{
    e_lock();
    uint32_t phase = latch_locked();
    e_unlock();
    if (phase > 1) e_notify(E_SAFETY);
    return phase;
}

void e_watchdog_fault(void)
{
    e_lock();
    e_service.watchdog_fault = true;
    latch_locked();
    e_unlock();
    e_notify(E_SAFETY);
}

// Return true to retry after a bounded delay. When an earlier peripheral
// writer is still in flight its end() notification performs the wake-up.
bool e_safety_step(void)
{
    e_lock();
    uint32_t phase = engine_epoch();
    bool needed = (phase & 1u) && phase != e_service.safe_phase && !e_service.output_active;
    e_unlock();
    if (!needed) return false;
    bool safe = e_service.cfg.safe_outputs();
    e_lock();
    if (safe && phase == engine_epoch()) e_service.safe_phase = phase;
    e_unlock();
    return !safe;
}

bool e_quiet_locked(void)
{
    uint32_t phase = engine_epoch();
    if (!(phase & 1u) || phase != e_service.safe_phase || e_service.output_active ||
        e_service.voice_job || e_service.compiling) return false;
    for (unsigned i = 0; i < ENGINE_LANES; ++i) {
        if (e_active(&e_service.lanes[i])) return false;
    }
    return true;
}

bool engine_quiescent(void)
{
    e_lock();
    bool quiet = e_quiet_locked();
    e_unlock();
    return quiet;
}

bool engine_arm(void)
{
    return engine_arm_at(engine_epoch());
}

bool engine_arm_at(uint32_t epoch)
{
    e_lock();
    uint32_t phase = engine_epoch();
    bool ok = epoch == phase && e_quiet_locked() && !e_service.watchdog_fault && phase != UINT32_MAX;
    if (ok) atomic_store(&e_service.phase, phase + 1);
    e_unlock();
    return ok;
}

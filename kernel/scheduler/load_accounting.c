#include "kernel/scheduler/load_accounting.h"

#include <stddef.h>

#include "micros/platform_info.h"
#include "micros/pm.h"
#if defined(__riscv)
#include "kernel/smp/smp_runtime.h"
#endif

static struct load_accounting_state load_runtime_state;

static void load_zero_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t i = 0U;

#if defined(__has_builtin) && __has_builtin(__builtin_memcpy_inline) \
    && __has_builtin(__builtin_assume_aligned)
    if (((uintptr_t)bytes & 7U) == 0U) {
        static const uint64_t zero = 0U;

        while (size - i >= 8U) {
            __builtin_memcpy_inline(
                (uint64_t *)__builtin_assume_aligned(bytes + i, 8U), &zero, 8U
            );
            i += 8U;
        }
    }
#endif
    for (; i < size; ++i) {
        *(volatile uint8_t *)(bytes + i) = 0U;
    }
}

static uint64_t load_ticks_to_ns(uint64_t ticks)
{
    return platform_ticks_to_ns(ticks);
}

/* Q32.32 integer alpha = round((1 - exp(-0.1 / T)) * 2^32) for 100 ms cadence.
 * Keeps steady-state rounding deadzone < 0.07 LSB of exported Q16.16. */
#define LOAD_ALPHA_1M_Q32 UINT64_C(7152317)
#define LOAD_ALPHA_5M_Q32 UINT64_C(1431417)
#define LOAD_ALPHA_15M_Q32 UINT64_C(477192)

static uint64_t load_ewma_step_q32(uint64_t prev_q32, uint32_t runnable, uint64_t alpha_q32)
{
    uint64_t target_q32 = (uint64_t)runnable << 32;
    uint64_t diff = target_q32 >= prev_q32 ? (target_q32 - prev_q32) : (prev_q32 - target_q32);
    uint64_t delta = (diff >> 32) * alpha_q32
        + (((diff & UINT64_C(0xffffffff)) * alpha_q32 + (UINT64_C(1) << 31)) >> 32);

    if (target_q32 >= prev_q32) {
        return UINT64_MAX - prev_q32 < delta ? UINT64_MAX : prev_q32 + delta;
    }
    return delta >= prev_q32 ? 0 : prev_q32 - delta;
}

static uint32_t load_q32_to_q16(uint64_t val_q32)
{
    uint64_t rounded = (val_q32 + (UINT64_C(1) << 15)) >> 16;

    return rounded > UINT32_MAX ? UINT32_MAX : (uint32_t)rounded;
}

struct load_accounting_state *load_accounting_runtime_state(void)
{
    return &load_runtime_state;
}

void load_accounting_initialize(
    struct load_accounting_state *state,
    uint64_t boot_counter,
    uint64_t sample_interval_ticks
)
{
    if (state == NULL) {
        return;
    }
    load_zero_bytes(state, sizeof(*state));
    state->initialized = true;
    state->boot_counter = boot_counter;
    state->last_sample_counter = boot_counter;
    state->sample_interval_ticks = sample_interval_ticks == 0
        ? platform_ns_to_ticks_ceil(UINT64_C(100000000))
        : sample_interval_ticks;
}

uint32_t load_accounting_count_runnable(
    const struct micros_kernel_objects *objects
)
{
    uint32_t total = 0;

    if (objects == NULL) {
        return 0;
    }
    for (size_t i = 0; i < HART_CAPACITY; ++i) {
        if (objects->harts[i].slot_state == KERNEL_OBJECT_SLOT_LIVE) {
            total += objects->harts[i].ready_count;
        }
    }
    return total;
}

void load_accounting_record_sample(
    struct load_accounting_state *state,
    uint32_t runnable,
    uint64_t sample_counter
)
{
    uint16_t clamped;

    if (state == NULL || !state->initialized) {
        return;
    }
    clamped = runnable > UINT16_MAX ? UINT16_MAX : (uint16_t)runnable;
    state->history[state->last_slot % LOAD_HISTORY_SLOTS] = clamped;
    state->last_slot = (state->last_slot + 1U) % LOAD_HISTORY_SLOTS;
    if (state->sample_count < UINT64_MAX) {
        ++state->sample_count;
    }
    state->last_sample_counter = sample_counter;
    state->avg_1m_q32 = load_ewma_step_q32(state->avg_1m_q32, runnable, LOAD_ALPHA_1M_Q32);
    state->avg_5m_q32 = load_ewma_step_q32(state->avg_5m_q32, runnable, LOAD_ALPHA_5M_Q32);
    state->avg_15m_q32 = load_ewma_step_q32(state->avg_15m_q32, runnable, LOAD_ALPHA_15M_Q32);
}

void load_accounting_on_tick(
    struct load_accounting_state *state,
    const struct micros_kernel_objects *objects,
    uint64_t counter
)
{
    uint64_t interval;
    uint64_t elapsed;
    uint64_t steps;
    uint32_t runnable;

    if (state == NULL || !state->initialized || objects == NULL) {
        return;
    }
    interval = state->sample_interval_ticks;
    if (interval == 0 || counter < state->last_sample_counter) {
        return;
    }
    elapsed = counter - state->last_sample_counter;
    if (elapsed < interval) {
        return;
    }
#if defined(__riscv)
    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    if (counter < state->last_sample_counter || counter - state->last_sample_counter < interval) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return;
    }
    elapsed = counter - state->last_sample_counter;
#endif
    steps = elapsed / interval;
    runnable = load_accounting_count_runnable(objects);
    if (steps > LOAD_HISTORY_SLOTS) {
        /* Jump cleanly to the trailing window without unbounded looping. */
        uint64_t skip = steps - LOAD_HISTORY_SLOTS;
        state->last_sample_counter += skip * interval;
        steps = LOAD_HISTORY_SLOTS;
    }
    for (uint64_t s = 0; s < steps; ++s) {
        uint64_t sample_time = state->last_sample_counter + interval;
        load_accounting_record_sample(state, runnable, sample_time);
    }
#if defined(__riscv)
    smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
#endif
}

bool load_accounting_snapshot(
    const struct load_accounting_state *state,
    const struct micros_kernel_objects *objects,
    uint64_t now_counter,
    struct micros_load_info *out
)
{
    uint64_t idle_ticks = 0;
    uint64_t kernel_ticks = 0;
    uint64_t uptime_ticks = 0;

    if (state == NULL || !state->initialized || objects == NULL || out == NULL) {
        return false;
    }
    load_zero_bytes(out, sizeof(*out));
    for (size_t i = 0; i < HART_CAPACITY; ++i) {
        if (objects->harts[i].slot_state == KERNEL_OBJECT_SLOT_LIVE) {
            idle_ticks += objects->harts[i].idle_counter_ticks;
            kernel_ticks += objects->harts[i].kernel_counter_ticks;
        }
    }
    if (now_counter >= state->boot_counter) {
        uptime_ticks = now_counter - state->boot_counter;
    }
    out->version = LOAD_INFO_VERSION;
    out->size = LOAD_INFO_SIZE;
    out->fixed_scale = LOAD_FIXED_SCALE;
    out->history_capacity = LOAD_HISTORY_SLOTS;
    out->current_runnable = load_accounting_count_runnable(objects);
    out->last_slot = state->last_slot;
    out->live_processes = (uint32_t)objects->live_process_count;
    out->live_threads = (uint32_t)objects->live_thread_count;
    out->sample_count = state->sample_count;
    out->sample_interval_ticks = state->sample_interval_ticks;
    out->last_sample_counter = state->last_sample_counter;
    out->uptime_ns = load_ticks_to_ns(uptime_ticks);
    out->idle_ns = load_ticks_to_ns(idle_ticks);
    out->kernel_ns = load_ticks_to_ns(kernel_ticks);
    out->avg_1m = load_q32_to_q16(state->avg_1m_q32);
    out->avg_5m = load_q32_to_q16(state->avg_5m_q32);
    out->avg_15m = load_q32_to_q16(state->avg_15m_q32);
    out->online_harts = (uint32_t)(
        objects->registered_hart_count > 0 ? objects->registered_hart_count : 1
    );
    for (size_t i = 0; i < LOAD_HISTORY_SLOTS; ++i) {
        out->history[i] = state->history[i];
    }
    return true;
}

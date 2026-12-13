#include "kernel/perf/perf_core.h"

#include "micros/pm.h"

static struct micros_perf_state perf_runtime_state;

static void perf_zero_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;

    for (size_t i = 0; i < size; ++i) {
        bytes[i] = 0U;
    }
}

static void perf_copy_bytes(void *dst, const void *src, size_t size)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    for (size_t i = 0; i < size; ++i) {
        d[i] = s[i];
    }
}

static uint64_t perf_ticks_to_ns(uint64_t ticks)
{
    return ticks > UINT64_MAX / MICROS_CLOCK_NS_PER_TICK
        ? UINT64_MAX
        : ticks * MICROS_CLOCK_NS_PER_TICK;
}

static bool perf_endpoint_is_valid_target(micros_endpoint_t ep)
{
    if (ep == MICROS_ENDPOINT_ANY) {
        return true;
    }
    if (ep == MICROS_ENDPOINT_NONE) {
        return false;
    }
    uint32_t slot = ep & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);
    uint32_t gen = ep >> MICROS_ENDPOINT_SLOT_BITS;

    return slot < MICROS_PROCESS_CAPACITY
        && gen != 0U
        && gen <= MICROS_ENDPOINT_GENERATION_MAX;
}

void micros_perf_initialize(
    struct micros_perf_state *state,
    uint64_t boot_counter
)
{
    if (state == NULL) {
        return;
    }
    perf_zero_bytes(state, sizeof(*state));
    state->initialized = true;
    state->boot_counter = boot_counter;
    state->sampler_period_ticks = 1U;
    state->sampler_flags = MICROS_PERF_SAMPLE_USER | MICROS_PERF_SAMPLE_KERNEL;
    state->sampler_target_endpoint = MICROS_ENDPOINT_ANY;
    state->next_seq = 1U;
}

void micros_perf_record_syscall(
    struct micros_perf_state *state,
    size_t hart_slot,
    uint64_t syscall_op
)
{
    if (state == NULL || !state->initialized) {
        return;
    }
    if (hart_slot < MICROS_HART_CAPACITY) {
        ++state->harts[hart_slot].syscalls;
    }
    size_t idx = (syscall_op < MICROS_PERF_SYSCALL_SLOTS) ? (size_t)syscall_op : 0U;

    ++state->syscall_counts[idx];
}

void micros_perf_record_ext_irq(
    struct micros_perf_state *state,
    size_t hart_slot
)
{
    if (state == NULL || !state->initialized || hart_slot >= MICROS_HART_CAPACITY) {
        return;
    }
    ++state->harts[hart_slot].ext_irqs;
}

void micros_perf_record_soft_irq(
    struct micros_perf_state *state,
    size_t hart_slot
)
{
    if (state == NULL || !state->initialized || hart_slot >= MICROS_HART_CAPACITY) {
        return;
    }
    ++state->harts[hart_slot].soft_irqs;
}

void micros_perf_record_context_switch(
    struct micros_perf_state *state,
    size_t hart_slot
)
{
    if (state == NULL || !state->initialized || hart_slot >= MICROS_HART_CAPACITY) {
        return;
    }
    ++state->harts[hart_slot].context_switches;
}

void micros_perf_record_thread_enter(
    struct micros_perf_state *state,
    size_t hart_slot,
    struct micros_thread_handle next_thread
)
{
    if (
        state == NULL
        || !state->initialized
        || hart_slot >= MICROS_HART_CAPACITY
        || next_thread.generation == 0U
    ) {
        return;
    }
    struct micros_thread_handle prev = state->last_thread[hart_slot];

    if (prev.generation != next_thread.generation || prev.slot != next_thread.slot) {
        ++state->harts[hart_slot].context_switches;
        state->last_thread[hart_slot] = next_thread;
    }
}

void micros_perf_record_idle_enter(
    struct micros_perf_state *state,
    size_t hart_slot
)
{
    if (state == NULL || !state->initialized || hart_slot >= MICROS_HART_CAPACITY) {
        return;
    }
    if (state->last_thread[hart_slot].generation != 0U) {
        ++state->harts[hart_slot].context_switches;
        state->last_thread[hart_slot].slot = 0U;
        state->last_thread[hart_slot].generation = 0U;
    }
}

void micros_perf_record_page_fault(
    struct micros_perf_state *state,
    size_t hart_slot
)
{
    if (state == NULL || !state->initialized || hart_slot >= MICROS_HART_CAPACITY) {
        return;
    }
    ++state->harts[hart_slot].page_faults;
}

void micros_perf_record_tlb_shootdown(
    struct micros_perf_state *state,
    size_t hart_slot
)
{
    if (state == NULL || !state->initialized || hart_slot >= MICROS_HART_CAPACITY) {
        return;
    }
    ++state->harts[hart_slot].tlb_shootdowns;
}

void micros_perf_record_timer_tick(
    struct micros_perf_state *state,
    size_t hart_slot,
    uint32_t hart_id,
    uint64_t now_counter,
    uint64_t pc,
    uint64_t ra,
    micros_endpoint_t endpoint,
    uint8_t thread_slot,
    uint32_t sample_mode
)
{
    if (state == NULL || !state->initialized || hart_slot >= MICROS_HART_CAPACITY) {
        return;
    }
    struct micros_perf_hart_info *h = &state->harts[hart_slot];

    h->hart_id = hart_id;
    h->online = 1U;
    ++h->timer_irqs;
    if (sample_mode == MICROS_PERF_SAMPLE_USER) {
        ++h->user_ticks;
    } else if (sample_mode == MICROS_PERF_SAMPLE_IDLE) {
        ++h->idle_ticks;
    } else {
        ++h->kernel_ticks;
    }

    if (state->sampler_enabled == 0U) {
        return;
    }
    ++state->hart_tick_div[hart_slot];
    if (state->hart_tick_div[hart_slot] < state->sampler_period_ticks) {
        return;
    }
    state->hart_tick_div[hart_slot] = 0U;

    if ((state->sampler_flags & sample_mode) == 0U) {
        return;
    }
    if (
        state->sampler_target_endpoint != MICROS_ENDPOINT_ANY
        && state->sampler_target_endpoint != endpoint
    ) {
        return;
    }

    uint32_t write_idx;

    if (state->ring_count >= MICROS_PERF_SAMPLE_RING_CAPACITY) {
        write_idx = state->ring_head;
        state->ring_head = (state->ring_head + 1U) % MICROS_PERF_SAMPLE_RING_CAPACITY;
        ++state->dropped_samples;
    } else {
        write_idx = (state->ring_head + state->ring_count) % MICROS_PERF_SAMPLE_RING_CAPACITY;
        ++state->ring_count;
    }

    uint64_t elapsed = now_counter >= state->boot_counter
        ? (now_counter - state->boot_counter)
        : 0U;
    struct micros_perf_sample *s = &state->ring[write_idx];

    s->seq = state->next_seq++;
    s->timestamp_ns = perf_ticks_to_ns(elapsed);
    s->pc = pc;
    s->ra = ra;
    s->endpoint = endpoint;
    s->hart_id = (uint16_t)(hart_id & 0xffffU);
    s->thread_slot = thread_slot;
    s->flags = (uint8_t)(sample_mode & MICROS_PERF_SAMPLE_ALL_MASK);
    ++state->total_samples;
}

bool micros_perf_control(
    struct micros_perf_state *state,
    const struct micros_perf_control_req *req
)
{
    if (
        state == NULL
        || !state->initialized
        || req == NULL
        || req->version != MICROS_PERF_VERSION
        || req->reserved[0] != 0U
        || req->reserved[1] != 0U
        || req->reserved[2] != 0U
    ) {
        return false;
    }

    switch (req->op) {
    case MICROS_PERF_CTL_START: {
        uint32_t period = req->period_ticks == 0U ? 1U : req->period_ticks;
        uint32_t flags = req->flags == 0U
            ? (MICROS_PERF_SAMPLE_USER | MICROS_PERF_SAMPLE_KERNEL)
            : req->flags;
        micros_endpoint_t target = req->target_endpoint == 0U
            ? MICROS_ENDPOINT_ANY
            : req->target_endpoint;

        if (
            period < MICROS_PERF_PERIOD_MIN
            || period > MICROS_PERF_PERIOD_MAX
            || (flags & ~MICROS_PERF_SAMPLE_ALL_MASK) != 0U
            || !perf_endpoint_is_valid_target(target)
        ) {
            return false;
        }
        for (size_t i = 0; i < MICROS_HART_CAPACITY; ++i) {
            state->hart_tick_div[i] = 0U;
        }
        state->sampler_period_ticks = period;
        state->sampler_flags = flags;
        state->sampler_target_endpoint = target;
        state->sampler_enabled = 1U;
        return true;
    }
    case MICROS_PERF_CTL_STOP:
        if (req->period_ticks != 0U || req->flags != 0U || req->target_endpoint != 0U) {
            return false;
        }
        state->sampler_enabled = 0U;
        return true;
    case MICROS_PERF_CTL_RESET:
        if (req->period_ticks != 0U || req->flags != 0U || req->target_endpoint != 0U) {
            return false;
        }
        state->ring_head = 0U;
        state->ring_count = 0U;
        state->total_samples = 0U;
        state->dropped_samples = 0U;
        state->next_seq = 1U;
        for (size_t i = 0; i < MICROS_HART_CAPACITY; ++i) {
            state->hart_tick_div[i] = 0U;
        }
        return true;
    default:
        return false;
    }
}

bool micros_perf_snapshot(
    const struct micros_perf_state *state,
    const struct micros_kernel_objects *objects,
    uint64_t now_counter,
    struct micros_perf_snapshot *out
)
{
    if (state == NULL || !state->initialized || out == NULL) {
        return false;
    }
    perf_zero_bytes(out, sizeof(*out));
    out->version = MICROS_PERF_VERSION;
    out->size = MICROS_PERF_SNAPSHOT_SIZE;
    out->sampler_enabled = state->sampler_enabled;
    out->sampler_period_ticks = state->sampler_period_ticks;
    out->sampler_flags = state->sampler_flags;
    out->sampler_target_endpoint = state->sampler_target_endpoint;
    out->buffered_samples = state->ring_count;
    uint64_t elapsed = now_counter >= state->boot_counter
        ? (now_counter - state->boot_counter)
        : 0U;

    out->uptime_ns = perf_ticks_to_ns(elapsed);
    out->total_samples = state->total_samples;
    out->dropped_samples = state->dropped_samples;

    for (size_t i = 0; i < MICROS_PERF_SYSCALL_SLOTS; ++i) {
        out->syscall_counts[i] = state->syscall_counts[i];
    }

    uint32_t online_harts = 0U;

    for (size_t i = 0; i < MICROS_HART_CAPACITY; ++i) {
        perf_copy_bytes(&out->harts[i], &state->harts[i], sizeof(out->harts[i]));
        if (objects != NULL && objects->harts[i].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE) {
            out->harts[i].hart_id = (uint32_t)objects->harts[i].hardware_id;
            out->harts[i].online = 1U;
        }
        if (out->harts[i].online != 0U) {
            ++online_harts;
        }
    }
    out->hart_count = online_harts;

    if (objects != NULL) {
        uint32_t live_procs = 0U;
        uint32_t live_threads = 0U;
        uint32_t runnable = 0U;
        uint32_t blocked = 0U;

        for (size_t i = 0; i < MICROS_PROCESS_CAPACITY; ++i) {
            if (objects->processes[i].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE) {
                ++live_procs;
            }
        }
        for (size_t i = 0; i < MICROS_THREAD_CAPACITY; ++i) {
            const struct micros_thread *t = &objects->threads[i];

            if (t->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE) {
                continue;
            }
            ++live_threads;
            if (t->runtime_flags == 0U) {
                ++runnable;
            } else if (
                (t->runtime_flags
                 & (MICROS_THREAD_RTS_IPC_MASK
                    | MICROS_THREAD_RTS_PAGEFAULT
                    | MICROS_THREAD_RTS_FUTEX
                    | MICROS_THREAD_RTS_SIGNAL_STOP)) != 0U
            ) {
                ++blocked;
            }
        }
        out->live_processes = live_procs;
        out->live_threads = live_threads;
        out->runnable_threads = runnable;
        out->blocked_threads = blocked;
    }
    return true;
}

bool micros_perf_drain_peek(
    const struct micros_perf_state *state,
    uint32_t max_samples,
    struct micros_perf_sample_batch *batch_out
)
{
    if (
        state == NULL
        || !state->initialized
        || batch_out == NULL
        || max_samples == 0U
        || max_samples > MICROS_PERF_DRAIN_MAX
    ) {
        return false;
    }
    perf_zero_bytes(batch_out, sizeof(*batch_out));
    uint32_t take = state->ring_count < max_samples ? state->ring_count : max_samples;

    batch_out->version = MICROS_PERF_VERSION;
    batch_out->size = MICROS_PERF_SAMPLE_BATCH_SIZE;
    batch_out->count = take;
    batch_out->remaining = state->ring_count - take;
    batch_out->total_samples = state->total_samples;
    batch_out->dropped_samples = state->dropped_samples;

    for (uint32_t i = 0U; i < take; ++i) {
        uint32_t idx = (state->ring_head + i) % MICROS_PERF_SAMPLE_RING_CAPACITY;

        perf_copy_bytes(&batch_out->samples[i], &state->ring[idx], sizeof(batch_out->samples[i]));
    }
    return true;
}

bool micros_perf_drain_commit(
    struct micros_perf_state *state,
    uint32_t count
)
{
    if (state == NULL || !state->initialized || count > state->ring_count) {
        return false;
    }
    state->ring_head = (state->ring_head + count) % MICROS_PERF_SAMPLE_RING_CAPACITY;
    state->ring_count -= count;
    return true;
}

struct micros_perf_state *micros_perf_runtime_state(void)
{
    return &perf_runtime_state;
}

#include "kernel/thread/thread_control_core.h"

#include <stddef.h>

static void zero_bytes(void *ptr, size_t size)
{
    uint8_t *bytes = (uint8_t *)ptr;

    for (size_t i = 0; i < size; ++i) {
        bytes[i] = 0U;
    }
}

static void copy_bytes(void *dst, const void *src, size_t size)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    for (size_t i = 0; i < size; ++i) {
        d[i] = s[i];
    }
}

enum micros_syscall_abi_result micros_thread_control_decode(
    const struct micros_syscall_arguments *arguments,
    struct micros_thread_control_request *request_out
)
{
    struct micros_thread_control_request req;

    if (
        arguments == NULL
        || request_out == NULL
        || arguments->a7 != MICROS_SYSCALL_ABI_THREAD_CONTROL
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    zero_bytes(&req, sizeof(req));
    switch (arguments->a0) {
    case MICROS_THREAD_CONTROL_CREATE:
        if (
            arguments->a1 == 0U
            || (arguments->a1 & 1U) != 0U
            || arguments->a2 == 0U
            || (arguments->a2 & 15U) != 0U
            || (arguments->a5 != 0U && (arguments->a5 & 7U) != 0U)
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_CREATE;
        req.entry_pc = arguments->a1;
        req.stack_top = arguments->a2;
        req.arg0 = arguments->a3;
        req.tp_value = arguments->a4;
        req.output_address = arguments->a5;
        break;
    case MICROS_THREAD_CONTROL_EXIT:
        if (
            (arguments->a1 != 0U && (arguments->a1 & 3U) != 0U)
            || arguments->a2 != 0U
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_EXIT;
        req.clear_tid_address = arguments->a1;
        break;
    case MICROS_THREAD_CONTROL_YIELD:
        if (
            arguments->a1 != 0U
            || arguments->a2 != 0U
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_YIELD;
        break;
    case MICROS_THREAD_CONTROL_FUTEX_WAIT:
        if (
            arguments->a1 == 0U
            || (arguments->a1 & 3U) != 0U
            || arguments->a2 > UINT32_MAX
            || (arguments->a4 & ~(uint64_t)MICROS_FUTEX_FLAG_MASK) != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_FUTEX_WAIT;
        req.futex_uaddr = arguments->a1;
        req.futex_expected = (uint32_t)arguments->a2;
        req.futex_timeout_ns = arguments->a3;
        req.futex_flags = (uint32_t)arguments->a4;
        break;
    case MICROS_THREAD_CONTROL_FUTEX_WAKE:
        if (
            arguments->a1 == 0U
            || (arguments->a1 & 3U) != 0U
            || arguments->a2 > UINT32_MAX
            || (arguments->a3 & ~(uint64_t)MICROS_FUTEX_FLAG_MASK) != 0U
            || (arguments->a4 != 0U && (arguments->a4 & 3U) != 0U)
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_FUTEX_WAKE;
        req.futex_uaddr = arguments->a1;
        req.futex_max_wake = (uint32_t)arguments->a2;
        req.futex_flags = (uint32_t)arguments->a3;
        req.output_address = arguments->a4;
        break;
    case MICROS_THREAD_CONTROL_SELF:
        if (
            arguments->a1 == 0U
            || (arguments->a1 & 7U) != 0U
            || arguments->a2 != 0U
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_SELF;
        req.output_address = arguments->a1;
        break;
    case MICROS_THREAD_CONTROL_TERMINATE_SIBLINGS:
        if (
            arguments->a1 != 0U
            || arguments->a2 != 0U
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_TERMINATE_SIBLINGS;
        break;
    case MICROS_THREAD_CONTROL_INTERRUPT:
        if (
            arguments->a1 == 0U
            || (arguments->a1 >> 48) != 0U
            || arguments->a2 != 0U
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_INTERRUPT;
        req.target_thread_token = arguments->a1;
        break;
    case MICROS_THREAD_CONTROL_CPUTIME:
        if (
            (arguments->a1 >> 48) != 0U
            || arguments->a2 == 0U
            || (arguments->a2 & 7U) != 0U
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_CPUTIME;
        req.target_thread_token = arguments->a1;
        req.output_address = arguments->a2;
        break;
    case MICROS_THREAD_CONTROL_GETCPU:
        if (
            arguments->a1 != 0U
            || arguments->a2 != 0U
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_GETCPU;
        break;
    case MICROS_THREAD_CONTROL_SET_AFFINITY:
        if (
            arguments->a1 == 0U
            || arguments->a2 != 0U
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_SET_AFFINITY;
        req.affinity_mask = arguments->a1;
        break;
    case MICROS_THREAD_CONTROL_GET_AFFINITY:
        if (
            arguments->a1 != 0U
            || arguments->a2 != 0U
            || arguments->a3 != 0U
            || arguments->a4 != 0U
            || arguments->a5 != 0U
            || arguments->a6 != 0U
        ) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        req.command = MICROS_THREAD_CONTROL_GET_AFFINITY;
        break;
    default:
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    copy_bytes(request_out, &req, sizeof(req));
    return MICROS_SYSCALL_ABI_OK;
}

void micros_futex_table_init(struct micros_futex_table *table)
{
    if (table == NULL) {
        return;
    }
    zero_bytes(table, sizeof(*table));
    table->next_sequence = 1U;
}

struct micros_futex_key micros_futex_key_private(
    struct micros_process_handle process,
    uint64_t user_va
)
{
    return (struct micros_futex_key){
        .address = user_va,
        .process_generation = process.generation,
        .process_slot = process.slot,
        .shared = 0U,
        .reserved = 0U,
    };
}

struct micros_futex_key micros_futex_key_shared(uint64_t physical_address)
{
    return (struct micros_futex_key){
        .address = physical_address,
        .process_generation = 0U,
        .process_slot = 0U,
        .shared = 1U,
        .reserved = 0U,
    };
}

bool micros_futex_keys_equal(
    const struct micros_futex_key *a,
    const struct micros_futex_key *b
)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    return a->shared == b->shared
        && a->address == b->address
        && a->process_slot == b->process_slot
        && a->process_generation == b->process_generation;
}

bool micros_futex_wait_register(
    struct micros_futex_table *table,
    struct micros_thread_handle thread,
    struct micros_futex_key key,
    uint64_t deadline_ticks
)
{
    struct micros_futex_waiter *slot;

    if (
        table == NULL
        || thread.slot >= MICROS_THREAD_CAPACITY
        || thread.generation == 0U
    ) {
        return false;
    }
    slot = &table->waiters[thread.slot];
    if (slot->active) {
        return false;
    }
    if (table->next_sequence == 0U) {
        table->next_sequence = 1U;
    }
    slot->active = true;
    slot->thread = thread;
    slot->key = key;
    slot->sequence = table->next_sequence++;
    slot->deadline_ticks = deadline_ticks;
    __atomic_store_n(&table->active_count, table->active_count + 1U, __ATOMIC_RELEASE);
    return true;
}

bool micros_futex_cancel_thread(
    struct micros_futex_table *table,
    struct micros_thread_handle thread
)
{
    struct micros_futex_waiter *slot;

    if (
        table == NULL
        || thread.slot >= MICROS_THREAD_CAPACITY
        || thread.generation == 0U
    ) {
        return false;
    }
    slot = &table->waiters[thread.slot];
    if (!slot->active || slot->thread.generation != thread.generation) {
        return false;
    }
    zero_bytes(slot, sizeof(*slot));
    if (table->active_count > 0U) {
        __atomic_store_n(&table->active_count, table->active_count - 1U, __ATOMIC_RELEASE);
    }
    return true;
}

bool micros_futex_thread_is_waiting(
    const struct micros_futex_table *table,
    struct micros_thread_handle thread
)
{
    const struct micros_futex_waiter *slot;

    if (
        table == NULL
        || thread.slot >= MICROS_THREAD_CAPACITY
        || thread.generation == 0U
    ) {
        return false;
    }
    slot = &table->waiters[thread.slot];
    return slot->active && slot->thread.generation == thread.generation;
}

bool micros_futex_has_waiter(
    const struct micros_futex_table *table,
    struct micros_futex_key key
)
{
    if (table == NULL || table->active_count == 0U) {
        return false;
    }
    for (size_t i = 0; i < MICROS_THREAD_CAPACITY; ++i) {
        const struct micros_futex_waiter *w = &table->waiters[i];

        if (w->active && micros_futex_keys_equal(&w->key, &key)) {
            return true;
        }
    }
    return false;
}

size_t micros_futex_wake(
    struct micros_futex_table *table,
    struct micros_futex_key key,
    uint32_t max_wake,
    struct micros_thread_handle *woken_out,
    size_t woken_capacity
)
{
    size_t woken = 0U;

    if (table == NULL || max_wake == 0U || table->active_count == 0U) {
        return 0U;
    }
    while (woken < max_wake && table->active_count > 0U) {
        size_t best_index = MICROS_THREAD_CAPACITY;
        uint64_t best_seq = UINT64_MAX;

        for (size_t i = 0; i < MICROS_THREAD_CAPACITY; ++i) {
            const struct micros_futex_waiter *w = &table->waiters[i];

            if (!w->active || !micros_futex_keys_equal(&w->key, &key)) {
                continue;
            }
            if (best_index == MICROS_THREAD_CAPACITY || w->sequence < best_seq) {
                best_index = i;
                best_seq = w->sequence;
            }
        }
        if (best_index == MICROS_THREAD_CAPACITY) {
            break;
        }
        if (woken_out != NULL && woken < woken_capacity) {
            woken_out[woken] = table->waiters[best_index].thread;
        }
        zero_bytes(&table->waiters[best_index], sizeof(table->waiters[best_index]));
        __atomic_store_n(&table->active_count, table->active_count - 1U, __ATOMIC_RELEASE);
        ++woken;
        if (woken_out != NULL && woken >= woken_capacity) {
            break;
        }
    }
    return woken;
}

size_t micros_futex_expire_timeouts(
    struct micros_futex_table *table,
    uint64_t now_ticks,
    struct micros_thread_handle *expired_out,
    size_t expired_capacity
)
{
    size_t expired = 0U;

    if (table == NULL || table->active_count == 0U) {
        return 0U;
    }
    for (size_t i = 0; i < MICROS_THREAD_CAPACITY; ++i) {
        struct micros_futex_waiter *w = &table->waiters[i];

        if (!w->active || w->deadline_ticks == 0U || now_ticks < w->deadline_ticks) {
            continue;
        }
        if (expired_out != NULL && expired >= expired_capacity) {
            break;
        }
        if (expired_out != NULL) {
            expired_out[expired] = w->thread;
        }
        zero_bytes(w, sizeof(*w));
        __atomic_store_n(&table->active_count, table->active_count - 1U, __ATOMIC_RELEASE);
        ++expired;
    }
    return expired;
}

bool micros_process_collect_live_threads(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    struct micros_thread_handle *threads_out,
    size_t capacity,
    size_t *count_out
)
{
    const struct micros_process *proc;
    size_t count = 0U;

    if (count_out != NULL) {
        *count_out = 0U;
    }
    if (
        objects == NULL
        || threads_out == NULL
        || count_out == NULL
        || micros_process_resolve(objects, process, &proc) != MICROS_KERNEL_OBJECT_OK
    ) {
        return false;
    }
    if (proc->live_thread_count == 0U) {
        return true;
    }
    if (proc->live_thread_count == 1U) {
        const struct micros_thread *sole;

        if (
            capacity < 1U
            || micros_thread_resolve(objects, proc->sole_thread, &sole)
                != MICROS_KERNEL_OBJECT_OK
            || sole->owner.slot != process.slot
            || sole->owner.generation != process.generation
        ) {
            return false;
        }
        threads_out[0] = proc->sole_thread;
        *count_out = 1U;
        return true;
    }
    for (size_t i = 0; i < MICROS_THREAD_CAPACITY; ++i) {
        const struct micros_thread *thread = &objects->threads[i];

        if (
            thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
            || thread->owner.slot != process.slot
            || thread->owner.generation != process.generation
        ) {
            continue;
        }
        if (count >= capacity) {
            return false;
        }
        threads_out[count++] = (struct micros_thread_handle){
            .slot = (uint16_t)i,
            .generation = thread->generation,
        };
    }
    if (count != proc->live_thread_count) {
        return false;
    }
    *count_out = count;
    return true;
}

bool micros_process_find_first_live_thread(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    struct micros_thread_handle *thread_out
)
{
    const struct micros_process *proc;

    if (thread_out != NULL) {
        *thread_out = (struct micros_thread_handle){0, 0};
    }
    if (
        objects == NULL
        || thread_out == NULL
        || micros_process_resolve(objects, process, &proc) != MICROS_KERNEL_OBJECT_OK
        || proc->live_thread_count == 0U
    ) {
        return false;
    }
    if (proc->live_thread_count == 1U) {
        const struct micros_thread *sole;

        if (
            micros_thread_resolve(objects, proc->sole_thread, &sole)
                != MICROS_KERNEL_OBJECT_OK
            || sole->owner.slot != process.slot
            || sole->owner.generation != process.generation
        ) {
            return false;
        }
        *thread_out = proc->sole_thread;
        return true;
    }
    for (size_t i = 0; i < MICROS_THREAD_CAPACITY; ++i) {
        const struct micros_thread *thread = &objects->threads[i];

        if (
            thread->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && thread->owner.slot == process.slot
            && thread->owner.generation == process.generation
        ) {
            *thread_out = (struct micros_thread_handle){
                .slot = (uint16_t)i,
                .generation = thread->generation,
            };
            return true;
        }
    }
    return false;
}

bool micros_process_find_ipc_reply_thread_by_type(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    uint32_t callee_endpoint,
    uint32_t expected_call_type,
    struct micros_thread_handle *thread_out
)
{
    const struct micros_process *proc;

    if (thread_out != NULL) {
        *thread_out = (struct micros_thread_handle){0, 0};
    }
    if (
        objects == NULL
        || thread_out == NULL
        || micros_process_resolve(objects, process, &proc) != MICROS_KERNEL_OBJECT_OK
        || proc->live_thread_count == 0U
    ) {
        return false;
    }
    if (proc->live_thread_count == 1U) {
        const struct micros_thread *sole;

        if (
            micros_thread_resolve(objects, proc->sole_thread, &sole)
                != MICROS_KERNEL_OBJECT_OK
            || sole->owner.slot != process.slot
            || sole->owner.generation != process.generation
        ) {
            return false;
        }
        if (
            (sole->runtime_flags & MICROS_THREAD_RTS_IPC_REPLY) != 0U
            && sole->ipc_reply_callee == callee_endpoint
            && sole->ipc_reply_token != 0U
            && sole->ipc_reply_phase == MICROS_IPC_REPLY_PHASE_RETURNED
            && (expected_call_type == 0U || sole->ipc_call_type == 0U
                || sole->ipc_call_type == expected_call_type)
        ) {
            *thread_out = proc->sole_thread;
            return true;
        }
        return false;
    }
    for (size_t i = 0; i < MICROS_THREAD_CAPACITY; ++i) {
        const struct micros_thread *thread = &objects->threads[i];

        if (
            thread->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && thread->owner.slot == process.slot
            && thread->owner.generation == process.generation
            && (thread->runtime_flags & MICROS_THREAD_RTS_IPC_REPLY) != 0U
            && thread->ipc_reply_callee == callee_endpoint
            && thread->ipc_reply_token != 0U
            && thread->ipc_reply_phase == MICROS_IPC_REPLY_PHASE_RETURNED
            && (expected_call_type == 0U || thread->ipc_call_type == expected_call_type)
        ) {
            *thread_out = (struct micros_thread_handle){
                .slot = (uint16_t)i,
                .generation = thread->generation,
            };
            return true;
        }
    }
    return false;
}

bool micros_process_find_ipc_reply_thread(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    uint32_t callee_endpoint,
    struct micros_thread_handle *thread_out
)
{
    return micros_process_find_ipc_reply_thread_by_type(
        objects, process, callee_endpoint, 0U, thread_out
    );
}

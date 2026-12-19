#include "kernel/thread/thread_control_syscall.h"

#include "micros/kernel_memory_map.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/execution/user_execution_internal.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/perf/perf_runtime.h"
#include "kernel/pm/pm_control_runtime.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "kernel/scheduler/scheduler_core_private.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/thread/thread_control_core.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "lib/runtime/memory.h"
#include "micros/endpoint.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/pm.h"
#include "micros/scheduler_core.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"
#include "micros/user_execution.h"

static struct micros_futex_table futex_table;
static bool futex_table_initialized;
static struct micros_thread_handle sibling_term_winner[PROCESS_CAPACITY];
static uint32_t futex_interrupt_pending_gen[THREAD_CAPACITY];

static void clear_futex_interrupt_pending(struct micros_thread_handle thread)
{
    if (thread.slot < THREAD_CAPACITY) {
        __atomic_store_n(&futex_interrupt_pending_gen[thread.slot], 0U, __ATOMIC_RELEASE);
    }
}

static bool consume_futex_interrupt_pending(struct micros_thread_handle thread)
{
    if (thread.slot < THREAD_CAPACITY && thread.generation != 0U) {
        uint32_t expected = thread.generation;

        if (__atomic_compare_exchange_n(
                &futex_interrupt_pending_gen[thread.slot],
                &expected,
                0U,
                false,
                __ATOMIC_ACQ_REL,
                __ATOMIC_ACQUIRE
            )) {
            return true;
        }
    }
    return false;
}

static void mark_futex_interrupt_pending(struct micros_thread_handle thread)
{
    if (thread.slot < THREAD_CAPACITY && thread.generation != 0U) {
        __atomic_store_n(
            &futex_interrupt_pending_gen[thread.slot],
            thread.generation,
            __ATOMIC_RELEASE
        );
    }
}

static void ensure_futex_initialized(void)
{
    if (__atomic_load_n(&futex_table_initialized, __ATOMIC_ACQUIRE)) {
        return;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_FUTEX);
    if (!__atomic_load_n(&futex_table_initialized, __ATOMIC_RELAXED)) {
        futex_table_init(&futex_table);
        __atomic_store_n(&futex_table_initialized, true, __ATOMIC_RELEASE);
    }
    smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
}

void thread_control_runtime_reset(void)
{
    smp_domain_lock_acquire(LOCK_DOMAIN_FUTEX);
    futex_table_init(&futex_table);
    __atomic_store_n(&futex_table_initialized, true, __ATOMIC_RELEASE);
    smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
    for (size_t i = 0; i < PROCESS_CAPACITY; ++i) {
        sibling_term_winner[i] = (struct micros_thread_handle){0, 0};
    }
    for (size_t i = 0; i < THREAD_CAPACITY; ++i) {
        futex_interrupt_pending_gen[i] = 0U;
    }
}

static bool thread_handles_equal(
    struct micros_thread_handle a,
    struct micros_thread_handle b
)
{
    return a.slot == b.slot && a.generation == b.generation;
}

static bool process_handles_equal(
    struct micros_process_handle a,
    struct micros_process_handle b
)
{
    return a.slot == b.slot && a.generation == b.generation;
}

static enum syscall_abi_result translate_user_span(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    uint64_t user_va,
    size_t length,
    uint32_t required_perm,
    uintptr_t *pa_out
)
{
    struct tty_device_authority device_authority;
    enum tty_device_authority_status device_status;
    uint64_t physical_address = 0;
    uint32_t permissions = 0;
    size_t contiguous = 0;
    enum user_address_space_error error;

    if (
        length == 0U
        || user_va < MICROS_USER_VIRTUAL_BASE
        || length > USER_VIRTUAL_END
        || user_va > USER_VIRTUAL_END - length
    ) {
        return SYSCALL_ABI_MEMORY_FAULT;
    }
    device_status = tty_handoff_runtime_inspect_device_binding(
        objects, &device_authority
    );
    if (
        device_status == TTY_DEVICE_AUTHORITY_ACTIVE
        && tty_device_range_intersects(
            &device_authority, process, (uintptr_t)user_va, length
        )
    ) {
        return SYSCALL_ABI_MEMORY_FAULT;
    }
    error = user_address_space_translate(
        process, user_va, &physical_address, &permissions, &contiguous
    );
    if (
        error == USER_ADDRESS_SPACE_ERROR_RANGE
        || error == USER_ADDRESS_SPACE_ERROR_NOT_MAPPED
        || error == USER_ADDRESS_SPACE_ERROR_PERMISSION
    ) {
        return SYSCALL_ABI_MEMORY_FAULT;
    }
    if (error != USER_ADDRESS_SPACE_OK) {
        return SYSCALL_ABI_STATE;
    }
    if ((permissions & required_perm) != required_perm || contiguous < length) {
        return SYSCALL_ABI_MEMORY_FAULT;
    }
    *pa_out = (uintptr_t)physical_address;
    return SYSCALL_ABI_OK;
}

static enum syscall_abi_result copy_to_user_small(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    uint64_t user_va,
    const void *src,
    size_t length
)
{
    uintptr_t pa1 = 0;
    uintptr_t pa2 = 0;
    size_t first_len = length;
    size_t page_rem = SV39_PAGE_SIZE - (size_t)(user_va & (SV39_PAGE_SIZE - 1U));
    enum syscall_abi_result res;

    if (page_rem < first_len) {
        first_len = page_rem;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    res = translate_user_span(
        objects, process, user_va, first_len, SV39_PERMISSION_WRITE, &pa1
    );
    if (res != SYSCALL_ABI_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return res;
    }
    if (first_len < length) {
        res = translate_user_span(
            objects,
            process,
            user_va + first_len,
            length - first_len,
            SV39_PERMISSION_WRITE,
            &pa2
        );
        if (res != SYSCALL_ABI_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return res;
        }
    }
    (void)micros_runtime_memcpy(micros_phys_to_virt((uint64_t)pa1), src, first_len);
    if (first_len < length) {
        (void)micros_runtime_memcpy(
            micros_phys_to_virt((uint64_t)pa2), (const uint8_t *)src + first_len, length - first_len
        );
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static void wake_futex_thread(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    enum syscall_abi_result wake_result,
    const struct micros_hart *current_hart
)
{
    const struct micros_thread *resolved;
    size_t rq_slot;
    enum kernel_object_error err;

    if (objects == NULL) {
        return;
    }
    for (;;) {
        if (
            thread_resolve(objects, handle, &resolved) != KERNEL_OBJECT_OK
            || !resolved->scheduler_assigned
        ) {
            return;
        }
        rq_slot = resolved->scheduler_hart.slot;
        if (rq_slot >= HART_CAPACITY) {
            return;
        }
        smp_rq_lock(rq_slot);
        if (
            thread_resolve(objects, handle, &resolved) != KERNEL_OBJECT_OK
            || !resolved->scheduler_assigned
        ) {
            smp_rq_unlock(rq_slot);
            return;
        }
        if (resolved->scheduler_hart.slot != rq_slot) {
            smp_rq_unlock(rq_slot);
            continue;
        }
        if ((resolved->runtime_flags & THREAD_RTS_FUTEX) == 0U) {
            smp_rq_unlock(rq_slot);
            return;
        }
        objects->threads[handle.slot].user_context.a0 = (uint64_t)(int64_t)wake_result;
        err = thread_runtime_flags_unset(objects, handle, THREAD_RTS_FUTEX);
        smp_rq_unlock(rq_slot);
        if (err == KERNEL_OBJECT_OK) {
            smp_notify_runnable_thread(objects, handle, current_hart);
        }
        return;
    }
}

void thread_control_check_futex_timeouts(
    struct micros_kernel_objects *objects,
    const struct micros_hart *current_hart,
    uint64_t now_ticks
)
{
    struct micros_thread_handle expired[PROCESS_MAX_THREADS];
    size_t count;

    if (!__atomic_load_n(&futex_table_initialized, __ATOMIC_ACQUIRE) || objects == NULL) {
        return;
    }
    if (__atomic_load_n(&futex_table.active_count, __ATOMIC_ACQUIRE) == 0U) {
        return;
    }
    for (;;) {
        smp_domain_lock_acquire(LOCK_DOMAIN_FUTEX);
        count = futex_expire_timeouts(
            &futex_table, now_ticks, expired, PROCESS_MAX_THREADS
        );
        smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
        if (count == 0U) {
            break;
        }
        for (size_t i = 0; i < count; ++i) {
            wake_futex_thread(
                objects, expired[i], SYSCALL_ABI_TIMED_OUT, current_hart
            );
        }
        if (count < PROCESS_MAX_THREADS) {
            break;
        }
    }
}

bool thread_control_futex_has_active_waiters(void)
{
    return __atomic_load_n(&futex_table_initialized, __ATOMIC_ACQUIRE)
        && __atomic_load_n(&futex_table.active_count, __ATOMIC_ACQUIRE) != 0U;
}

bool thread_control_cancel_futex_for_signal(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    const struct micros_hart *current_hart
)
{
    bool canceled;

    if (objects == NULL || thread.generation == 0U || thread.slot >= THREAD_CAPACITY) {
        return false;
    }
    ensure_futex_initialized();
    smp_domain_lock_acquire(LOCK_DOMAIN_FUTEX);
    canceled = futex_cancel_thread(&futex_table, thread);
    if (canceled) {
        clear_futex_interrupt_pending(thread);
    } else {
        mark_futex_interrupt_pending(thread);
    }
    smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
    if (canceled) {
        wake_futex_thread(objects, thread, SYSCALL_ABI_INTERRUPTED, current_hart);
        return true;
    }
    return false;
}

static void unlink_thread_from_ipc_queue(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle
)
{
    struct micros_thread *thread = &objects->threads[handle.slot];
    struct micros_thread_handle *head = NULL;
    struct micros_thread_handle *tail = NULL;
    struct micros_thread_handle prev = {0, 0};
    struct micros_thread_handle cursor;

    if (registry == NULL || thread->ipc_queue_kind == IPC_QUEUE_NONE) {
        return;
    }
    if (thread->ipc_queue_kind == IPC_QUEUE_SENDER) {
        struct micros_process_handle dest_process;

        if (
            endpoint_unpack(thread->ipc_send_destination, &dest_process)
                != ENDPOINT_OK
            || dest_process.slot >= PROCESS_CAPACITY
        ) {
            return;
        }
        head = &registry->endpoints[dest_process.slot].sender_head;
    } else if (thread->ipc_queue_kind == IPC_QUEUE_RECEIVER) {
        if (thread->owner.slot >= PROCESS_CAPACITY) {
            return;
        }
        head = &registry->endpoints[thread->owner.slot].receiver_head;
        tail = &registry->endpoints[thread->owner.slot].receiver_tail;
    } else {
        return;
    }
    cursor = *head;
    for (size_t step = 0; step < THREAD_CAPACITY && cursor.generation != 0U; ++step) {
        if (cursor.slot >= THREAD_CAPACITY) {
            break;
        }
        if (thread_handles_equal(cursor, handle)) {
            struct micros_thread_handle next = thread->ipc_next;

            if (prev.generation == 0U) {
                *head = next;
            } else {
                objects->threads[prev.slot].ipc_next = next;
            }
            if (tail != NULL && thread_handles_equal(*tail, handle)) {
                *tail = prev;
            }
            if (tail != NULL && head->generation == 0U) {
                *tail = (struct micros_thread_handle){0, 0};
            }
            break;
        }
        prev = cursor;
        cursor = objects->threads[cursor.slot].ipc_next;
    }
}

static void clear_thread_ipc_fields(struct micros_thread *thread)
{
    thread->ipc_queue_kind = IPC_QUEUE_NONE;
    thread->ipc_next = (struct micros_thread_handle){0, 0};
    (void)micros_runtime_memset(
        &thread->ipc_outbound_message, 0, sizeof(thread->ipc_outbound_message)
    );
    thread->ipc_send_destination = 0U;
    thread->ipc_receive_source = 0U;
    thread->ipc_receive_buffer = 0U;
    thread->ipc_delivery_pending = false;
    (void)micros_runtime_memset(
        &thread->ipc_inbound_message, 0, sizeof(thread->ipc_inbound_message)
    );
    thread->ipc_staged_result = IPC_OK;
    thread->ipc_reply_token = 0U;
    thread->ipc_reply_callee = 0U;
    thread->ipc_reply_phase = IPC_REPLY_PHASE_NONE;
    thread->ipc_call_type = 0U;
    thread->ipc_request_receiver = (struct micros_thread_handle){0, 0};
}

static bool destroy_quiesced_sibling(
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct vm_handoff_state *vm,
    struct micros_process_handle process,
    struct micros_thread_handle sibling
)
{
    struct micros_thread *thread;

    if (
        sibling.slot >= THREAD_CAPACITY
        || sibling.generation == 0U
        || objects->threads[sibling.slot].slot_state != KERNEL_OBJECT_SLOT_LIVE
        || objects->threads[sibling.slot].generation != sibling.generation
    ) {
        return false;
    }
    if (scheduler_core_thread_is_current(objects, sibling)) {
        return false;
    }
    thread = &objects->threads[sibling.slot];
    if (__atomic_load_n(&futex_table_initialized, __ATOMIC_ACQUIRE)) {
        smp_domain_lock_acquire(LOCK_DOMAIN_FUTEX);
        (void)futex_cancel_thread(&futex_table, sibling);
        smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
    }
    clear_futex_interrupt_pending(sibling);
    if (vm != NULL && process.slot < PROCESS_CAPACITY) {
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        if (thread_handles_equal(vm->faults[process.slot].fault_thread, sibling)) {
            vm->faults[process.slot].fault_thread = (struct micros_thread_handle){0, 0};
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    unlink_thread_from_ipc_queue(registry, objects, sibling);
    clear_thread_ipc_fields(thread);
    {
        bool rq_locked = false;
        size_t rq_slot = 0U;

        if (thread->scheduler_assigned && thread->scheduler_hart.slot < HART_CAPACITY) {
            rq_slot = thread->scheduler_hart.slot;
            smp_rq_lock(rq_slot);
            rq_locked = true;
        }
        if (thread->ready_linked) {
            if (
                thread->scheduler_hart.slot >= HART_CAPACITY
                || scheduler_core_queue_dequeue(
                       objects,
                       &objects->harts[thread->scheduler_hart.slot],
                       sibling
                   ) != KERNEL_OBJECT_OK
            ) {
                if (rq_locked) {
                    smp_rq_unlock(rq_slot);
                }
                smp_domain_lock_release(LOCK_DOMAIN_IPC);
                return false;
            }
        }
        thread->runtime_flags = THREAD_RTS_INACTIVE;
        thread->signal_frame_pending = false;
        (void)micros_runtime_memset(
            &thread->signal_delivery, 0, sizeof(thread->signal_delivery)
        );
        thread->sched_managed = false;
        thread->sched_event_queued = false;
        if (
            thread->scheduler_assigned
            && thread_scheduler_remove(objects, sibling) != KERNEL_OBJECT_OK
        ) {
            if (rq_locked) {
                smp_rq_unlock(rq_slot);
            }
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            return false;
        }
        if (rq_locked) {
            smp_rq_unlock(rq_slot);
        }
    }
    if (
        thread->context_attached
        && thread_detach_execution_context(objects, sibling)
            != KERNEL_OBJECT_OK
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        return false;
    }
    smp_clear_quiesced_thread(sibling);
    {
        bool released = (thread_release(objects, sibling) == KERNEL_OBJECT_OK);

        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        return released;
    }
}

bool thread_control_terminate_other_threads(
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct vm_handoff_state *vm,
    struct micros_process_handle process,
    struct micros_thread_handle survivor,
    const struct micros_hart *current_hart
)
{
    const struct micros_process *proc;
    struct smp_quiesce_set qset;
    struct micros_thread_handle siblings[PROCESS_MAX_THREADS];
    size_t count = 0U;
    enum smp_quiesce_result qres;

    if (
        objects == NULL
        || process_resolve(objects, process, &proc) != KERNEL_OBJECT_OK
    ) {
        return false;
    }
    if (proc->live_thread_count <= 1U) {
        return proc->live_thread_count == 1U
            && thread_handles_equal(proc->sole_thread, survivor);
    }
    qset.count = 0U;
    qres = smp_quiesce_process(
        objects, process, current_hart, survivor, &qset
    );
    if (qres == SMP_QUIESCE_TIMEOUT) {
        return false;
    }
    /* Re-collect after quiescing (another sibling might have exited during quiesce). */
    if (
        !process_collect_live_threads(
            objects, process, siblings, PROCESS_MAX_THREADS, &count
        )
    ) {
        smp_unquiesce_set(objects, &qset, current_hart);
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (thread_handles_equal(siblings[i], survivor)) {
            continue;
        }
        if (!destroy_quiesced_sibling(objects, registry, vm, process, siblings[i])) {
            smp_unquiesce_set(objects, &qset, current_hart);
            return false;
        }
    }
    /* Release process quiesce lock and any remaining entries safely (generation-checked). */
    smp_unquiesce_set(objects, &qset, current_hart);
    if (process.slot < PROCESS_CAPACITY) {
        sibling_term_winner[process.slot] = (struct micros_thread_handle){0, 0};
    }
    return objects->processes[process.slot].live_thread_count == 1U
        && thread_handles_equal(objects->processes[process.slot].sole_thread, survivor);
}

static bool caller_is_active_application(
    const struct micros_kernel_objects *objects,
    const struct micros_syscall_context *context,
    const struct micros_process **process_out,
    const struct micros_thread **thread_out
)
{
    const struct bootstrap_control_state *bootstrap = micros_bootstrap_runtime_state();
    const struct vm_handoff_state *vm = vm_handoff_runtime_state();
    const struct pm_control_state *pm = pm_control_runtime_state();
    const struct micros_process *process;
    const struct micros_thread *thread;

    if (
        bootstrap == NULL
        || bootstrap->phase != BOOTSTRAP_PHASE_SEALED
        || vm == NULL
        || vm->phase != VM_HANDOFF_PHASE_HANDED_OFF
        || process_resolve(objects, context->process, &process)
            != KERNEL_OBJECT_OK
        || thread_resolve(objects, context->current, &thread)
            != KERNEL_OBJECT_OK
        || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
        || context->process.slot >= PROCESS_CAPACITY
        || vm->mappings[context->process.slot].phase != VM_KERNEL_MAPPING_ACTIVE
        || !process_handles_equal(
            vm->mappings[context->process.slot].process, context->process
        )
    ) {
        return false;
    }
    if (
        pm != NULL
        && (
            (pm->exit.phase != PM_CONTROL_EXIT_NONE
                && process_handles_equal(pm->exit.process, context->process))
            || (pm->exec.phase != PM_CONTROL_EXEC_NONE
                && process_handles_equal(pm->exec.caller, context->process))
        )
    ) {
        return false;
    }
    *process_out = process;
    *thread_out = thread;
    return true;
}

static enum syscall_abi_result handle_thread_create(
    struct micros_hart *hart,
    const struct micros_syscall_context *context,
    const struct thread_control_request *req
)
{
    const struct micros_process *process;
    const struct micros_thread *caller_thread;
    struct micros_thread_handle new_thread = {0, 0};
    struct micros_hart_handle target_hart;
    struct micros_user_context child_ctx;
    uintptr_t exec_pa = 0;
    uintptr_t kbot = 0;
    uintptr_t ktop = 0;
    uint64_t token;
    enum syscall_abi_result trans_res;
    enum kernel_object_error obj_err;

    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    if (smp_process_is_quiesced(context->process)) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_WOULD_BLOCK;
    }
    if (
        req->stack_top < MICROS_USER_VIRTUAL_BASE + 16U
        || req->stack_top > USER_VIRTUAL_END
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_ARGUMENT;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    trans_res = translate_user_span(
        context->objects,
        context->process,
        req->entry_pc,
        2U,
        SV39_PERMISSION_EXECUTE,
        &exec_pa
    );
    if (trans_res != SYSCALL_ABI_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return trans_res;
    }
    if (req->output_address != 0U) {
        uintptr_t out_pa = 0;

        trans_res = translate_user_span(
            context->objects,
            context->process,
            req->output_address,
            sizeof(uint64_t),
            SV39_PERMISSION_WRITE,
            &out_pa
        );
        if (trans_res != SYSCALL_ABI_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
            return trans_res;
        }
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    for (unsigned attempt = 0U; attempt < 64U; ++attempt) {
        if (
            process->live_thread_count >= context->objects->max_threads_per_process
            || context->objects->live_thread_count >= THREAD_CAPACITY
        ) {
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
            return SYSCALL_ABI_CAPACITY;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        obj_err = thread_create(context->objects, context->process, &new_thread);
        if (
            attempt + 1U < 64U
            && obj_err == KERNEL_OBJECT_ERROR_EXHAUSTED
            && smp_is_active()
            && context->objects->live_thread_count < THREAD_CAPACITY
        ) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
            for (volatile int spin = 0; spin < 32; ++spin) {
            }
            smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
            if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
                smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
                return SYSCALL_ABI_UNAUTHORIZED;
            }
            continue;
        }
        break;
    }
    if (obj_err == KERNEL_OBJECT_ERROR_EXHAUSTED
        || obj_err == KERNEL_OBJECT_ERROR_THREAD_LIMIT) {
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_CAPACITY;
    }
    if (obj_err != KERNEL_OBJECT_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_STATE;
    }
    if (!user_execution_prepare_thread_stack(new_thread, &kbot, &ktop)) {
        (void)thread_release(context->objects, new_thread);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_STATE;
    }
    (void)micros_runtime_memset(&child_ctx, 0, sizeof(child_ctx));
    child_ctx.sepc = req->entry_pc;
    child_ctx.sp = req->stack_top;
    child_ctx.a0 = req->arg0;
    child_ctx.tp = req->tp_value;
    child_ctx.gp = caller_thread->user_context.gp;
    child_ctx.sstatus =
        (caller_thread->user_context.sstatus & ~(uint64_t)RISCV_SSTATUS_SPP)
        | RISCV_SSTATUS_SPIE;
    if (
        thread_attach_execution_context(
            context->objects, new_thread, kbot, ktop, &child_ctx
        ) != KERNEL_OBJECT_OK
    ) {
        (void)thread_release(context->objects, new_thread);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_STATE;
    }
    context->objects->threads[new_thread.slot].cpu_affinity_mask =
        caller_thread->cpu_affinity_mask;
    target_hart = smp_select_target_hart_for_mask(
        context->objects, hart, caller_thread->cpu_affinity_mask
    );
    smp_rq_lock(target_hart.slot);
    obj_err = thread_scheduler_admit(
        context->objects,
        target_hart,
        new_thread,
        caller_thread->scheduler_priority,
        caller_thread->quantum_counter_ticks,
        true
    );
    smp_rq_unlock(target_hart.slot);
    if (obj_err != KERNEL_OBJECT_OK) {
        (void)thread_detach_execution_context(context->objects, new_thread);
        (void)thread_release(context->objects, new_thread);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_STATE;
    }
    clear_futex_interrupt_pending(new_thread);
    context->objects->threads[new_thread.slot].syscall_trace_flags =
        (uint8_t)(caller_thread->syscall_trace_flags & THREAD_TRACE_SYSCALL_ARMED);
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    token = thread_token_encode(new_thread.slot, new_thread.generation);
    if (req->output_address != 0U) {
        (void)copy_to_user_small(
            context->objects, context->process, req->output_address, &token, sizeof(token)
        );
    }
    smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
    smp_notify_runnable_thread(context->objects, new_thread, hart);
    return SYSCALL_ABI_OK;
}

static void futex_wake_by_key(
    struct micros_kernel_objects *objects,
    struct futex_key key,
    uint32_t max_wake,
    const struct micros_hart *current_hart,
    uint32_t *woken_total_out
)
{
    struct micros_thread_handle woken[PROCESS_MAX_THREADS];
    uint32_t remaining = max_wake;
    uint32_t total = 0U;

    while (remaining > 0U) {
        uint32_t chunk = remaining > PROCESS_MAX_THREADS
            ? (uint32_t)PROCESS_MAX_THREADS
            : remaining;
        size_t n;

        smp_domain_lock_acquire(LOCK_DOMAIN_FUTEX);
        n = futex_wake(
            &futex_table, key, chunk, woken, PROCESS_MAX_THREADS
        );
        smp_domain_lock_release(LOCK_DOMAIN_FUTEX);

        if (n == 0U) {
            break;
        }
        for (size_t i = 0; i < n; ++i) {
            wake_futex_thread(objects, woken[i], SYSCALL_ABI_OK, current_hart);
        }
        total += (uint32_t)n;
        remaining -= (uint32_t)n;
    }
    if (woken_total_out != NULL) {
        *woken_total_out = total;
    }
}

static enum micros_syscall_return handle_thread_exit(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct thread_control_request *req
)
{
    const struct micros_process *process;
    const struct micros_thread *caller_thread;
    struct scheduler_current_ipc_guard guard = {0};
    uintptr_t clear_pa = 0;
    bool has_clear = false;

    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_UNAUTHORIZED;
        return SYSCALL_RETURN_NORMAL;
    }
    if (
        process->live_thread_count <= 1U
        || !thread_ipc_state_is_clear(caller_thread)
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_STATE;
        return SYSCALL_RETURN_NORMAL;
    }
    if (req->clear_tid_address != 0U) {
        enum syscall_abi_result tres;

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        tres = translate_user_span(
            context->objects,
            context->process,
            req->clear_tid_address,
            sizeof(uint32_t),
            SV39_PERMISSION_WRITE,
            &clear_pa
        );
        smp_domain_lock_release(LOCK_DOMAIN_MM);

        if (tres != SYSCALL_ABI_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
            frame->a0 = (uint64_t)(int64_t)tres;
            return SYSCALL_RETURN_NORMAL;
        }
        has_clear = true;
    }
    {
        enum kernel_object_error begin_err;

        smp_rq_lock(context->hart.slot);
        begin_err = scheduler_begin_current_ipc(
            context->objects, context->hart, &guard
        );
        smp_rq_unlock(context->hart.slot);
        if (begin_err != KERNEL_OBJECT_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_STATE;
            return SYSCALL_RETURN_NORMAL;
        }
    }
    if (has_clear) {
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        if (
            translate_user_span(
                context->objects,
                context->process,
                req->clear_tid_address,
                sizeof(uint32_t),
                SV39_PERMISSION_WRITE,
                &clear_pa
            ) == SYSCALL_ABI_OK
        ) {
            __atomic_store_n(
                (uint32_t *)micros_phys_to_virt((uint64_t)clear_pa), 0U, __ATOMIC_RELEASE
            );
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        ensure_futex_initialized();
        futex_wake_by_key(
            context->objects,
            futex_key_private(context->process, req->clear_tid_address),
            UINT32_MAX,
            hart,
            NULL
        );
    }
    if (__atomic_load_n(&futex_table_initialized, __ATOMIC_ACQUIRE)) {
        smp_domain_lock_acquire(LOCK_DOMAIN_FUTEX);
        (void)futex_cancel_thread(&futex_table, context->current);
        smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
    }
    clear_futex_interrupt_pending(context->current);
    context->objects->threads[context->current.slot].signal_frame_pending = false;
    (void)micros_runtime_memset(
        &context->objects->threads[context->current.slot].signal_delivery,
        0,
        sizeof(context->objects->threads[context->current.slot].signal_delivery)
    );
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    {
        enum kernel_object_error rm_err;

        smp_rq_lock(context->hart.slot);
        rm_err = thread_scheduler_remove(context->objects, context->current);
        smp_rq_unlock(context->hart.slot);
        if (
            rm_err != KERNEL_OBJECT_OK
            || thread_detach_execution_context(context->objects, context->current)
                != KERNEL_OBJECT_OK
        ) {
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
            TRAP_PANIC(hart->hardware_id, "thread-exit-detach", frame);
        }
    }
    smp_clear_quiesced_thread(context->current);
    if (thread_release(context->objects, context->current) != KERNEL_OBJECT_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        TRAP_PANIC(hart->hardware_id, "thread-exit-release", frame);
    }
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
    return SYSCALL_RETURN_CAPTURED;
}

static enum micros_syscall_return handle_futex_wait(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct thread_control_request *req
)
{
    const struct micros_process *process;
    const struct micros_thread *caller_thread;
    struct scheduler_current_ipc_guard guard = {0};
    struct futex_key key;
    uintptr_t uaddr_pa = 0;
    uint32_t current_val;
    uint64_t deadline = 0U;
    enum syscall_abi_result tres;

    if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_UNAUTHORIZED;
        return SYSCALL_RETURN_NORMAL;
    }
    if (req->futex_timeout_ns != 0U) {
        uint64_t now = riscv_read_time();
        uint64_t ticks = platform_ns_to_ticks_ceil(req->futex_timeout_ns);

        if (ticks == 0U) {
            ticks = 1U;
        }
        deadline = ticks > UINT64_MAX - now ? UINT64_MAX : now + ticks;
    }
    ensure_futex_initialized();
    /* Hold MM -> FUTEX continuously across VA translation, futex word check, and waiter
     * registration so neither VM reclaim nor a concurrent FUTEX_WAKE can race with us. */
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    tres = translate_user_span(
        context->objects,
        context->process,
        req->futex_uaddr,
        sizeof(uint32_t),
        SV39_PERMISSION_READ,
        &uaddr_pa
    );
    if (tres != SYSCALL_ABI_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        frame->a0 = (uint64_t)(int64_t)tres;
        return SYSCALL_RETURN_NORMAL;
    }
    key = (req->futex_flags & FUTEX_SHARED) != 0U
        ? futex_key_shared((uint64_t)uaddr_pa)
        : futex_key_private(context->process, req->futex_uaddr);
    smp_domain_lock_acquire(LOCK_DOMAIN_FUTEX);
    current_val = __atomic_load_n(
        (const uint32_t *)micros_phys_to_virt_const((uint64_t)uaddr_pa), __ATOMIC_ACQUIRE
    );
    if (current_val != req->futex_expected) {
        smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_WOULD_BLOCK;
        return SYSCALL_RETURN_NORMAL;
    }
    if (consume_futex_interrupt_pending(context->current)) {
        smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_INTERRUPTED;
        return SYSCALL_RETURN_NORMAL;
    }
    frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_OK;
    smp_rq_lock(context->hart.slot);
    if (
        user_execution_store_context(
            context->current, (const struct micros_user_context *)frame
        ) != USER_EXECUTION_OK
        || scheduler_begin_current_ipc(context->objects, context->hart, &guard)
            != KERNEL_OBJECT_OK
    ) {
        smp_rq_unlock(context->hart.slot);
        smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        TRAP_PANIC(hart->hardware_id, "futex-wait-guard", frame);
    }
    if (
        thread_runtime_flags_set(
            context->objects, context->current, THREAD_RTS_FUTEX
        ) != KERNEL_OBJECT_OK
        || thread_runtime_flags_unset(
               context->objects, context->current, THREAD_RTS_INACTIVE
           ) != KERNEL_OBJECT_OK
    ) {
        smp_rq_unlock(context->hart.slot);
        smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        TRAP_PANIC(hart->hardware_id, "futex-wait-register", frame);
    }
    if (context->objects->threads[context->current.slot].voluntary_switches < UINT32_MAX) {
        ++context->objects->threads[context->current.slot].voluntary_switches;
    }
    smp_rq_unlock(context->hart.slot);
    if (!futex_wait_register(&futex_table, context->current, key, deadline)) {
        smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        TRAP_PANIC(hart->hardware_id, "futex-wait-register", frame);
    }
    smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_RETURN_CAPTURED;
}

static enum syscall_abi_result handle_futex_wake(
    struct micros_hart *hart,
    const struct micros_syscall_context *context,
    const struct thread_control_request *req
)
{
    const struct micros_process *process;
    const struct micros_thread *caller_thread;
    struct futex_key key;
    uintptr_t uaddr_pa = 0;
    uint32_t woken = 0U;
    enum syscall_abi_result tres;

    if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    tres = translate_user_span(
        context->objects,
        context->process,
        req->futex_uaddr,
        sizeof(uint32_t),
        SV39_PERMISSION_READ,
        &uaddr_pa
    );
    if (tres != SYSCALL_ABI_OK) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return tres;
    }
    if (req->output_address != 0U) {
        uintptr_t out_pa = 0;

        tres = translate_user_span(
            context->objects,
            context->process,
            req->output_address,
            sizeof(uint32_t),
            SV39_PERMISSION_WRITE,
            &out_pa
        );
        if (tres != SYSCALL_ABI_OK) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return tres;
        }
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    ensure_futex_initialized();
    key = (req->futex_flags & FUTEX_SHARED) != 0U
        ? futex_key_shared((uint64_t)uaddr_pa)
        : futex_key_private(context->process, req->futex_uaddr);
    futex_wake_by_key(context->objects, key, req->futex_max_wake, hart, &woken);
    if (req->output_address != 0U) {
        (void)copy_to_user_small(
            context->objects, context->process, req->output_address, &woken, sizeof(woken)
        );
    }
    return SYSCALL_ABI_OK;
}

static enum syscall_abi_result handle_terminate_siblings(
    struct micros_hart *hart,
    const struct micros_syscall_context *context
)
{
    const struct micros_process *process;
    const struct micros_thread *caller_thread;
    struct micros_endpoint_registry *registry = ipc_runtime_authoritative_registry();
    struct vm_handoff_state *vm = vm_handoff_runtime_authoritative_state();
    const struct pm_control_state *pm = pm_control_runtime_state();
    struct smp_quiesce_set qset;
    struct micros_thread_handle threads[PROCESS_MAX_THREADS];
    size_t count = 0U;
    enum smp_quiesce_result qres;
    bool busy = false;

    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_UNAUTHORIZED;
    }
    if (process->live_thread_count <= 1U) {
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_OK;
    }
    if (
        sibling_term_winner[context->process.slot].generation != 0U
        && !thread_handles_equal(sibling_term_winner[context->process.slot], context->current)
    ) {
        smp_rq_lock(context->hart.slot);
        hart->reschedule_pending = true;
        smp_rq_unlock(context->hart.slot);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_WOULD_BLOCK;
    }
    sibling_term_winner[context->process.slot] = context->current;
    qset.count = 0U;
    qset.process_locked = false;
    qres = smp_quiesce_process(
        context->objects, context->process, hart, context->current, &qset
    );
    if (qres == SMP_QUIESCE_TIMEOUT) {
        sibling_term_winner[context->process.slot] = (struct micros_thread_handle){0, 0};
        smp_rq_lock(context->hart.slot);
        hart->reschedule_pending = true;
        smp_rq_unlock(context->hart.slot);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_WOULD_BLOCK;
    }
    /* Wait while any sibling has an in-flight VM fault or active synchronous VM/PM RPC so we
     * never tear down a thread whose reply_token is actively being processed by VM or PM. */
    if (vm != NULL && context->process.slot < PROCESS_CAPACITY) {
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        if (vm->faults[context->process.slot].state != VM_FAULT_STATE_NONE) {
            busy = true;
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
    }
    if (
        !busy
        && process_collect_live_threads(
               context->objects, context->process, threads, PROCESS_MAX_THREADS, &count
           )
    ) {
        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        for (size_t i = 0; i < count; ++i) {
            const struct micros_thread *t;

            if (thread_handles_equal(threads[i], context->current)) {
                continue;
            }
            t = &context->objects->threads[threads[i].slot];
            if (t->ipc_reply_token == 0U) {
                continue;
            }
            if (vm != NULL && t->ipc_reply_callee == vm->endpoint) {
                busy = true;
                break;
            }
            if (
                pm != NULL
                && t->ipc_reply_callee == pm->endpoint
                && t->ipc_call_type != PM_MESSAGE_WAIT
                && t->ipc_call_type != PM_MESSAGE_SIGSUSPEND
                && t->ipc_call_type != PM_MESSAGE_SIGTIMEDWAIT
            ) {
                busy = true;
                break;
            }
        }
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
    }
    if (busy) {
        if (qres == SMP_QUIESCE_ACTIVE) {
            smp_unquiesce_set(context->objects, &qset, hart);
        }
        sibling_term_winner[context->process.slot] = (struct micros_thread_handle){0, 0};
        smp_rq_lock(context->hart.slot);
        hart->reschedule_pending = true;
        smp_rq_unlock(context->hart.slot);
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_WOULD_BLOCK;
    }
    if (
        !thread_control_terminate_other_threads(
            context->objects, registry, vm, context->process, context->current, hart
        )
    ) {
        if (qres == SMP_QUIESCE_ACTIVE) {
            smp_unquiesce_set(context->objects, &qset, hart);
        }
        sibling_term_winner[context->process.slot] = (struct micros_thread_handle){0, 0};
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        return SYSCALL_ABI_STATE;
    }
    if (qres == SMP_QUIESCE_ACTIVE) {
        smp_unquiesce_set(context->objects, &qset, hart);
    }
    smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
    return SYSCALL_ABI_OK;
}

enum micros_syscall_return thread_control_handle_captured_user_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_context *context,
    const struct syscall_arguments *arguments
)
{
    struct thread_control_request req;
    enum syscall_abi_result result;

    result = thread_control_decode(arguments, &req);
    if (result != SYSCALL_ABI_OK) {
        frame->a0 = (uint64_t)(int64_t)result;
        return SYSCALL_RETURN_NORMAL;
    }
    switch (req.command) {
    case THREAD_CONTROL_CREATE:
        result = handle_thread_create(hart, context, &req);
        frame->a0 = (uint64_t)(int64_t)result;
        return SYSCALL_RETURN_NORMAL;
    case THREAD_CONTROL_EXIT:
        return handle_thread_exit(hart, frame, context, &req);
    case THREAD_CONTROL_YIELD: {
        const struct micros_process *process;
        const struct micros_thread *caller_thread;

        if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_UNAUTHORIZED;
            return SYSCALL_RETURN_NORMAL;
        }
        context->objects->threads[context->current.slot].remaining_counter_ticks = 0U;
        if (context->objects->threads[context->current.slot].voluntary_switches < UINT32_MAX) {
            ++context->objects->threads[context->current.slot].voluntary_switches;
        }
        smp_rq_lock(context->hart.slot);
        hart->reschedule_pending = true;
        smp_rq_unlock(context->hart.slot);
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_OK;
        return SYSCALL_RETURN_NORMAL;
    }
    case THREAD_CONTROL_FUTEX_WAIT:
        return handle_futex_wait(hart, frame, context, &req);
    case THREAD_CONTROL_FUTEX_WAKE:
        result = handle_futex_wake(hart, context, &req);
        frame->a0 = (uint64_t)(int64_t)result;
        return SYSCALL_RETURN_NORMAL;
    case THREAD_CONTROL_SELF: {
        const struct micros_process *process;
        const struct micros_thread *caller_thread;
        struct thread_self_info info;

        if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_UNAUTHORIZED;
            return SYSCALL_RETURN_NORMAL;
        }
        info.token = thread_token_encode(
            context->current.slot, context->current.generation
        );
        info.live_thread_count = (uint32_t)process->live_thread_count;
        info.reserved = 0U;
        result = copy_to_user_small(
            context->objects, context->process, req.output_address, &info, sizeof(info)
        );
        frame->a0 = (uint64_t)(int64_t)result;
        return SYSCALL_RETURN_NORMAL;
    }
    case THREAD_CONTROL_TERMINATE_SIBLINGS:
        result = handle_terminate_siblings(hart, context);
        frame->a0 = (uint64_t)(int64_t)result;
        return SYSCALL_RETURN_NORMAL;
    case THREAD_CONTROL_INTERRUPT: {
        const struct micros_process *process;
        const struct micros_thread *caller_thread;
        const struct micros_thread *target_thread;
        struct micros_thread_handle target = {
            .slot = thread_token_slot(req.target_thread_token),
            .generation = thread_token_generation(req.target_thread_token),
        };

        if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_UNAUTHORIZED;
            return SYSCALL_RETURN_NORMAL;
        }
        if (
            thread_resolve(context->objects, target, &target_thread)
                != KERNEL_OBJECT_OK
            || !process_handles_equal(target_thread->owner, context->process)
        ) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_STATE;
            return SYSCALL_RETURN_NORMAL;
        }
        (void)thread_control_cancel_futex_for_signal(
            context->objects, target, hart
        );
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_OK;
        return SYSCALL_RETURN_NORMAL;
    }
    case THREAD_CONTROL_CPUTIME: {
        const struct micros_process *process;
        const struct micros_thread *caller_thread;
        const struct micros_thread *target_thread;
        struct micros_thread_handle target;
        uint64_t ticks;
        uint64_t cpu_ns;

        if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_UNAUTHORIZED;
            return SYSCALL_RETURN_NORMAL;
        }
        if (req.target_thread_token == 0U) {
            target = context->current;
            target_thread = caller_thread;
        } else {
            target = (struct micros_thread_handle){
                .slot = thread_token_slot(req.target_thread_token),
                .generation = thread_token_generation(req.target_thread_token),
            };
            if (
                thread_resolve(context->objects, target, &target_thread)
                    != KERNEL_OBJECT_OK
                || !process_handles_equal(target_thread->owner, context->process)
            ) {
                frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_STATE;
                return SYSCALL_RETURN_NORMAL;
            }
        }
        if (
            target_thread->scheduler_assigned
            && target_thread->scheduler_hart.slot < HART_CAPACITY
        ) {
            size_t th_slot = target_thread->scheduler_hart.slot;
            const struct micros_hart *h = &context->objects->harts[th_slot];
            uint64_t now_counter;

            smp_rq_lock(th_slot);
            ticks = target_thread->cpu_counter_ticks;
            now_counter = riscv_read_time();
            if (
                h->slot_state == KERNEL_OBJECT_SLOT_LIVE
                && h->accounting_owner == SCHEDULER_ACCOUNTING_THREAD
                && thread_handles_equal(h->accounted_thread, target)
                && now_counter > h->accounting_started_at
            ) {
                uint64_t live_delta = now_counter - h->accounting_started_at;

                ticks = UINT64_MAX - ticks < live_delta ? UINT64_MAX : ticks + live_delta;
            }
            smp_rq_unlock(th_slot);
        } else {
            ticks = target_thread->cpu_counter_ticks;
        }
        cpu_ns = platform_ticks_to_ns(ticks);
        result = copy_to_user_small(
            context->objects, context->process, req.output_address, &cpu_ns, sizeof(cpu_ns)
        );
        frame->a0 = (uint64_t)(int64_t)result;
        return SYSCALL_RETURN_NORMAL;
    }
    case THREAD_CONTROL_GETCPU: {
        struct micros_hart_handle hh = kernel_object_runtime_hart_handle(hart);

        frame->a0 = (uint64_t)(hh.generation != 0U ? hh.slot : 0U);
        return SYSCALL_RETURN_NORMAL;
    }
    case THREAD_CONTROL_GET_AFFINITY: {
        const struct micros_process *process;
        const struct micros_thread *caller_thread;
        uint64_t eff_mask;

        if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_UNAUTHORIZED;
            return SYSCALL_RETURN_NORMAL;
        }
        eff_mask = smp_affinity_effective_mask(
            caller_thread->cpu_affinity_mask, micros_smp_online_slot_mask()
        );
        frame->a0 = eff_mask;
        return SYSCALL_RETURN_NORMAL;
    }
    case THREAD_CONTROL_SET_AFFINITY: {
        const struct micros_process *process;
        const struct micros_thread *caller_thread;
        uint64_t eff_mask = 0U;

        smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
        if (!caller_is_active_application(context->objects, context, &process, &caller_thread)) {
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_UNAUTHORIZED;
            return SYSCALL_RETURN_NORMAL;
        }
        if (!smp_set_thread_affinity(
                context->objects, context->current, req.affinity_mask, hart, &eff_mask
            )) {
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
            frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
            return SYSCALL_RETURN_NORMAL;
        }
        if (process->live_thread_count == 1U) {
            uint64_t stored = 0U;
            (void)smp_affinity_canonicalize(
                req.affinity_mask, micros_smp_online_slot_mask(), &stored, NULL
            );
            context->objects->processes[context->process.slot].default_cpu_affinity = stored;
        }
        smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        frame->a0 = eff_mask;
        return SYSCALL_RETURN_NORMAL;
    }
    default:
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_ARGUMENT;
        return SYSCALL_RETURN_NORMAL;
    }
}

bool thread_control_try_bkl_free_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    const struct micros_kernel_objects *objects;
    struct micros_hart_handle hh;
    struct micros_thread_handle cur;
    const struct micros_thread *thread;
    const struct micros_process *process;
    size_t hart_slot;

    if (
        !smp_is_active()
        || hart == NULL
        || frame == NULL
        || frame->a7 != SYSCALL_ABI_THREAD_CONTROL
    ) {
        return false;
    }
    if (
        frame->a0 != THREAD_CONTROL_GETCPU
        && frame->a0 != THREAD_CONTROL_GET_AFFINITY
        && frame->a0 != THREAD_CONTROL_FUTEX_WAKE
    ) {
        return false;
    }
    objects = kernel_object_runtime_registry();
    if (objects == NULL) {
        return false;
    }
    hh = kernel_object_runtime_hart_handle(hart);
    if (hh.generation == 0U || hh.slot >= HART_CAPACITY) {
        return false;
    }
    hart_slot = hh.slot;

    if (frame->a0 == THREAD_CONTROL_GETCPU) {
        if (
            frame->a1 != 0U || frame->a2 != 0U || frame->a3 != 0U
            || frame->a4 != 0U || frame->a5 != 0U || frame->a6 != 0U
        ) {
            return false;
        }
        cur = hart->current_thread;
        if (cur.generation == 0U || cur.slot >= THREAD_CAPACITY) {
            return false;
        }
        thread = &objects->threads[cur.slot];
        if (
            thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || thread->generation != cur.generation
            || thread->syscall_trace_flags != 0U
            || thread->signal_frame_pending
            || smp_thread_is_quiesced(cur)
            || smp_process_is_quiesced(thread->owner)
        ) {
            return false;
        }
        perf_runtime_record_syscall(hart, SYSCALL_ABI_THREAD_CONTROL);
        smp_lock_note_bkl_bypass_syscall(smp_lock_table_global());
        frame->sepc += 4U;
        frame->a0 = (uint64_t)hart_slot;
        return true;
    }

    if (frame->a0 == THREAD_CONTROL_GET_AFFINITY) {
        uint64_t eff_mask;

        if (
            frame->a1 != 0U || frame->a2 != 0U || frame->a3 != 0U
            || frame->a4 != 0U || frame->a5 != 0U || frame->a6 != 0U
        ) {
            return false;
        }
        smp_rq_lock(hart_slot);
        cur = hart->current_thread;
        if (cur.generation == 0U || cur.slot >= THREAD_CAPACITY) {
            smp_rq_unlock(hart_slot);
            return false;
        }
        thread = &objects->threads[cur.slot];
        if (
            thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || thread->generation != cur.generation
            || thread->syscall_trace_flags != 0U
            || thread->signal_frame_pending
            || smp_thread_is_quiesced(cur)
            || thread->owner.slot >= PROCESS_CAPACITY
            || smp_process_is_quiesced(thread->owner)
        ) {
            smp_rq_unlock(hart_slot);
            return false;
        }
        process = &objects->processes[thread->owner.slot];
        if (
            process->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || process->generation != thread->owner.generation
            || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
        ) {
            smp_rq_unlock(hart_slot);
            return false;
        }
        eff_mask = smp_affinity_effective_mask(
            thread->cpu_affinity_mask, micros_smp_online_slot_mask()
        );
        smp_rq_unlock(hart_slot);
        perf_runtime_record_syscall(hart, SYSCALL_ABI_THREAD_CONTROL);
        smp_lock_note_bkl_bypass_syscall(smp_lock_table_global());
        frame->sepc += 4U;
        frame->a0 = eff_mask;
        return true;
    }

    /* Fast path for uncontended private FUTEX_WAKE (e.g. pthread_mutex_unlock):
     * validates uaddr under MM lock and checks futex table under FUTEX lock,
     * completely bypassing MICROS_LOCK_DOMAIN_KERNEL. */
    if (
        frame->a0 == THREAD_CONTROL_FUTEX_WAKE
        && frame->a1 != 0U
        && (frame->a1 & 3U) == 0U
        && frame->a2 <= UINT32_MAX
        && frame->a3 == FUTEX_PRIVATE
        && frame->a4 == 0U
        && frame->a5 == 0U
        && frame->a6 == 0U
    ) {
        uintptr_t uaddr_pa = 0U;
        enum syscall_abi_result tres;
        bool empty = false;

        cur = hart->current_thread;
        if (cur.generation == 0U || cur.slot >= THREAD_CAPACITY) {
            return false;
        }
        thread = &objects->threads[cur.slot];
        if (
            thread->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || thread->generation != cur.generation
            || thread->syscall_trace_flags != 0U
            || thread->signal_frame_pending
            || smp_thread_is_quiesced(cur)
            || thread->owner.slot >= PROCESS_CAPACITY
            || smp_process_is_quiesced(thread->owner)
        ) {
            return false;
        }
        process = &objects->processes[thread->owner.slot];
        if (
            process->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || process->generation != thread->owner.generation
            || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
        ) {
            return false;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        tres = translate_user_span(
            objects, thread->owner, frame->a1, sizeof(uint32_t),
            SV39_PERMISSION_READ, &uaddr_pa
        );
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (tres != SYSCALL_ABI_OK) {
            return false;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_FUTEX);
        empty = (
            !__atomic_load_n(&futex_table_initialized, __ATOMIC_ACQUIRE)
            || !futex_has_waiter(
                &futex_table, futex_key_private(thread->owner, frame->a1)
            )
        );
        smp_domain_lock_release(LOCK_DOMAIN_FUTEX);
        if (!empty) {
            return false;
        }
        perf_runtime_record_syscall(hart, SYSCALL_ABI_THREAD_CONTROL);
        smp_lock_note_bkl_bypass_futex_wake(smp_lock_table_global());
        smp_lock_note_bkl_bypass_syscall(smp_lock_table_global());
        frame->sepc += 4U;
        frame->a0 = (uint64_t)(int64_t)SYSCALL_ABI_OK;
        return true;
    }
    return false;
}

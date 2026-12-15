#include "kernel/ipc/ipc_syscall.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/trap_context.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/ipc/ipc_filter.h"
#include "kernel/ipc/ipc_internal.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/perf/perf_runtime.h"
#include "kernel/scheduler/scheduler_core_internal.h"
#include "kernel/smp/smp_lock.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/ipc_abi.h"
#include "micros/ipc_buffer.h"
#include "micros/kernel_object_runtime.h"

static bool ipc_fast_capture_endpoint(uint64_t value, micros_endpoint_t *endpoint)
{
    if (endpoint == NULL || value > UINT32_MAX) {
        return false;
    }
    *endpoint = (micros_endpoint_t)value;
    return true;
}

static bool ipc_fast_admit_current_locked(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle cur,
    struct ipc_participant *participant
)
{
    struct micros_thread *thread;
    const struct micros_process *process;
    const struct micros_endpoint_record *record;

    if (cur.generation == 0U || cur.slot >= MICROS_THREAD_CAPACITY) {
        return false;
    }
    thread = &objects->threads[cur.slot];
    if (
        thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || thread->generation != cur.generation
        || thread->runtime_flags != 0U
        || thread->syscall_trace_flags != 0U
        || thread->signal_frame_pending
        || thread->ipc_delivery_pending
        || thread->ipc_queue_kind != MICROS_IPC_QUEUE_NONE
        || thread->ipc_reply_phase != MICROS_IPC_REPLY_PHASE_NONE
        || micros_smp_thread_is_quiesced(cur)
        || thread->owner.generation == 0U
        || thread->owner.slot >= MICROS_PROCESS_CAPACITY
        || micros_smp_process_is_quiesced(thread->owner)
    ) {
        return false;
    }
    process = &objects->processes[thread->owner.slot];
    if (
        process->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || process->generation != thread->owner.generation
        || process->primary_endpoint == MICROS_ENDPOINT_NONE
    ) {
        return false;
    }
    record = &registry->endpoints[thread->owner.slot];
    if (
        record->state != MICROS_ENDPOINT_STATE_ACTIVE
        || record->value != process->primary_endpoint
        || record->owner.slot != thread->owner.slot
        || record->owner.generation != thread->owner.generation
    ) {
        return false;
    }
    participant->handle = cur;
    participant->thread = thread;
    participant->endpoint.record = record;
    participant->endpoint.process = process;
    return true;
}

static bool ipc_fast_wake_target_common(
    struct micros_kernel_objects *objects,
    struct micros_hart *self_hart,
    size_t self_slot,
    const struct micros_thread *caller_thread,
    struct micros_thread_handle target_handle,
    uint32_t expected_rts_flag,
    struct micros_endpoint_record *unlink_endpoint,
    struct micros_thread_handle unlink_prev,
    const struct micros_ipc_message *msg,
    bool clear_reply_state,
    size_t *wake_slot_out
)
{
    struct micros_thread *target;
    struct micros_hart *target_hart;
    size_t target_slot;

    if (target_handle.generation == 0U || target_handle.slot >= MICROS_THREAD_CAPACITY) {
        return false;
    }
    target = &objects->threads[target_handle.slot];
    if (
        target->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || target->generation != target_handle.generation
        || target->runtime_flags != expected_rts_flag
        || !target->scheduler_assigned
        || target->ipc_delivery_pending
        || ipc_thread_is_current(objects, target_handle)
        || micros_smp_thread_is_quiesced(target_handle)
        || target->owner.slot >= MICROS_PROCESS_CAPACITY
        || micros_smp_process_is_quiesced(target->owner)
        || target->scheduler_hart.generation == 0U
        || target->scheduler_hart.slot >= MICROS_HART_CAPACITY
    ) {
        return false;
    }
    target_slot = target->scheduler_hart.slot;
    target_hart = &objects->harts[target_slot];
    if (
        target_hart->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || target_hart->generation != target->scheduler_hart.generation
    ) {
        return false;
    }
    /* Preserve immediate same-hart priority preemption via BKL fallback. */
    if (
        target_slot == self_slot
        && target->scheduler_priority < caller_thread->scheduler_priority
    ) {
        return false;
    }
    struct micros_scheduler_ipc_wake_plan wake_plan;
    enum micros_scheduler_accounting_owner target_acct;
    (void)self_hart;
    micros_smp_rq_lock(target_slot);
    target_acct = __atomic_load_n(&target_hart->accounting_owner, __ATOMIC_ACQUIRE);
    if (
        target->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || target->generation != target_handle.generation
        || !target->scheduler_assigned
        || target->scheduler_hart.slot != target_slot
        || target->scheduler_hart.generation != target_hart->generation
        || (target_slot == self_slot
            && target->scheduler_priority < caller_thread->scheduler_priority)
        || micros_smp_thread_is_quiesced(target_handle)
        || micros_smp_process_is_quiesced(target->owner)
        || (target_slot != self_slot
            && target_acct != MICROS_SCHEDULER_ACCOUNTING_THREAD
            && target_acct != MICROS_SCHEDULER_ACCOUNTING_IDLE)
        || micros_scheduler_prepare_ipc_wake(
            objects, target_handle, expected_rts_flag, &wake_plan
        ) != MICROS_KERNEL_OBJECT_OK
        || (wake_plan.resulting_flags == 0U && wake_plan.hart.slot != target_slot)
    ) {
        micros_smp_rq_unlock(target_slot);
        return false;
    }
    if (unlink_endpoint != NULL) {
        ipc_unlink_thread(
            objects, unlink_prev, target_handle,
            &unlink_endpoint->receiver_head, &unlink_endpoint->receiver_tail
        );
        target->ipc_queue_kind = MICROS_IPC_QUEUE_NONE;
        target->ipc_next.slot = 0U;
        target->ipc_next.generation = 0U;
        target->ipc_receive_source = 0U;
    }
    ipc_stage_delivery(target, target->ipc_receive_buffer, msg);
    if (clear_reply_state) {
        target->ipc_reply_token = 0U;
        target->ipc_reply_callee = 0U;
        target->ipc_reply_phase = MICROS_IPC_REPLY_PHASE_NONE;
        target->ipc_call_type = 0U;
        target->ipc_request_receiver = (struct micros_thread_handle){0U, 0U};
    }
    micros_scheduler_commit_ipc_wake_prevalidated(objects, &wake_plan);
    if (target_slot != self_slot) {
        target_hart->reschedule_pending = true;
    }
    micros_smp_rq_unlock(target_slot);
    *wake_slot_out = target_slot;
    return true;
}

static void ipc_fast_kick_woken(
    struct micros_hart *self_hart,
    size_t self_slot,
    size_t woken_slot
)
{
    if (woken_slot != self_slot) {
        micros_smp_send_reschedule_ipi_to_slot(woken_slot);
    } else {
        micros_smp_kick_idle_hart(self_hart);
    }
}

static __attribute__((noinline)) bool ipc_fast_notify(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_hart *hart,
    size_t self_slot,
    struct micros_thread_handle cur,
    struct micros_trap_frame *frame
)
{
    const struct micros_ipc_filter_registry *filter_reg =
        micros_ipc_filter_bound_runtime_registry();
    struct ipc_participant notifier;
    struct micros_endpoint_selection target;
    struct ipc_queue_selection receiver;
    struct micros_endpoint_record *destination;
    struct micros_ipc_message notification;
    micros_endpoint_t dest_ep = MICROS_ENDPOINT_NONE;
    uint64_t event_mask = frame->a1;
    size_t source_slot;
    size_t woken_slot = self_slot;
    bool woke = false;
    enum micros_ipc_error err;

    if (
        frame->a2 != 0U || frame->a3 != 0U || event_mask == 0U
        || !ipc_fast_capture_endpoint(frame->a0, &dest_ep)
    ) {
        return false;
    }
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    if (!ipc_fast_admit_current_locked(registry, objects, cur, &notifier)) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        return false;
    }
    if (
        ipc_admit_active_endpoint(registry, objects, dest_ep, &target) != MICROS_IPC_OK
        || micros_privilege_profile_allows_target(
            registry, (uint8_t)notifier.endpoint.process->privilege_profile,
            MICROS_PRIVILEGE_OPERATION_NOTIFY, (uint8_t)target.process->privilege_profile
        ) != MICROS_ENDPOINT_OK
    ) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        return false;
    }
    destination = &registry->endpoints[target.record->owner.slot];
    source_slot = notifier.endpoint.record->owner.slot;
    ipc_clear_message(&notification);
    notification.source = notifier.endpoint.record->value;
    notification.type = MICROS_IPC_TYPE_KERNEL_NOTIFICATION;
    notification.payload[0] = (uint8_t)(event_mask & 0xffU);
    notification.payload[1] = (uint8_t)((event_mask >> 8) & 0xffU);
    notification.payload[2] = (uint8_t)((event_mask >> 16) & 0xffU);
    notification.payload[3] = (uint8_t)((event_mask >> 24) & 0xffU);
    notification.payload[4] = (uint8_t)((event_mask >> 32) & 0xffU);
    notification.payload[5] = (uint8_t)((event_mask >> 40) & 0xffU);
    notification.payload[6] = (uint8_t)((event_mask >> 48) & 0xffU);
    notification.payload[7] = (uint8_t)((event_mask >> 56) & 0xffU);

    err = ipc_select_queue_filtered(
        registry, filter_reg, objects, &target, MICROS_IPC_QUEUE_RECEIVER,
        notifier.endpoint.record->value, MICROS_IPC_TYPE_KERNEL_NOTIFICATION, &receiver
    );
    if (err == MICROS_IPC_OK) {
        if (!ipc_fast_wake_target_common(
            objects, hart, self_slot, notifier.thread, receiver.handle,
            MICROS_THREAD_RTS_IPC_RECEIVE, destination, receiver.previous,
            &notification, false, &woken_slot
        )) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return false;
        }
        woke = true;
    } else if (err == MICROS_IPC_ERROR_NOT_READY) {
        if (
            ((destination->pending_notification_sources & (UINT64_C(1) << source_slot)) != 0U)
                != (destination->pending_events[source_slot] != 0U)
        ) {
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return false;
        }
        destination->pending_events[source_slot] |= event_mask;
        destination->pending_notification_sources |= (UINT64_C(1) << source_slot);
    } else {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        return false;
    }
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    if (woke) {
        ipc_fast_kick_woken(hart, self_slot, woken_slot);
    }
    frame->a0 = (uint64_t)(int64_t)MICROS_IPC_ABI_OK;
    return true;
}

static __attribute__((noinline)) bool ipc_fast_reply(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_hart *hart,
    size_t self_slot,
    struct micros_thread_handle cur,
    struct micros_process_handle process,
    struct micros_trap_frame *frame
)
{
    struct micros_ipc_message user_msg;
    struct micros_ipc_message canonical;
    struct ipc_participant replier;
    struct micros_thread_handle caller_handle;
    struct micros_thread *caller;
    const struct micros_endpoint_record *caller_ep;
    uint64_t reply_token = frame->a0;
    uint16_t slot = 0U;
    size_t woken_slot = self_slot;
    enum micros_ipc_buffer_error berr;

    if (
        frame->a2 != 0U || frame->a3 != 0U || reply_token == 0U
        || micros_bootstrap_runtime_is_active_controller(process)
        || !micros_endpoint_reply_token_slot(reply_token, &slot)
    ) {
        return false;
    }
    /* Rank 1: snapshot 64-byte reply message under MM lock. */
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    berr = micros_ipc_buffer_snapshot(process, frame->a1, MICROS_IPC_BUFFER_READ, &user_msg);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    if (berr != MICROS_IPC_BUFFER_OK || (user_msg.type & MICROS_IPC_TYPE_KERNEL_MASK) != 0U) {
        return false;
    }

    /* Rank 3 -> Rank 4: validate reply token & wake caller under IPC -> RQ. */
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    if (
        !ipc_fast_admit_current_locked(registry, objects, cur, &replier)
        || micros_privilege_profile_allows_operation(
            registry, (uint8_t)replier.endpoint.process->privilege_profile,
            MICROS_PRIVILEGE_OPERATION_REPLY
        ) != MICROS_ENDPOINT_OK
    ) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        return false;
    }
    caller = &objects->threads[slot];
    if (
        caller->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || caller->ipc_reply_token != reply_token
        || caller->ipc_reply_phase != MICROS_IPC_REPLY_PHASE_RETURNED
        || caller->ipc_queue_kind != MICROS_IPC_QUEUE_NONE
        || caller->runtime_flags != MICROS_THREAD_RTS_IPC_REPLY
        || caller->ipc_reply_callee != replier.endpoint.record->value
        || caller->owner.slot >= MICROS_PROCESS_CAPACITY
    ) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        return false;
    }
    caller_handle = (struct micros_thread_handle){slot, caller->generation};
    caller_ep = &registry->endpoints[caller->owner.slot];
    if (
        caller_ep->state != MICROS_ENDPOINT_STATE_ACTIVE
        || caller_ep->owner.slot != caller->owner.slot
        || caller_ep->owner.generation != caller->owner.generation
    ) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        return false;
    }
    ipc_canonicalize_message(&canonical, &user_msg, replier.endpoint.record->value, 0U);
    if (!ipc_fast_wake_target_common(
        objects, hart, self_slot, replier.thread, caller_handle,
        MICROS_THREAD_RTS_IPC_REPLY, NULL, (struct micros_thread_handle){0U, 0U},
        &canonical, true, &woken_slot
    )) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        return false;
    }
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    ipc_fast_kick_woken(hart, self_slot, woken_slot);
    frame->a0 = (uint64_t)(int64_t)MICROS_IPC_ABI_OK;
    return true;
}

static __attribute__((noinline)) bool ipc_fast_send(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_hart *hart,
    size_t self_slot,
    struct micros_thread_handle cur,
    struct micros_process_handle process,
    struct micros_trap_frame *frame,
    bool nonblocking
)
{
    const struct micros_ipc_filter_registry *filter_reg =
        micros_ipc_filter_bound_runtime_registry();
    struct micros_ipc_message user_msg;
    struct micros_ipc_message canonical;
    struct ipc_participant sender;
    struct micros_endpoint_selection target;
    struct ipc_queue_selection receiver;
    struct micros_endpoint_record *destination;
    micros_endpoint_t dest_ep = MICROS_ENDPOINT_NONE;
    uint32_t priv_op = nonblocking
        ? MICROS_PRIVILEGE_OPERATION_SENDNB : MICROS_PRIVILEGE_OPERATION_SEND;
    size_t woken_slot = self_slot;
    enum micros_ipc_buffer_error berr;
    enum micros_ipc_error err;

    if (frame->a2 != 0U || frame->a3 != 0U || !ipc_fast_capture_endpoint(frame->a0, &dest_ep)) {
        return false;
    }
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    berr = micros_ipc_buffer_snapshot(process, frame->a1, MICROS_IPC_BUFFER_READ, &user_msg);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    if (berr != MICROS_IPC_BUFFER_OK || (user_msg.type & MICROS_IPC_TYPE_KERNEL_MASK) != 0U) {
        return false;
    }

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    if (!ipc_fast_admit_current_locked(registry, objects, cur, &sender)) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        return false;
    }
    if (
        ipc_admit_active_endpoint(registry, objects, dest_ep, &target) != MICROS_IPC_OK
        || micros_privilege_profile_allows_target(
            registry, (uint8_t)sender.endpoint.process->privilege_profile,
            priv_op, (uint8_t)target.process->privilege_profile
        ) != MICROS_ENDPOINT_OK
    ) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        return false;
    }
    err = ipc_select_queue_filtered(
        registry, filter_reg, objects, &target, MICROS_IPC_QUEUE_RECEIVER,
        sender.endpoint.record->value, user_msg.type, &receiver
    );
    if (err == MICROS_IPC_ERROR_NOT_READY) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        if (nonblocking) {
            frame->a0 = (uint64_t)(int64_t)MICROS_SYSCALL_ABI_WOULD_BLOCK;
            return true;
        }
        return false;
    }
    if (err != MICROS_IPC_OK) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        return false;
    }
    destination = &registry->endpoints[target.record->owner.slot];
    ipc_canonicalize_message(&canonical, &user_msg, sender.endpoint.record->value, 0U);
    if (!ipc_fast_wake_target_common(
        objects, hart, self_slot, sender.thread, receiver.handle,
        MICROS_THREAD_RTS_IPC_RECEIVE, destination, receiver.previous,
        &canonical, false, &woken_slot
    )) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        return false;
    }
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    ipc_fast_kick_woken(hart, self_slot, woken_slot);
    frame->a0 = (uint64_t)(int64_t)MICROS_IPC_ABI_OK;
    return true;
}

static __attribute__((noinline)) bool ipc_fast_receive_notification(
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    struct micros_thread_handle cur,
    struct micros_process_handle process,
    struct micros_trap_frame *frame
)
{
    const struct micros_ipc_filter_registry *filter_reg =
        micros_ipc_filter_bound_runtime_registry();
    struct ipc_participant receiver;
    struct ipc_pending_notification_plan plan;
    struct micros_endpoint_record *destination;
    micros_endpoint_t source = MICROS_ENDPOINT_NONE;
    uint64_t receive_buffer = frame->a1;
    enum micros_ipc_error err;

    if (
        frame->a2 != 0U || frame->a3 != 0U
        || receive_buffer == 0U || (receive_buffer % 8U) != 0U
        || !ipc_fast_capture_endpoint(frame->a0, &source)
        || source == MICROS_ENDPOINT_NONE
    ) {
        return false;
    }
    /* Strict ascending lock order: MM (rank 1) -> IPC (rank 3). */
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    if (
        !ipc_fast_admit_current_locked(registry, objects, cur, &receiver)
        || micros_privilege_profile_allows_operation(
            registry, (uint8_t)receiver.endpoint.process->privilege_profile,
            MICROS_PRIVILEGE_OPERATION_RECEIVE
        ) != MICROS_ENDPOINT_OK
    ) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return false;
    }
    /* Kernel alarms outrank notifications; let BKL path handle any pending alarm. */
    if (
        filter_reg != NULL
        && filter_reg->endpoints[receiver.endpoint.record->owner.slot].alarm_pending != 0U
    ) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return false;
    }
    ipc_clear_bytes(&plan, sizeof(plan));
    err = ipc_find_pending_notification_filtered(
        registry, filter_reg, objects, receiver.endpoint.record, source, &plan
    );
    if (err != MICROS_IPC_OK) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return false;
    }
    if (micros_ipc_buffer_write(process, receive_buffer, &plan.message) != MICROS_IPC_BUFFER_OK) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return false;
    }
    destination = &registry->endpoints[receiver.endpoint.record->owner.slot];
    ipc_consume_pending_notification(destination, &plan);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    frame->a0 = (uint64_t)(int64_t)MICROS_IPC_ABI_OK;
    return true;
}

bool micros_ipc_try_bkl_free_ecall(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    const struct micros_bootstrap_control_state *bootstrap;
    const struct micros_vm_handoff_state *vm;
    const struct micros_frame_ownership *ledger;
    struct micros_kernel_objects *objects;
    struct micros_endpoint_registry *registry;
    struct micros_hart_handle hh;
    struct micros_thread_handle cur;
    struct micros_process_handle process;
    const struct micros_thread *thread;
    bool handled = false;

    if (
        !micros_smp_is_active()
        || hart == NULL
        || frame == NULL
        || (
            frame->a7 != MICROS_IPC_ABI_NOTIFY
            && frame->a7 != MICROS_IPC_ABI_REPLY
            && frame->a7 != MICROS_IPC_ABI_SENDNB
            && frame->a7 != MICROS_IPC_ABI_SEND
            && frame->a7 != MICROS_IPC_ABI_RECEIVE
        )
    ) {
        return false;
    }
    bootstrap = micros_bootstrap_runtime_state();
    vm = micros_vm_handoff_runtime_state();
    ledger = micros_frame_ownership_runtime_ledger();
    objects = micros_kernel_object_runtime_authoritative_registry();
    registry = micros_ipc_runtime_authoritative_registry();
    if (
        bootstrap == NULL
        || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        || vm == NULL
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || ledger == NULL
        || ledger->phase != MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF
        || objects == NULL
        || registry == NULL
    ) {
        return false;
    }
    hh = micros_kernel_object_runtime_hart_handle(hart);
    if (hh.generation == 0U || hh.slot >= MICROS_HART_CAPACITY) {
        return false;
    }
    cur = hart->current_thread;
    if (cur.generation == 0U || cur.slot >= MICROS_THREAD_CAPACITY) {
        return false;
    }
    thread = &objects->threads[cur.slot];
    if (
        thread->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
        || thread->generation != cur.generation
        || thread->syscall_trace_flags != 0U
        || thread->signal_frame_pending
        || thread->owner.generation == 0U
        || thread->owner.slot >= MICROS_PROCESS_CAPACITY
    ) {
        return false;
    }
    process = thread->owner;

    switch (frame->a7) {
    case MICROS_IPC_ABI_NOTIFY:
        handled = ipc_fast_notify(registry, objects, hart, hh.slot, cur, frame);
        break;
    case MICROS_IPC_ABI_REPLY:
        handled = ipc_fast_reply(registry, objects, hart, hh.slot, cur, process, frame);
        break;
    case MICROS_IPC_ABI_SENDNB:
        handled = ipc_fast_send(registry, objects, hart, hh.slot, cur, process, frame, true);
        break;
    case MICROS_IPC_ABI_SEND:
        handled = ipc_fast_send(registry, objects, hart, hh.slot, cur, process, frame, false);
        break;
    case MICROS_IPC_ABI_RECEIVE:
        handled = ipc_fast_receive_notification(registry, objects, cur, process, frame);
        break;
    default:
        return false;
    }
    if (!handled) {
        return false;
    }
    micros_perf_runtime_record_syscall(hart, frame->a7);
    micros_smp_lock_note_bkl_bypass_ipc(micros_smp_lock_table_global());
    micros_smp_lock_note_bkl_bypass_syscall(micros_smp_lock_table_global());
    frame->sepc += 4U;
    return true;
}

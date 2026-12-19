#ifndef SCHEDULER_CORE_H
#define SCHEDULER_CORE_H

#include <stdint.h>

#include "micros/kernel_objects.h"

enum scheduler_return_action {
    SCHEDULER_RETURN_KEEP_CURRENT = 0,
    SCHEDULER_RETURN_SELECT_THREAD,
    SCHEDULER_RETURN_ENTER_IDLE,
};

struct scheduler_return_patch {
    struct thread_handle thread;
    struct thread_handle next;
};

struct scheduler_return_queue {
    uint8_t priority;
    uint8_t patch_count;
    uint16_t renew_count;
    struct thread_handle before_head;
    struct thread_handle before_tail;
    struct thread_handle after_head;
    struct thread_handle after_tail;
    struct thread_handle renew_first;
    struct scheduler_return_patch patches[3];
};

struct scheduler_return_plan {
    struct hart_handle hart;
    struct thread_handle outgoing;
    struct thread_handle selected;
    enum scheduler_return_action action;
    bool repair_preempted;
    bool renew_quantum;
    bool renew_current;
    bool publish_current;
    uint8_t queue_count;
    struct scheduler_return_queue queues[2];
};

_Static_assert(sizeof(struct scheduler_return_plan) <= 320, "bounded return plan");

struct scheduler_current_ipc_guard {
    bool active;
    struct hart_handle hart;
    struct thread_handle thread;
    uint8_t priority;
    uintptr_t thread_stack_bottom;
    uintptr_t thread_stack_top;
};

struct scheduler_ipc_wake_plan {
    bool active;
    uint8_t reserved[3];
    uint32_t resulting_flags;
    struct thread_handle thread;
    struct hart_handle hart;
};

enum kernel_object_error scheduler_core_validate(
    const struct kernel_objects *objects
);

enum kernel_object_error thread_scheduler_admit(
    struct kernel_objects *objects,
    struct hart_handle hart,
    struct thread_handle thread,
    uint8_t priority,
    uint64_t quantum_counter_ticks,
    bool preemptible
);

enum kernel_object_error thread_scheduler_hold(
    struct kernel_objects *objects,
    struct thread_handle thread
);

enum kernel_object_error thread_scheduler_remove(
    struct kernel_objects *objects,
    struct thread_handle thread
);

enum kernel_object_error thread_runtime_flags_set(
    struct kernel_objects *objects,
    struct thread_handle thread,
    uint32_t flags
);

enum kernel_object_error thread_runtime_flags_unset(
    struct kernel_objects *objects,
    struct thread_handle thread,
    uint32_t flags
);

enum kernel_object_error thread_install_policy(
    struct kernel_objects *objects,
    struct thread_handle thread,
    uint8_t priority,
    uint64_t quantum_counter_ticks
);

enum kernel_object_error thread_set_priority(
    struct kernel_objects *objects,
    struct thread_handle thread,
    uint8_t priority
);

enum kernel_object_error hart_pick_ready(
    const struct kernel_objects *objects,
    struct hart_handle hart,
    struct thread_handle *thread
);

enum kernel_object_error hart_plan_user_return(
    const struct kernel_objects *objects,
    struct hart_handle hart,
    struct scheduler_return_plan *plan
);

enum kernel_object_error hart_commit_user_return(
    struct kernel_objects *objects,
    const struct scheduler_return_plan *plan
);

enum kernel_object_error scheduler_begin_current_ipc(
    struct kernel_objects *objects,
    struct hart_handle hart,
    struct scheduler_current_ipc_guard *guard
);

enum kernel_object_error scheduler_rollback_current_ipc(
    struct kernel_objects *objects,
    struct scheduler_current_ipc_guard *guard
);

enum kernel_object_error scheduler_commit_current_ipc(
    struct kernel_objects *objects,
    struct scheduler_current_ipc_guard *guard
);

enum kernel_object_error scheduler_accounting_initialize(
    struct kernel_objects *objects,
    struct hart_handle hart,
    uint64_t counter
);

enum kernel_object_error scheduler_account_user_trap(
    struct kernel_objects *objects,
    struct hart_handle hart,
    uint64_t counter
);

enum kernel_object_error scheduler_account_idle_trap(
    struct kernel_objects *objects,
    struct hart_handle hart,
    uint64_t counter
);

enum kernel_object_error scheduler_account_enter_thread(
    struct kernel_objects *objects,
    struct hart_handle hart,
    struct thread_handle thread,
    uint64_t counter
);

enum kernel_object_error scheduler_account_enter_idle(
    struct kernel_objects *objects,
    struct hart_handle hart,
    uint64_t counter
);

#endif

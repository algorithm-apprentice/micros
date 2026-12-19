#ifndef SCHEDULER_CORE_INTERNAL_H
#define SCHEDULER_CORE_INTERNAL_H

#include "micros/scheduler_core.h"

enum kernel_object_error kernel_objects_validate_base(
    const struct kernel_objects *objects
);

enum kernel_object_error scheduler_core_preflight_registry(
    const struct kernel_objects *objects
);

enum kernel_object_error scheduler_core_preflight_thread(
    const struct kernel_objects *objects,
    struct thread_handle handle,
    const struct thread **result
);

enum kernel_object_error scheduler_core_preflight_hart(
    const struct kernel_objects *objects,
    struct hart_handle handle,
    const struct hart **result
);

enum kernel_object_error scheduler_core_preflight_queue_endpoints(
    const struct kernel_objects *objects,
    const struct hart *hart,
    uint8_t priority
);

bool scheduler_core_thread_is_current(
    const struct kernel_objects *objects,
    struct thread_handle thread
);

enum kernel_object_error
thread_scheduler_admit_preflight(
    const struct kernel_objects *objects,
    struct hart_handle hart,
    struct thread_handle thread,
    uint8_t priority,
    uint64_t quantum_counter_ticks
);

void thread_scheduler_commit_admit_prevalidated(
    struct kernel_objects *objects,
    struct hart_handle hart,
    struct thread_handle thread,
    uint8_t priority,
    uint64_t quantum_counter_ticks,
    bool preemptible
);

enum kernel_object_error
scheduler_preflight_current_ipc(
    const struct kernel_objects *objects,
    struct hart_handle hart
);

void scheduler_apply_return_plan(
    struct kernel_objects *objects,
    const struct scheduler_return_plan *plan
);

struct scheduler_ipc_transition {
    struct thread_handle handle;
    uint32_t clear_flags;
    uint32_t set_flags;
};

enum kernel_object_error scheduler_prepare_ipc_wake(
    const struct kernel_objects *objects,
    struct thread_handle thread,
    uint32_t clear_flag,
    struct scheduler_ipc_wake_plan *plan
);

void scheduler_commit_ipc_wake_prevalidated(
    struct kernel_objects *objects,
    struct scheduler_ipc_wake_plan *plan
);

enum kernel_object_error scheduler_commit_ipc_transitions(
    struct kernel_objects *objects,
    const struct scheduler_ipc_transition *requests,
    size_t request_count
);

enum kernel_object_error scheduler_commit_ipc_wake(
    struct kernel_objects *objects,
    struct thread_handle thread,
    uint32_t clear_flag
);

enum kernel_object_error scheduler_commit_ipc_wake_pair(
    struct kernel_objects *objects,
    struct thread_handle first_thread,
    uint32_t first_clear_flag,
    struct thread_handle second_thread,
    uint32_t second_clear_flag
);

enum kernel_object_error scheduler_commit_ipc_call_delivery(
    struct kernel_objects *objects,
    struct thread_handle caller,
    struct thread_handle receiver
);

enum kernel_object_error
scheduler_commit_ipc_reply_receive_wait(
    struct kernel_objects *objects,
    struct thread_handle caller,
    struct thread_handle replier
);

enum kernel_object_error
scheduler_commit_ipc_reply_receive_delivery(
    struct kernel_objects *objects,
    struct thread_handle caller,
    struct thread_handle replier,
    struct thread_handle sender
);

#endif

#ifndef MICROS_KERNEL_OBJECTS_H
#define MICROS_KERNEL_OBJECTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/ipc.h"
#include "micros/signal.h"
#include "micros/user_context.h"

enum {
    MICROS_PROCESS_CAPACITY = 64,
    MICROS_THREAD_CAPACITY = 128,
    MICROS_PROCESS_MAX_THREADS = 32,
    MICROS_HART_CAPACITY = 8,
    MICROS_PROCESS_SLOT_BITS = 12,
    MICROS_PROCESS_GENERATION_BITS = 20,
    MICROS_TRAP_STACK_ALIGNMENT = 16,
    MICROS_PRIMARY_TRAP_STACK_MIN_SIZE = 16 * 1024,
    MICROS_EMERGENCY_TRAP_STACK_MIN_SIZE = 4 * 1024,
    MICROS_THREAD_KERNEL_STACK_SIZE = 16 * 1024,
    MICROS_SCHEDULER_PRIORITY_COUNT = 16,
    MICROS_SCHEDULER_PRIORITY_HIGHEST = 0,
    MICROS_SCHEDULER_PRIORITY_DEFAULT_USER = 7,
    MICROS_SCHEDULER_PRIORITY_LOWEST = 15,
};

#define MICROS_PROCESS_GENERATION_MAX UINT32_C(0x000fffff)
#define MICROS_PROCESS_ENDPOINT_NONE UINT32_C(0xfffffffe)
#define MICROS_PROCESS_ENDPOINT_ANY UINT32_C(0xffffffff)
#define MICROS_THREAD_RTS_INACTIVE UINT32_C(0x00000001)
#define MICROS_THREAD_RTS_NO_QUANTUM UINT32_C(0x00000002)
#define MICROS_THREAD_RTS_PREEMPTED UINT32_C(0x00000004)
#define MICROS_THREAD_RTS_IPC_SEND UINT32_C(0x00000008)
#define MICROS_THREAD_RTS_IPC_RECEIVE UINT32_C(0x00000010)
#define MICROS_THREAD_RTS_IPC_REPLY UINT32_C(0x00000020)
#define MICROS_THREAD_RTS_PAGEFAULT UINT32_C(0x00000040)
#define MICROS_THREAD_RTS_SIGNAL_STOP UINT32_C(0x00000080)
#define MICROS_THREAD_RTS_FUTEX UINT32_C(0x00000100)
#define MICROS_THREAD_TRACE_SYSCALL_ARMED UINT8_C(0x01)
#define MICROS_THREAD_TRACE_SYSCALL_ENTRY_STOP UINT8_C(0x02)
#define MICROS_THREAD_TRACE_SYSCALL_IN_CALL UINT8_C(0x04)
#define MICROS_THREAD_TRACE_SYSCALL_EXIT_PENDING UINT8_C(0x08)
#define MICROS_THREAD_RTS_IPC_MASK \
    ( \
        MICROS_THREAD_RTS_IPC_SEND \
        | MICROS_THREAD_RTS_IPC_RECEIVE \
        | MICROS_THREAD_RTS_IPC_REPLY \
    )
#define MICROS_THREAD_RTS_DEFINED_MASK \
    ( \
        MICROS_THREAD_RTS_INACTIVE \
        | MICROS_THREAD_RTS_NO_QUANTUM \
        | MICROS_THREAD_RTS_PREEMPTED \
        | MICROS_THREAD_RTS_IPC_MASK \
        | MICROS_THREAD_RTS_PAGEFAULT \
        | MICROS_THREAD_RTS_SIGNAL_STOP \
        | MICROS_THREAD_RTS_FUTEX \
    )

struct micros_process_handle {
    uint16_t slot;
    uint32_t generation;
};

struct micros_thread_handle {
    uint16_t slot;
    uint32_t generation;
};

struct micros_hart_handle {
    uint16_t slot;
    uint32_t generation;
};

enum micros_kernel_object_slot_state {
    MICROS_KERNEL_OBJECT_SLOT_FREE = 0,
    MICROS_KERNEL_OBJECT_SLOT_LIVE,
    MICROS_KERNEL_OBJECT_SLOT_QUARANTINED,
};

enum micros_scheduler_accounting_owner {
    MICROS_SCHEDULER_ACCOUNTING_NONE = 0,
    MICROS_SCHEDULER_ACCOUNTING_KERNEL,
    MICROS_SCHEDULER_ACCOUNTING_THREAD,
    MICROS_SCHEDULER_ACCOUNTING_IDLE,
};

enum micros_ipc_reply_phase {
    MICROS_IPC_REPLY_PHASE_NONE = 0,
    MICROS_IPC_REPLY_PHASE_QUEUED,
    MICROS_IPC_REPLY_PHASE_STAGED,
    MICROS_IPC_REPLY_PHASE_RETURNED,
};

struct micros_process {
    enum micros_kernel_object_slot_state slot_state;
    uint32_t generation;
    size_t live_thread_count;
    uintptr_t address_space_root;
    uint32_t primary_endpoint;
    uint32_t privilege_profile;
    bool endpoint_lifecycle_consumed;
    struct micros_thread_handle sole_thread;
    uint64_t exited_thread_cpu_ticks;
    uint64_t default_cpu_affinity;
};

struct micros_thread {
    enum micros_kernel_object_slot_state slot_state;
    uint32_t generation;
    struct micros_process_handle owner;
    bool context_attached;
    uintptr_t kernel_stack_bottom;
    uintptr_t kernel_stack_top;
    struct micros_user_context user_context;
    uint32_t runtime_flags;
    bool scheduler_assigned;
    bool scheduler_preemptible;
    bool sched_managed;
    bool sched_event_queued;
    uint8_t scheduler_priority;
    struct micros_hart_handle scheduler_hart;
    uint64_t cpu_affinity_mask;
    uint64_t quantum_counter_ticks;
    uint64_t remaining_counter_ticks;
    uint64_t cpu_counter_ticks;
    uint64_t sys_counter_ticks;
    uint32_t page_faults;
    uint32_t voluntary_switches;
    uint32_t involuntary_switches;
    uint32_t maxrss_kib;
    bool ready_linked;
    struct micros_thread_handle ready_next;
    enum micros_ipc_queue_kind ipc_queue_kind;
    struct micros_thread_handle ipc_next;
    struct micros_ipc_message ipc_outbound_message;
    uint32_t ipc_send_destination;
    uint32_t ipc_receive_source;
    uintptr_t ipc_receive_buffer;
    bool ipc_delivery_pending;
    struct micros_ipc_message ipc_inbound_message;
    enum micros_ipc_error ipc_staged_result;
    uint64_t ipc_reply_token;
    uint32_t ipc_reply_callee;
    uint32_t ipc_reply_phase;
    uint32_t ipc_call_type;
    struct micros_thread_handle ipc_request_receiver;
    bool signal_frame_pending;
    uint8_t syscall_trace_flags;
    struct micros_pm_signal_delivery signal_delivery;
};

struct micros_hart_trap_anchor {
    uintptr_t primary_stack_top;
    uintptr_t primary_stack_bottom;
    uintptr_t emergency_stack_top;
    uintptr_t emergency_stack_bottom;
    uintptr_t entry_t0;
    uintptr_t entry_t1;
    uintptr_t entry_t2;
};

struct micros_hart_timer_state {
    bool initialized;
    volatile bool active;
    uint64_t interval;
    uint64_t deadline;
    volatile uint64_t ticks;
    uint64_t test_stop_after;
};

struct micros_hart {
    struct micros_hart_trap_anchor trap;
    enum micros_kernel_object_slot_state slot_state;
    uint32_t generation;
    uintptr_t hardware_id;
    bool trap_installed;
    uintptr_t idle_primary_stack_bottom;
    uintptr_t idle_primary_stack_top;
    struct micros_thread_handle current_thread;
    struct micros_thread_handle
        ready_head[MICROS_SCHEDULER_PRIORITY_COUNT];
    struct micros_thread_handle
        ready_tail[MICROS_SCHEDULER_PRIORITY_COUNT];
    enum micros_scheduler_accounting_owner accounting_owner;
    uint64_t accounting_started_at;
    struct micros_thread_handle accounted_thread;
    uint64_t kernel_counter_ticks;
    uint64_t idle_counter_ticks;
    uint32_t interrupt_depth;
    uint32_t preempt_disable_count;
    uint32_t ready_count;
    bool reschedule_pending;
    struct micros_hart_timer_state timer;
};

struct micros_kernel_objects {
    uint64_t initialization_magic;
    size_t max_threads_per_process;
    size_t max_harts;
    size_t live_process_count;
    size_t live_thread_count;
    size_t registered_hart_count;
    struct micros_process processes[MICROS_PROCESS_CAPACITY];
    struct micros_thread threads[MICROS_THREAD_CAPACITY];
    struct micros_hart harts[MICROS_HART_CAPACITY];
};

bool micros_thread_ipc_state_is_clear(
    const struct micros_thread *thread
);

enum micros_kernel_object_error {
    MICROS_KERNEL_OBJECT_OK = 0,
    MICROS_KERNEL_OBJECT_ERROR_ARGUMENT,
    MICROS_KERNEL_OBJECT_ERROR_STORAGE,
    MICROS_KERNEL_OBJECT_ERROR_ALREADY_INITIALIZED,
    MICROS_KERNEL_OBJECT_ERROR_NOT_INITIALIZED,
    MICROS_KERNEL_OBJECT_ERROR_POLICY,
    MICROS_KERNEL_OBJECT_ERROR_EXHAUSTED,
    MICROS_KERNEL_OBJECT_ERROR_GENERATION_EXHAUSTED,
    MICROS_KERNEL_OBJECT_ERROR_STALE,
    MICROS_KERNEL_OBJECT_ERROR_STATE,
    MICROS_KERNEL_OBJECT_ERROR_THREAD_LIMIT,
    MICROS_KERNEL_OBJECT_ERROR_DUPLICATE_HART,
    MICROS_KERNEL_OBJECT_ERROR_STACK,
    MICROS_KERNEL_OBJECT_ERROR_EMPTY,
    MICROS_KERNEL_OBJECT_ERROR_OVERFLOW,
    MICROS_KERNEL_OBJECT_ERROR_INVARIANT,
};

enum micros_kernel_object_error micros_process_next_generation(
    uint16_t slot,
    uint32_t current_generation,
    uint32_t *next_generation
);

enum micros_kernel_object_error micros_thread_next_generation(
    uint32_t current_generation,
    uint32_t *next_generation
);

enum micros_kernel_object_error micros_kernel_objects_initialize(
    struct micros_kernel_objects *objects,
    size_t max_threads_per_process,
    size_t max_harts
);

enum micros_kernel_object_error micros_kernel_objects_validate(
    const struct micros_kernel_objects *objects
);

enum micros_kernel_object_error micros_process_create(
    struct micros_kernel_objects *objects,
    struct micros_process_handle *handle
);

enum micros_kernel_object_error micros_process_create_at(
    struct micros_kernel_objects *objects,
    uint16_t slot,
    struct micros_process_handle *handle
);

enum micros_kernel_object_error micros_process_release(
    struct micros_kernel_objects *objects,
    struct micros_process_handle handle
);

enum micros_kernel_object_error micros_process_resolve(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle handle,
    const struct micros_process **process
);

enum micros_kernel_object_error
micros_process_attach_address_space(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    uintptr_t root
);

enum micros_kernel_object_error
micros_process_detach_address_space(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    uintptr_t expected_root
);

enum micros_kernel_object_error
micros_process_replace_address_space(
    struct micros_kernel_objects *objects,
    struct micros_process_handle process,
    uintptr_t expected_old_root,
    uintptr_t new_root
);

enum micros_kernel_object_error micros_thread_create(
    struct micros_kernel_objects *objects,
    struct micros_process_handle owner,
    struct micros_thread_handle *handle
);

enum micros_kernel_object_error micros_thread_release(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle handle
);

enum micros_kernel_object_error micros_thread_resolve(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle handle,
    const struct micros_thread **thread
);

enum micros_kernel_object_error
micros_thread_attach_execution_context(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    uintptr_t kernel_stack_bottom,
    uintptr_t kernel_stack_top,
    const struct micros_user_context *context
);

enum micros_kernel_object_error
micros_thread_capture_execution_context(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    const struct micros_user_context *context
);

enum micros_kernel_object_error
micros_thread_inspect_execution_context(
    const struct micros_kernel_objects *objects,
    struct micros_thread_handle thread,
    struct micros_user_context *context,
    uintptr_t *kernel_stack_bottom,
    uintptr_t *kernel_stack_top
);

enum micros_kernel_object_error
micros_thread_detach_execution_context(
    struct micros_kernel_objects *objects,
    struct micros_thread_handle thread
);

enum micros_kernel_object_error micros_hart_register(
    struct micros_kernel_objects *objects,
    uintptr_t hardware_id,
    struct micros_hart_handle *handle
);

enum micros_kernel_object_error micros_hart_resolve(
    const struct micros_kernel_objects *objects,
    struct micros_hart_handle handle,
    const struct micros_hart **hart
);

enum micros_kernel_object_error micros_hart_resolve_context(
    const struct micros_kernel_objects *objects,
    uintptr_t hart_context,
    const struct micros_hart **hart
);

enum micros_kernel_object_error micros_hart_install_trap_stacks(
    struct micros_kernel_objects *objects,
    struct micros_hart_handle handle,
    uintptr_t primary_stack_bottom,
    uintptr_t primary_stack_top,
    uintptr_t emergency_stack_bottom,
    uintptr_t emergency_stack_top
);

enum micros_kernel_object_error micros_hart_current_thread(
    const struct micros_kernel_objects *objects,
    struct micros_hart_handle hart,
    struct micros_thread_handle *thread
);

#endif

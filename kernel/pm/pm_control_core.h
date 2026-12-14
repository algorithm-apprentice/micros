#ifndef MICROS_KERNEL_PM_CONTROL_CORE_H
#define MICROS_KERNEL_PM_CONTROL_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/kernel_objects.h"
#include "micros/pm.h"
#include "micros/syscall_abi.h"
#include "micros/user_context.h"

struct micros_vm_handoff_state;

enum micros_pm_control_exit_phase {
    MICROS_PM_CONTROL_EXIT_NONE = 0,
    MICROS_PM_CONTROL_EXIT_STOPPED,
    MICROS_PM_CONTROL_EXIT_DETACHED,
};

enum micros_pm_control_exec_phase {
    MICROS_PM_CONTROL_EXEC_NONE = 0,
    MICROS_PM_CONTROL_EXEC_ACTIVE,
    MICROS_PM_CONTROL_EXEC_SWAPPED,
};

struct micros_pm_control_request {
    uint32_t command;
    uint32_t endpoint;
    uint64_t output_address;
    uint64_t transaction;
    uint64_t load_token;
    uint64_t mapping_generation;
    uint64_t prepared_token;
    uint64_t child_pid;
    uint32_t signal_signo;
    uint32_t signal_flags;
    uint64_t signal_handler_pc;
    uint64_t signal_restorer_pc;
    uint64_t signal_saved_mask;
    int32_t signal_si_code;
    uint32_t signal_si_pid;
    uint32_t signal_si_uid;
    uint32_t signal_stop;
    uint64_t signal_si_value;
    uint64_t signal_frame_sp;
    uint64_t timer_deadline_ns;
    uint32_t trace_write;
    uint32_t trace_length;
    uint64_t trace_address;
    uint64_t affinity_mask;
    uint32_t shutdown_mode;
    uint32_t priority;
};

struct micros_pm_control_state {
    uint64_t initialization_magic;
    uint32_t service_id;
    uint32_t endpoint;
    uint32_t profile_id;
    uint32_t reserved;
    struct micros_process_handle process;
    struct micros_thread_handle thread;
    uint64_t last_transaction;
    uint64_t active_transaction;
    struct micros_process_handle reserved_process;
    uint64_t last_prepared_token;
    struct {
        uint64_t token;
        uint64_t reservation_token;
        uint64_t load_token;
        uint64_t mapping_generation;
        uint64_t initial_sstatus;
        struct micros_process_handle process;
        struct micros_thread_handle thread;
        struct micros_hart_handle hart;
        uint32_t endpoint;
        uint32_t fork_parent_endpoint;
    } prepared;
    uint64_t last_exit_token;
    struct {
        enum micros_pm_control_exit_phase phase;
        uint32_t reserved;
        uint64_t token;
        uint64_t load_token;
        uint64_t mapping_generation;
        struct micros_process_handle process;
        struct micros_thread_handle thread;
        uint32_t endpoint;
        uint32_t reserved_tail;
    } exit;
    struct {
        enum micros_pm_control_exec_phase phase;
        uint32_t caller_endpoint;
        struct micros_process_handle caller;
        struct micros_thread_handle caller_thread;
        uint64_t old_load_token;
        uint64_t old_mapping_generation;
        uint64_t staging_load_token;
        uint64_t staging_mapping_generation;
        uint64_t final_load_token;
    } exec;
    uint64_t reservation_origin;
};

struct micros_pm_control_reserve_plan {
    struct micros_process_handle process;
    uint64_t transaction;
    struct micros_pm_reservation_result result;
};

struct micros_pm_control_abort_plan {
    struct micros_process_handle process;
    uint64_t transaction;
    bool quarantine;
};

struct micros_pm_control_prepare_plan {
    struct micros_process_handle process;
    struct micros_thread_handle thread;
    uint32_t endpoint;
    uint32_t fork_parent_endpoint;
    uint64_t reservation_token;
    uint64_t load_token;
    uint64_t mapping_generation;
    uint64_t prepared_token;
    uint64_t fork_receive_buffer;
    struct micros_user_context initial_context;
    struct micros_ipc_message fork_child_reply;
    struct micros_pm_prepared_result result;
};

struct micros_pm_control_execution_binding {
    struct micros_thread_handle thread;
    struct micros_hart_handle hart;
    uintptr_t kernel_stack_bottom;
    uintptr_t kernel_stack_top;
    struct micros_user_context context;
};

struct micros_pm_control_abort_prepared_plan {
    struct micros_process_handle process;
    struct micros_thread_handle thread;
    uint32_t endpoint;
    bool quarantine_thread;
};

struct micros_pm_control_activate_plan {
    struct micros_process_handle process;
    struct micros_thread_handle thread;
    struct micros_hart_handle hart;
    uint32_t endpoint;
};

struct micros_pm_control_exit_begin_plan {
    struct micros_process_handle process;
    struct micros_thread_handle thread;
    uint32_t endpoint;
    uint32_t reserved;
    uint64_t exit_token;
    uint64_t load_token;
    uint64_t mapping_generation;
    struct micros_pm_exit_begin_result result;
};

struct micros_pm_control_exit_detach_plan {
    struct micros_process_handle process;
    struct micros_thread_handle thread;
    uint32_t endpoint;
    bool quarantine_thread;
    uint64_t exit_token;
    uint64_t load_token;
    uint64_t mapping_generation;
};

struct micros_pm_control_release_exited_plan {
    struct micros_process_handle process;
    bool quarantine_process;
};

struct micros_pm_control_exec_begin_plan {
    struct micros_process_handle caller;
    struct micros_thread_handle caller_thread;
    struct micros_process_handle staging;
    uint32_t caller_endpoint;
    uint32_t reserved;
    uint64_t reservation_token;
    uint64_t old_load_token;
    uint64_t old_mapping_generation;
    uint64_t staging_load_token;
    uint64_t staging_mapping_generation;
};

struct micros_pm_control_exec_finish_plan {
    struct micros_process_handle caller;
    struct micros_thread_handle caller_thread;
    struct micros_hart_handle caller_hart;
    struct micros_process_handle staging;
    uint32_t caller_endpoint;
    uint8_t priority;
    bool quarantine_staging;
    bool stop_on_entry;
    uint8_t reserved;
    struct micros_user_context new_context;
};

enum micros_pm_control_error {
    MICROS_PM_CONTROL_OK = 0,
    MICROS_PM_CONTROL_ERROR_ARGUMENT,
    MICROS_PM_CONTROL_ERROR_STORAGE,
    MICROS_PM_CONTROL_ERROR_STATE,
    MICROS_PM_CONTROL_ERROR_CAPACITY,
    MICROS_PM_CONTROL_ERROR_INVARIANT,
};

enum micros_syscall_abi_result micros_pm_control_decode(
    const struct micros_syscall_arguments *arguments,
    struct micros_pm_control_request *request
);

enum micros_pm_control_error micros_pm_control_state_prepare(
    struct micros_pm_control_state *state,
    uint32_t service_id,
    uint32_t endpoint,
    uint32_t profile_id,
    struct micros_process_handle process,
    struct micros_thread_handle thread
);

enum micros_pm_control_error micros_pm_control_state_validate(
    const struct micros_pm_control_state *state
);

enum micros_pm_control_error micros_pm_control_state_validate_objects(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects
);

enum micros_pm_control_error micros_pm_control_reserve_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    struct micros_pm_control_reserve_plan *plan
);

void micros_pm_control_reserve_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_reserve_plan *plan
);

enum micros_pm_control_error micros_pm_control_abort_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    uint64_t transaction,
    struct micros_pm_control_abort_plan *plan
);

void micros_pm_control_abort_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_abort_plan *plan
);

enum micros_pm_control_error micros_pm_control_prepare_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint64_t reservation_token,
    uint64_t load_token,
    uint64_t mapping_generation,
    struct micros_pm_control_prepare_plan *plan
);

void micros_pm_control_prepare_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_vm_handoff_state *vm,
    const struct micros_pm_control_prepare_plan *plan,
    const struct micros_pm_control_execution_binding *binding
);

enum micros_pm_control_error micros_pm_control_prepare_fork_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint64_t reservation_token,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint32_t parent_endpoint,
    uint64_t child_pid,
    struct micros_pm_control_prepare_plan *plan
);

enum micros_pm_control_error
micros_pm_control_abort_prepared_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint64_t reservation_token,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t prepared_token,
    struct micros_pm_control_abort_prepared_plan *plan
);

void micros_pm_control_abort_prepared_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_vm_handoff_state *vm,
    const struct micros_pm_control_abort_prepared_plan *plan
);

enum micros_pm_control_error micros_pm_control_activate_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint64_t reservation_token,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t prepared_token,
    struct micros_pm_control_activate_plan *plan
);

void micros_pm_control_activate_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_vm_handoff_state *vm,
    const struct micros_pm_control_activate_plan *plan
);

enum micros_pm_control_error micros_pm_control_exit_begin_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    struct micros_pm_control_exit_begin_plan *plan
);

void micros_pm_control_exit_begin_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    const struct micros_pm_control_exit_begin_plan *plan
);

enum micros_pm_control_error micros_pm_control_exit_detach_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint64_t exit_token,
    uint32_t endpoint,
    struct micros_pm_control_exit_detach_plan *plan
);

void micros_pm_control_exit_detach_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    struct micros_vm_handoff_state *vm,
    const struct micros_pm_control_exit_detach_plan *plan
);

enum micros_pm_control_error
micros_pm_control_release_exited_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_vm_handoff_state *vm,
    uint64_t exit_token,
    struct micros_pm_control_release_exited_plan *plan
);

void micros_pm_control_release_exited_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_release_exited_plan *plan
);

enum micros_pm_control_error micros_pm_control_exec_begin_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t caller_endpoint,
    uint64_t reservation_token,
    uint64_t staging_load_token,
    uint64_t staging_mapping_generation,
    struct micros_pm_control_exec_begin_plan *plan
);

void micros_pm_control_exec_begin_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_exec_begin_plan *plan
);

void micros_pm_control_exec_mark_swapped_prevalidated(
    struct micros_pm_control_state *state,
    uint64_t final_load_token
);

enum micros_pm_control_error micros_pm_control_exec_finish_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t caller_endpoint,
    uint64_t reservation_token,
    uint64_t final_load_token,
    uint64_t staging_mapping_generation,
    bool stop_on_entry,
    struct micros_pm_control_exec_finish_plan *plan
);

void micros_pm_control_exec_finish_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_exec_finish_plan *plan
);

struct micros_pm_control_signal_stage_plan {
    struct micros_process_handle process;
    struct micros_thread_handle thread;
    struct micros_pm_signal_delivery delivery;
    bool clear_fault;
};

struct micros_pm_control_signal_stop_plan {
    struct micros_process_handle process;
    struct micros_thread_handle thread;
    bool stop;
};

struct micros_pm_control_signal_return_plan {
    struct micros_process_handle process;
    struct micros_thread_handle thread;
    struct micros_user_context restored_context;
    struct micros_pm_signal_return_result result;
};

enum micros_pm_control_error micros_pm_control_signal_stage_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    const struct micros_pm_signal_delivery *delivery,
    struct micros_pm_control_signal_stage_plan *plan
);

void micros_pm_control_signal_stage_commit_prevalidated(
    struct micros_kernel_objects *objects,
    struct micros_vm_handoff_state *vm,
    const struct micros_pm_control_signal_stage_plan *plan
);

enum micros_pm_control_error micros_pm_control_signal_stop_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    bool stop,
    struct micros_pm_control_signal_stop_plan *plan
);

void micros_pm_control_signal_stop_commit_prevalidated(
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_signal_stop_plan *plan
);

enum micros_pm_control_error micros_pm_control_signal_return_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    const struct micros_signal_frame *frame,
    struct micros_pm_control_signal_return_plan *plan
);

void micros_pm_control_signal_return_commit_prevalidated(
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_signal_return_plan *plan
);

enum micros_pm_control_error micros_pm_control_kill_begin_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    struct micros_pm_control_exit_begin_plan *plan
);

void micros_pm_control_kill_begin_commit_prevalidated(
    struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_vm_handoff_state *vm,
    const struct micros_pm_control_exit_begin_plan *plan
);

struct micros_frame_ownership;

struct micros_pm_control_trace_regs_plan {
    struct micros_process_handle process;
    struct micros_thread_handle thread;
    bool write;
    struct micros_user_context context;
};

struct micros_pm_control_trace_mem_plan {
    struct micros_process_handle process;
    uint64_t target_va;
    uint32_t length;
    uint32_t mode;
};

struct micros_pm_control_trace_resume_plan {
    struct micros_process_handle process;
    struct micros_thread_handle thread;
};

enum micros_pm_control_error micros_pm_control_rusage_read_snapshot(
    const struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    const struct micros_frame_ownership *ownership,
    uint32_t endpoint,
    struct micros_pm_rusage_snapshot *snapshot_out
);

enum micros_pm_control_error micros_pm_control_trace_regs_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    bool write,
    const struct micros_user_context *in_context,
    struct micros_pm_control_trace_regs_plan *plan
);

void micros_pm_control_trace_regs_commit_prevalidated(
    struct micros_kernel_objects *objects,
    const struct micros_pm_control_trace_regs_plan *plan
);

enum micros_pm_control_error micros_pm_control_trace_mem_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    uint32_t mode,
    uint64_t target_va,
    uint32_t length,
    struct micros_pm_control_trace_mem_plan *plan
);

enum micros_pm_control_error micros_pm_control_trace_syscall_apply(
    const struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    bool enable
);

enum micros_pm_control_error micros_pm_control_trace_resume_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    uint32_t endpoint,
    struct micros_pm_control_trace_resume_plan *plan
);

enum micros_pm_control_error micros_pm_control_trace_resume_commit_prevalidated(
    struct micros_kernel_objects *objects,
    struct micros_vm_handoff_state *vm,
    const struct micros_pm_control_trace_resume_plan *plan
);

struct micros_bootstrap_manifest_entry;
struct micros_bootstrap_binding;

enum micros_pm_control_error micros_pm_control_shutdown_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    bool bootstrap_sealed,
    uint32_t shutdown_mode
);

enum micros_pm_control_error micros_pm_control_query_load_preflight(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    bool bootstrap_sealed
);

enum micros_pm_control_error micros_pm_control_system_snapshot_fill(
    const struct micros_pm_control_state *state,
    const struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    const struct micros_frame_ownership *ownership,
    bool bootstrap_sealed,
    const struct micros_bootstrap_manifest_entry *manifest_entries,
    const struct micros_bootstrap_binding *bindings,
    size_t binding_count,
    uint64_t uptime_ns,
    struct micros_kernel_system_snapshot *snapshot_out
);

enum micros_pm_control_error micros_pm_control_set_priority_apply(
    const struct micros_pm_control_state *state,
    struct micros_kernel_objects *objects,
    const struct micros_endpoint_registry *registry,
    const struct micros_vm_handoff_state *vm,
    bool bootstrap_sealed,
    uint32_t endpoint,
    uint8_t priority
);

#endif

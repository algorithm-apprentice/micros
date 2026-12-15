#ifndef MICROS_SERVERS_PM_COORDINATOR_INTERNAL_H
#define MICROS_SERVERS_PM_COORDINATOR_INTERNAL_H

#include "servers/pm/pm_coordinator.h"
#include "lib/spawn/spawn_request.h"
#include "micros/vfs.h"
#include "micros/vm_service.h"

#define MICROS_PM_COORDINATOR_INITIALIZATION_MAGIC UINT64_C(0x504d434f4f524431)

enum pm_coordinator_step {
    PM_COORDINATOR_ADVANCED = 0,
    PM_COORDINATOR_REJECTED,
    PM_COORDINATOR_CORRUPT,
    PM_COORDINATOR_PARENT_GONE,
};

struct pm_coordinator_spawn {
    struct micros_pm_coordinator *coordinator;
    const struct micros_pm_coordinator_backend *backend;
    void *context;
    struct micros_pm_process_handle child;
    const struct micros_pm_process_record *record;
    uint64_t pid;
    uint64_t spawn_token;
    uint64_t expected_stack;
    uint64_t executable_grant;
    uint64_t request_grant;
    size_t request_size;
    enum micros_pm_result rejection;
    micros_endpoint_t parent_endpoint;
    uint64_t parent_reply_token;
    uint64_t exec_setid;
    uint64_t exec_owner;
    bool init;
};

bool pm_coordinator_spawn_backend_is_complete(
    const struct micros_pm_coordinator_backend *backend
);
enum micros_pm_coordinator_error pm_coordinator_validate_instance(
    const struct micros_pm_coordinator *coordinator
);
enum pm_coordinator_step pm_coordinator_prepare_snapshot(
    struct micros_pm_coordinator *coordinator, const uint8_t *bytes, size_t size,
    bool init, struct micros_spawn_stack_layout *layout, enum micros_pm_result *rejection
);
enum pm_coordinator_step pm_coordinator_complete_phase(
    const struct pm_coordinator_spawn *spawn
);
enum pm_coordinator_step pm_coordinator_preflight_call(
    const struct micros_pm_coordinator *coordinator, uint32_t expected_type,
    const struct micros_ipc_message *message, struct micros_pm_request *request,
    struct micros_pm_process_handle *caller, enum micros_pm_result *rejection
);
enum micros_pm_coordinator_error pm_coordinator_reply_response(
    uint32_t request_type, uint64_t token, enum micros_pm_result result, uint64_t pid,
    enum micros_pm_exit_kind exit_kind, int32_t exit_code,
    struct micros_pm_coordinator_response *response
);
void pm_coordinator_no_reply_response(
    enum micros_pm_coordinator_response_kind kind,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error pm_coordinator_vfs_exchange(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend, void *context,
    uint32_t command, const uint64_t arguments[5],
    struct micros_pm_coordinator_control_result *result
);
enum micros_pm_coordinator_error pm_coordinator_vm_exchange(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend, void *context,
    uint32_t command, const uint64_t arguments[5],
    struct micros_pm_coordinator_control_result *result
);
void pm_coordinator_attach_waitid_info(
    const struct micros_pm_wait_outcome *outcome,
    struct micros_ipc_message *message
);
enum micros_pm_coordinator_error pm_coordinator_complete_wait_outcomes(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend, void *context,
    const struct micros_pm_wait_outcomes *outcomes
);

enum pm_coordinator_step pm_coordinator_classify_vfs_result(
    struct pm_coordinator_spawn *spawn, uint32_t command, int32_t result
);

enum pm_coordinator_step pm_coordinator_vfs_call(
    struct pm_coordinator_spawn *spawn, uint32_t command,
    const uint64_t arguments[5], struct micros_pm_coordinator_control_result *result
);
enum pm_coordinator_step pm_coordinator_vm_call(
    struct pm_coordinator_spawn *spawn, uint32_t command,
    const uint64_t arguments[5], struct micros_pm_coordinator_control_result *result
);
enum pm_coordinator_step pm_coordinator_run_spawn(struct pm_coordinator_spawn *spawn);
enum micros_pm_coordinator_error pm_coordinator_rollback_spawn(
    struct pm_coordinator_spawn *spawn
);
enum micros_pm_coordinator_error pm_coordinator_kill_process(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target,
    uint32_t signo,
    bool *deferred
);
enum micros_pm_coordinator_error pm_coordinator_post_signal(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target,
    uint32_t signo,
    bool target_is_pm_caller,
    bool *target_died
);
enum micros_pm_coordinator_error pm_coordinator_post_signal_info(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target,
    uint32_t signo,
    int32_t si_code,
    uint64_t sender_pid,
    uint32_t sender_uid,
    uint64_t si_value,
    bool enqueue_rt,
    bool target_is_pm_caller,
    bool *queue_full,
    bool *target_died,
    uint16_t *orphan_witness
);
enum micros_pm_coordinator_error pm_coordinator_post_group_signal(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target,
    uint32_t signo,
    bool target_is_pm_caller,
    bool *target_died,
    uint16_t *orphan_witness
);
enum micros_pm_coordinator_error pm_coordinator_deliver_pending_signals(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target,
    bool target_is_pm_caller,
    bool *target_died
);
bool pm_coordinator_try_deliver_fault_signal(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target,
    int32_t cause_code,
    enum micros_pm_coordinator_error *error_out
);
enum micros_pm_coordinator_error pm_coordinator_flush_caller_signals(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle caller,
    uint64_t reply_token,
    const struct micros_ipc_message *reply_message,
    bool *reply_consumed
);
enum micros_pm_coordinator_error pm_coordinator_deliver_ptrace_signal(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint32_t signo,
    bool fault_claimed,
    bool *target_died
);
bool pm_coordinator_self_post_will_stop(
    const struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo
);
bool pm_job_is_pgrp_orphaned(
    const struct micros_pm_table *table,
    uint64_t pgid,
    uint64_t sid
);
bool pm_job_scan_orphan_witness(
    const struct micros_pm_table *table, uint64_t pgid, uint64_t sid, uint16_t *witness
);
enum micros_pm_coordinator_error pm_job_post_signal_to_pgrp(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t pgid,
    uint64_t sid_filter,
    uint32_t signo,
    struct micros_pm_process_handle caller_handle,
    uint64_t caller_reply_token,
    const struct micros_ipc_message *caller_reply_msg,
    bool check_permission,
    bool *caller_reply_consumed,
    uint32_t *matched_count,
    uint32_t *permitted_count
);
bool pm_cred_can_signal(
    const struct micros_pm_process_record *caller,
    const struct micros_pm_process_record *target,
    uint32_t signo
);
enum micros_pm_coordinator_error pm_cred_sync_ids_to_vfs(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_pm_process_record *record
);
enum micros_pm_coordinator_error pm_cred_apply_exec_setid(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_record *record,
    uint64_t setid_mask,
    uint64_t owner_word
);
bool pm_sandbox_blocks_setid(const struct micros_pm_table *table, uint16_t slot);
enum micros_pm_coordinator_error pm_sandbox_sync_peers(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    micros_endpoint_t target_endpoint,
    const struct micros_pm_sandbox_state *sb
);
enum micros_pm_coordinator_error pm_sandbox_on_exec(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint16_t slot
);
enum micros_pm_coordinator_error pm_sandbox_drain_vfs_kills(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
);
enum micros_pm_coordinator_error pm_sandbox_enforce_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response,
    bool *blocked_out
);
enum micros_pm_coordinator_error pm_timer_interrupt_sleep(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target
);
enum micros_pm_coordinator_error pm_timer_arm_kernel(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
);
enum micros_pm_coordinator_error pm_timer_rearm_kernel(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
);
enum micros_pm_coordinator_error pm_job_on_process_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t exiting_pid,
    uint64_t exiting_pgid,
    uint64_t exiting_sid,
    bool exiting_had_ctty,
    bool self_was_orphaned,
    uint64_t child_slot_mask
);

uint32_t pm_signal_fault_cause_to_signo(int32_t cause_code);

void pm_rusage_snapshot_process(
    struct micros_pm_table *table,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint16_t slot,
    micros_endpoint_t endpoint
);

enum micros_pm_coordinator_error pm_rusage_copy_wait_grant(
    const struct micros_pm_table *table,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint16_t parent_slot,
    uint16_t child_slot,
    micros_grant_t grant,
    bool *rejected_out
);

bool pm_core_dump_try_write(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle process,
    micros_endpoint_t endpoint,
    uint32_t signo
);

bool pm_ptrace_is_traced(
    const struct micros_pm_table *table,
    uint16_t slot
);

bool pm_ptrace_tracer_is_root(
    const struct micros_pm_table *table,
    uint16_t slot
);

enum micros_pm_coordinator_error pm_ptrace_stop_and_notify(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint32_t signo,
    bool fault_claimed,
    bool target_is_pm_caller
);

enum micros_pm_coordinator_error pm_ptrace_stop_syscall(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle target_handle,
    uint64_t event_msg
);

enum micros_pm_coordinator_error pm_ptrace_on_tracer_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle exiting_tracer
);

enum micros_pm_coordinator_error pm_ptrace_on_tracee_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    struct micros_pm_process_handle exiting_tracee,
    struct micros_pm_process_handle former_tracer
);
enum micros_pm_coordinator_error pm_shutdown_on_process_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
);
enum micros_pm_coordinator_error pm_shutdown_on_timer_tick(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t mono_ns
);
void pm_service_on_process_exit(
    struct micros_pm_coordinator *coordinator,
    struct micros_pm_process_handle exited_process,
    micros_endpoint_t exited_endpoint
);
bool pm_service_on_core_fault(
    struct micros_pm_coordinator *coordinator,
    micros_endpoint_t faulted_endpoint
);
enum micros_pm_coordinator_error pm_service_drain_pending_restarts(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
);
void pm_service_on_shutdown(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
);
enum micros_pm_coordinator_error pm_container_sync_proc_before_activate(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    micros_endpoint_t child_endpoint,
    uint64_t child_global_pid,
    uint64_t child_ns_pid,
    uint8_t uts_ns,
    uint8_t pid_ns,
    uint8_t cgroup_id,
    bool sync_vm_cgroup,
    uint8_t *mnt_ns_out,
    uint8_t *net_ns_out
);
enum micros_pm_coordinator_error pm_container_sync_child_peers(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint16_t child_slot,
    bool sync_vm_cgroup
);
enum micros_pm_coordinator_error pm_container_on_process_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint8_t exited_pid_ns,
    bool was_ns_init,
    uint8_t exited_cgroup_id,
    uint64_t cpu_usage_ns
);
enum micros_pm_coordinator_error pm_container_sync_cgroup_vfs(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint8_t cgroup_id
);
enum micros_pm_coordinator_error pm_container_sync_uts_vfs(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint8_t uts_id
);
uint8_t pm_container_effective_priority(
    const struct micros_pm_table *table,
    uint16_t slot
);

#endif

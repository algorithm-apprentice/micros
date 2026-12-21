#ifndef MICROS_SERVERS_PM_COORDINATOR_H
#define MICROS_SERVERS_PM_COORDINATOR_H

#include "micros/rs.h"
#include "micros/spawn.h"
#include "micros/runtime.h"
#include "servers/pm/pm_core.h"

enum pm_coordinator_error {
    PM_COORDINATOR_OK = 0,
    PM_COORDINATOR_ERROR_ARGUMENT,
    PM_COORDINATOR_ERROR_STATE,
    PM_COORDINATOR_ERROR_INVARIANT,
};

struct pm_coordinator_bindings {
    endpoint_t self;
    endpoint_t vm;
    endpoint_t vfs;
    endpoint_t rs;
    endpoint_t blk;
    endpoint_t tty;
    endpoint_t mfs;
    endpoint_t net;
    endpoint_t sched;
};

struct pm_supervised_service {
    bool in_use;
    bool active;
    bool stopping;
    bool is_core_service;
    bool has_hw_policy;
    uint8_t state_policy;
    uint8_t max_restarts;
    uint8_t label_length;
    uint8_t last_rs_state;
    uint8_t last_restart_count;
    uint8_t argc;
    bool pending_reincarnate;
    uint16_t cmdline_len;
    uint16_t last_update_count;
    uint16_t reserved_svc;
    uint32_t pending_crash_reason;
    uint32_t last_instance_id;
    endpoint_t last_endpoint;
    uint64_t current_pid;
    struct pm_process_handle current_process;
    struct rs_hw_policy hw_policy;
    char label[32];
    char cmdline[PM_SERVICE_CMDLINE_MAX];
};

enum pm_lu_phase {
    PM_LU_PHASE_IDLE = 0,
    PM_LU_PHASE_SPAWNING = 1,
    PM_LU_PHASE_QUIESCING = 2,
    PM_LU_PHASE_RESTORING = 3,
    PM_LU_PHASE_RETIRING_OLD = 4,
};

struct pm_live_update_state {
    uint8_t phase;
    uint8_t slot_index;
    uint8_t new_argc;
    uint8_t lu_flags;
    bool new_has_hw_policy;
    bool rs_began;
    bool old_handed_off;
    bool old_signaled;
    bool pending_abort;
    bool pending_retire_complete;
    uint16_t new_cmdline_len;
    uint16_t state_len;
    uint16_t reserved0;
    uint32_t state_version;
    uint32_t pending_abort_reason;
    uint64_t deadline_ns;
    struct pm_process_handle admin_process;
    uint64_t admin_reply_token;
    struct pm_process_handle old_process;
    endpoint_t old_endpoint;
    uint64_t old_reply_token;
    struct pm_process_handle candidate_process;
    uint64_t candidate_pid;
    endpoint_t candidate_endpoint;
    uint64_t candidate_reply_token;
    grant_t candidate_grant;
    uint32_t candidate_buf_len;
    struct rs_hw_policy new_hw_policy;
    char new_cmdline[PM_SERVICE_CMDLINE_MAX];
    uint8_t state_buf[PM_SERVICE_LU_STATE_MAX];
};

enum pm_shutdown_phase {
    PM_SHUTDOWN_PHASE_IDLE = 0,
    PM_SHUTDOWN_PHASE_GRACE = 1,
    PM_SHUTDOWN_PHASE_KILLING = 2,
    PM_SHUTDOWN_PHASE_COMPLETED = 3,
};

struct pm_coordinator {
    uint64_t initialization_magic;
    struct pm_table *table;
    struct pm_coordinator_bindings bindings;
    uint64_t last_spawn_token;
    uint64_t pending_parent_reply;
    bool spawn_pending;
    bool parent_lost;
    bool ptrace_exit_active;
    uint8_t shutdown_phase;
    uint8_t shutdown_action;
    uint8_t shutdown_flags;
    bool pending_reincarnate;
    uint8_t reserved0;
    struct pm_process_handle shutdown_caller;
    uint64_t shutdown_deadline_ns;
    uint64_t ptrace_exit_pending_mask;
    uint8_t request_bytes[SPAWN_REQUEST_SIZE_MAX];
    struct pm_supervised_service supervised[PM_SUPERVISED_CAPACITY];
    struct pm_process_handle lu_retiring[PM_SUPERVISED_CAPACITY];
    struct pm_live_update_state lu;
};

enum pm_coordinator_protocol_status {
    PM_COORDINATOR_PROTOCOL_OK = 0,
    PM_COORDINATOR_PROTOCOL_ERROR_ARGUMENT,
    PM_COORDINATOR_PROTOCOL_ERROR_MESSAGE,
};

struct pm_coordinator_control_result {
    int32_t result;
    uint32_t reserved;
    uint64_t output[4];
};

struct pm_coordinator_backend {
    micros_runtime_result_t (*reserve)(
        void *context, struct pm_reservation_result *result
    );
    micros_runtime_result_t (*abort_reserved)(void *context, uint64_t transaction);
    micros_runtime_result_t (*prepare_execution)(
        void *context, uint64_t transaction, uint64_t load_token,
        uint64_t mapping_generation, struct pm_prepared_result *result
    );
    micros_runtime_result_t (*prepare_fork)(
        void *context, uint64_t transaction, uint64_t load_token,
        uint64_t mapping_generation, endpoint_t parent_endpoint,
        uint64_t child_pid, struct pm_prepared_result *result
    );
    micros_runtime_result_t (*abort_prepared)(
        void *context, uint64_t transaction, uint64_t load_token,
        uint64_t mapping_generation, uint64_t prepared_token
    );
    micros_runtime_result_t (*activate)(
        void *context, uint64_t transaction, uint64_t load_token,
        uint64_t mapping_generation, uint64_t prepared_token
    );
    micros_runtime_result_t (*exit_begin)(
        void *context, endpoint_t endpoint, struct pm_exit_begin_result *result
    );
    micros_runtime_result_t (*exit_detach)(
        void *context, uint64_t exit_token, endpoint_t endpoint
    );
    micros_runtime_result_t (*release_exited_process)(void *context, uint64_t exit_token);
    micros_runtime_result_t (*exec_begin)(
        void *context, endpoint_t caller_endpoint, uint64_t reservation_token,
        uint64_t staging_load_token, uint64_t staging_mapping_generation
    );
    micros_runtime_result_t (*exec_finish)(
        void *context, endpoint_t caller_endpoint, uint64_t reservation_token,
        uint64_t final_load_token, uint64_t staging_mapping_generation, bool stop_on_entry
    );
    micros_runtime_result_t (*signal_stage)(
        void *context, endpoint_t endpoint, const struct pm_signal_delivery *delivery
    );
    micros_runtime_result_t (*signal_return)(
        void *context, endpoint_t endpoint, uint64_t frame_sp,
        struct pm_signal_return_result *result
    );
    micros_runtime_result_t (*signal_stop)(
        void *context, endpoint_t endpoint, bool stop
    );
    micros_runtime_result_t (*kill_begin)(
        void *context, endpoint_t endpoint, struct pm_exit_begin_result *result
    );
    micros_runtime_result_t (*clock_read)(
        void *context, endpoint_t endpoint, struct pm_clock_info *result
    );
    micros_runtime_result_t (*timer_arm)(void *context, uint64_t deadline_ns);
    micros_runtime_result_t (*rusage_read)(
        void *context, endpoint_t endpoint, struct pm_rusage_snapshot *result
    );
    micros_runtime_result_t (*trace_regs)(
        void *context, endpoint_t endpoint, bool write, struct user_context *regs
    );
    micros_runtime_result_t (*trace_mem)(
        void *context, endpoint_t endpoint, uint32_t mode, uint64_t target_va,
        void *buffer, uint32_t length
    );
    micros_runtime_result_t (*trace_resume)(void *context, endpoint_t endpoint);
    micros_runtime_result_t (*trace_syscall)(
        void *context, endpoint_t endpoint, bool enable
    );
    micros_runtime_result_t (*system_shutdown)(void *context, uint32_t mode);
    micros_runtime_result_t (*query_load)(
        void *context, struct micros_load_info *info_out
    );
    micros_runtime_result_t (*system_snapshot)(
        void *context, struct kernel_system_snapshot *snapshot_out
    );
    micros_runtime_result_t (*set_priority)(
        void *context, endpoint_t endpoint, uint8_t priority
    );
    micros_runtime_result_t (*set_affinity)(
        void *context, endpoint_t endpoint, uint64_t cpu_mask
    );
    micros_runtime_result_t (*get_affinity)(
        void *context, endpoint_t endpoint
    );
    micros_runtime_result_t (*reincarnate_core_service)(
        void *context, endpoint_t old_endpoint,
        struct pm_reincarnate_result *result
    );
    micros_runtime_result_t (*grant_create)(
        void *context, endpoint_t grantee, uintptr_t base,
        size_t length, uint32_t permissions, grant_t *grant
    );
    micros_runtime_result_t (*grant_revoke)(void *context, grant_t grant);
    micros_runtime_result_t (*grant_copy_from)(
        void *context, endpoint_t grantor, grant_t grant,
        size_t offset, uintptr_t local_address, size_t length
    );
    micros_runtime_result_t (*grant_copy_to)(
        void *context, endpoint_t grantor, grant_t grant,
        size_t offset, uintptr_t local_address, size_t length
    );
    micros_runtime_result_t (*call)(
        void *context, endpoint_t peer, struct ipc_message *message
    );
    micros_runtime_result_t (*reply)(
        void *context, uint64_t token, const struct ipc_message *message
    );
};

struct pm_coordinator_child {
    struct pm_process_handle process;
    uint64_t pid;
    endpoint_t endpoint;
    uint32_t reserved;
};

enum pm_coordinator_response_kind {
    PM_COORDINATOR_RESPONSE_REPLY = 0,
    PM_COORDINATOR_RESPONSE_PARENT_LOST,
    PM_COORDINATOR_RESPONSE_EXIT_ACCEPTED,
    PM_COORDINATOR_RESPONSE_WAIT_BLOCKED,
    PM_COORDINATOR_RESPONSE_WAIT_REPLY_COMPLETED,
    PM_COORDINATOR_RESPONSE_EXEC_COMMITTED,
    PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED,
    PM_COORDINATOR_RESPONSE_SHUTDOWN_PENDING,
    PM_COORDINATOR_RESPONSE_SERVICE_PENDING,
};

struct pm_coordinator_response {
    enum pm_coordinator_response_kind kind;
    uint32_t reserved;
    uint64_t reply_token;
    struct ipc_message message;
};

enum pm_coordinator_error pm_coordinator_initialize(
    struct pm_coordinator *coordinator,
    struct pm_table *table,
    const struct pm_coordinator_bindings *bindings
);

enum pm_coordinator_protocol_status
pm_coordinator_build_vfs_control(
    uint32_t command,
    const uint64_t arguments[5],
    struct ipc_message *message
);
enum pm_coordinator_protocol_status
pm_coordinator_build_vm_control(
    uint32_t command,
    const uint64_t arguments[5],
    struct ipc_message *message
);
enum pm_coordinator_protocol_status
pm_coordinator_decode_vfs_result(
    endpoint_t peer,
    uint32_t command,
    const struct ipc_message *message,
    struct pm_coordinator_control_result *result
);
enum pm_coordinator_protocol_status
pm_coordinator_decode_vm_result(
    endpoint_t peer,
    uint32_t command,
    const struct ipc_message *message,
    struct pm_coordinator_control_result *result
);

enum pm_coordinator_error pm_coordinator_spawn_init(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const uint8_t *request_bytes,
    size_t request_size,
    struct pm_coordinator_child *child
);

enum pm_coordinator_error pm_coordinator_spawn_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_parent_lost(
    struct pm_coordinator *coordinator,
    uint64_t reply_token
);
enum pm_coordinator_error pm_coordinator_exit_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_fault_exit(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    endpoint_t endpoint,
    int32_t exit_code
);
enum pm_coordinator_error pm_coordinator_wait_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_exec_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_fork_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_signal_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_job_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_cred_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_timer_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_timer_tick(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context
);
enum pm_coordinator_error pm_coordinator_sync_clock(
    const struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context
);
enum pm_coordinator_error pm_coordinator_vfs_notification(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t events
);
enum pm_coordinator_error pm_coordinator_rusage_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_rlimit_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_priority_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);

enum pm_coordinator_error pm_coordinator_affinity_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);
enum pm_coordinator_error pm_coordinator_ptrace_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);

enum pm_coordinator_error pm_coordinator_shutdown_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);

enum pm_coordinator_error pm_coordinator_service_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);

enum pm_coordinator_error pm_coordinator_register_core_services(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context
);

enum pm_coordinator_error pm_coordinator_sandbox_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);

enum pm_coordinator_error pm_coordinator_container_request(
    struct pm_coordinator *coordinator,
    const struct pm_coordinator_backend *backend,
    void *backend_context,
    const struct ipc_message *message,
    struct pm_coordinator_response *response
);

#endif

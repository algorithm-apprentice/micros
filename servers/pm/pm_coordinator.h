#ifndef MICROS_SERVERS_PM_COORDINATOR_H
#define MICROS_SERVERS_PM_COORDINATOR_H

#include "micros/rs.h"
#include "micros/spawn.h"
#include "micros/runtime.h"
#include "servers/pm/pm_core.h"

enum micros_pm_coordinator_error {
    MICROS_PM_COORDINATOR_OK = 0,
    MICROS_PM_COORDINATOR_ERROR_ARGUMENT,
    MICROS_PM_COORDINATOR_ERROR_STATE,
    MICROS_PM_COORDINATOR_ERROR_INVARIANT,
};

struct micros_pm_coordinator_bindings {
    micros_endpoint_t self;
    micros_endpoint_t vm;
    micros_endpoint_t vfs;
    micros_endpoint_t rs;
    micros_endpoint_t blk;
    micros_endpoint_t tty;
    micros_endpoint_t mfs;
    micros_endpoint_t net;
    micros_endpoint_t sched;
};

struct micros_pm_supervised_service {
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
    uint32_t pending_crash_reason;
    uint32_t last_instance_id;
    micros_endpoint_t last_endpoint;
    uint64_t current_pid;
    struct micros_pm_process_handle current_process;
    struct micros_rs_hw_policy hw_policy;
    char label[32];
    char cmdline[MICROS_PM_SERVICE_CMDLINE_MAX];
};

enum micros_pm_shutdown_phase {
    MICROS_PM_SHUTDOWN_PHASE_IDLE = 0,
    MICROS_PM_SHUTDOWN_PHASE_GRACE = 1,
    MICROS_PM_SHUTDOWN_PHASE_KILLING = 2,
    MICROS_PM_SHUTDOWN_PHASE_COMPLETED = 3,
};

struct micros_pm_coordinator {
    uint64_t initialization_magic;
    struct micros_pm_table *table;
    struct micros_pm_coordinator_bindings bindings;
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
    struct micros_pm_process_handle shutdown_caller;
    uint64_t shutdown_deadline_ns;
    uint64_t ptrace_exit_pending_mask;
    uint8_t request_bytes[MICROS_SPAWN_REQUEST_SIZE_MAX];
    struct micros_pm_supervised_service supervised[MICROS_PM_SUPERVISED_CAPACITY];
};

enum micros_pm_coordinator_protocol_status {
    MICROS_PM_COORDINATOR_PROTOCOL_OK = 0,
    MICROS_PM_COORDINATOR_PROTOCOL_ERROR_ARGUMENT,
    MICROS_PM_COORDINATOR_PROTOCOL_ERROR_MESSAGE,
};

struct micros_pm_coordinator_control_result {
    int32_t result;
    uint32_t reserved;
    uint64_t output[4];
};

struct micros_pm_coordinator_backend {
    micros_runtime_result_t (*reserve)(
        void *context, struct micros_pm_reservation_result *result
    );
    micros_runtime_result_t (*abort_reserved)(void *context, uint64_t transaction);
    micros_runtime_result_t (*prepare_execution)(
        void *context, uint64_t transaction, uint64_t load_token,
        uint64_t mapping_generation, struct micros_pm_prepared_result *result
    );
    micros_runtime_result_t (*prepare_fork)(
        void *context, uint64_t transaction, uint64_t load_token,
        uint64_t mapping_generation, micros_endpoint_t parent_endpoint,
        uint64_t child_pid, struct micros_pm_prepared_result *result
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
        void *context, micros_endpoint_t endpoint, struct micros_pm_exit_begin_result *result
    );
    micros_runtime_result_t (*exit_detach)(
        void *context, uint64_t exit_token, micros_endpoint_t endpoint
    );
    micros_runtime_result_t (*release_exited_process)(void *context, uint64_t exit_token);
    micros_runtime_result_t (*exec_begin)(
        void *context, micros_endpoint_t caller_endpoint, uint64_t reservation_token,
        uint64_t staging_load_token, uint64_t staging_mapping_generation
    );
    micros_runtime_result_t (*exec_finish)(
        void *context, micros_endpoint_t caller_endpoint, uint64_t reservation_token,
        uint64_t final_load_token, uint64_t staging_mapping_generation, bool stop_on_entry
    );
    micros_runtime_result_t (*signal_stage)(
        void *context, micros_endpoint_t endpoint, const struct micros_pm_signal_delivery *delivery
    );
    micros_runtime_result_t (*signal_return)(
        void *context, micros_endpoint_t endpoint, uint64_t frame_sp,
        struct micros_pm_signal_return_result *result
    );
    micros_runtime_result_t (*signal_stop)(
        void *context, micros_endpoint_t endpoint, bool stop
    );
    micros_runtime_result_t (*kill_begin)(
        void *context, micros_endpoint_t endpoint, struct micros_pm_exit_begin_result *result
    );
    micros_runtime_result_t (*clock_read)(
        void *context, micros_endpoint_t endpoint, struct micros_pm_clock_info *result
    );
    micros_runtime_result_t (*timer_arm)(void *context, uint64_t deadline_ns);
    micros_runtime_result_t (*rusage_read)(
        void *context, micros_endpoint_t endpoint, struct micros_pm_rusage_snapshot *result
    );
    micros_runtime_result_t (*trace_regs)(
        void *context, micros_endpoint_t endpoint, bool write, struct micros_user_context *regs
    );
    micros_runtime_result_t (*trace_mem)(
        void *context, micros_endpoint_t endpoint, uint32_t mode, uint64_t target_va,
        void *buffer, uint32_t length
    );
    micros_runtime_result_t (*trace_resume)(void *context, micros_endpoint_t endpoint);
    micros_runtime_result_t (*trace_syscall)(
        void *context, micros_endpoint_t endpoint, bool enable
    );
    micros_runtime_result_t (*system_shutdown)(void *context, uint32_t mode);
    micros_runtime_result_t (*query_load)(
        void *context, struct micros_load_info *info_out
    );
    micros_runtime_result_t (*system_snapshot)(
        void *context, struct micros_kernel_system_snapshot *snapshot_out
    );
    micros_runtime_result_t (*set_priority)(
        void *context, micros_endpoint_t endpoint, uint8_t priority
    );
    micros_runtime_result_t (*set_affinity)(
        void *context, micros_endpoint_t endpoint, uint64_t cpu_mask
    );
    micros_runtime_result_t (*get_affinity)(
        void *context, micros_endpoint_t endpoint
    );
    micros_runtime_result_t (*reincarnate_core_service)(
        void *context, micros_endpoint_t old_endpoint,
        struct micros_pm_reincarnate_result *result
    );
    micros_runtime_result_t (*grant_create)(
        void *context, micros_endpoint_t grantee, uintptr_t base,
        size_t length, uint32_t permissions, micros_grant_t *grant
    );
    micros_runtime_result_t (*grant_revoke)(void *context, micros_grant_t grant);
    micros_runtime_result_t (*grant_copy_from)(
        void *context, micros_endpoint_t grantor, micros_grant_t grant,
        size_t offset, uintptr_t local_address, size_t length
    );
    micros_runtime_result_t (*grant_copy_to)(
        void *context, micros_endpoint_t grantor, micros_grant_t grant,
        size_t offset, uintptr_t local_address, size_t length
    );
    micros_runtime_result_t (*call)(
        void *context, micros_endpoint_t peer, struct micros_ipc_message *message
    );
    micros_runtime_result_t (*reply)(
        void *context, uint64_t token, const struct micros_ipc_message *message
    );
};

struct micros_pm_coordinator_child {
    struct micros_pm_process_handle process;
    uint64_t pid;
    micros_endpoint_t endpoint;
    uint32_t reserved;
};

enum micros_pm_coordinator_response_kind {
    MICROS_PM_COORDINATOR_RESPONSE_REPLY = 0,
    MICROS_PM_COORDINATOR_RESPONSE_PARENT_LOST,
    MICROS_PM_COORDINATOR_RESPONSE_EXIT_ACCEPTED,
    MICROS_PM_COORDINATOR_RESPONSE_WAIT_BLOCKED,
    MICROS_PM_COORDINATOR_RESPONSE_WAIT_REPLY_COMPLETED,
    MICROS_PM_COORDINATOR_RESPONSE_EXEC_COMMITTED,
    MICROS_PM_COORDINATOR_RESPONSE_SIGNAL_HANDLED,
    MICROS_PM_COORDINATOR_RESPONSE_SHUTDOWN_PENDING,
};

struct micros_pm_coordinator_response {
    enum micros_pm_coordinator_response_kind kind;
    uint32_t reserved;
    uint64_t reply_token;
    struct micros_ipc_message message;
};

enum micros_pm_coordinator_error micros_pm_coordinator_initialize(
    struct micros_pm_coordinator *coordinator,
    struct micros_pm_table *table,
    const struct micros_pm_coordinator_bindings *bindings
);

enum micros_pm_coordinator_protocol_status
micros_pm_coordinator_build_vfs_control(
    uint32_t command,
    const uint64_t arguments[5],
    struct micros_ipc_message *message
);
enum micros_pm_coordinator_protocol_status
micros_pm_coordinator_build_vm_control(
    uint32_t command,
    const uint64_t arguments[5],
    struct micros_ipc_message *message
);
enum micros_pm_coordinator_protocol_status
micros_pm_coordinator_decode_vfs_result(
    micros_endpoint_t peer,
    uint32_t command,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_control_result *result
);
enum micros_pm_coordinator_protocol_status
micros_pm_coordinator_decode_vm_result(
    micros_endpoint_t peer,
    uint32_t command,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_control_result *result
);

enum micros_pm_coordinator_error micros_pm_coordinator_spawn_init(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const uint8_t *request_bytes,
    size_t request_size,
    struct micros_pm_coordinator_child *child
);

enum micros_pm_coordinator_error micros_pm_coordinator_spawn_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_parent_lost(
    struct micros_pm_coordinator *coordinator,
    uint64_t reply_token
);
enum micros_pm_coordinator_error micros_pm_coordinator_exit_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_fault_exit(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    micros_endpoint_t endpoint,
    int32_t exit_code
);
enum micros_pm_coordinator_error micros_pm_coordinator_wait_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_exec_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_fork_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_signal_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_job_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_cred_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_timer_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_timer_tick(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
);
enum micros_pm_coordinator_error micros_pm_coordinator_sync_clock(
    const struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
);
enum micros_pm_coordinator_error micros_pm_coordinator_vfs_notification(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    uint64_t events
);
enum micros_pm_coordinator_error micros_pm_coordinator_rusage_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_rlimit_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_priority_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);

enum micros_pm_coordinator_error micros_pm_coordinator_affinity_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);
enum micros_pm_coordinator_error micros_pm_coordinator_ptrace_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);

enum micros_pm_coordinator_error micros_pm_coordinator_shutdown_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);

enum micros_pm_coordinator_error micros_pm_coordinator_service_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);

enum micros_pm_coordinator_error micros_pm_coordinator_register_core_services(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context
);

enum micros_pm_coordinator_error micros_pm_coordinator_sandbox_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);

enum micros_pm_coordinator_error micros_pm_coordinator_container_request(
    struct micros_pm_coordinator *coordinator,
    const struct micros_pm_coordinator_backend *backend,
    void *backend_context,
    const struct micros_ipc_message *message,
    struct micros_pm_coordinator_response *response
);

#endif

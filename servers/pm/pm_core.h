#ifndef MICROS_SERVERS_PM_CORE_H
#define MICROS_SERVERS_PM_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/bootstrap.h"
#include "micros/endpoint.h"
#include "micros/ipc.h"
#include "micros/pm.h"
#include "micros/signal.h"

#define MICROS_PM_RESOURCE_KERNEL_PROCESS UINT32_C(0x00000001)
#define MICROS_PM_RESOURCE_VFS_IMAGE UINT32_C(0x00000002)
#define MICROS_PM_RESOURCE_VM_MAPPINGS UINT32_C(0x00000004)
#define MICROS_PM_RESOURCE_VFS_DESCRIPTORS UINT32_C(0x00000008)
#define MICROS_PM_RESOURCE_KERNEL_EXECUTION UINT32_C(0x00000010)
#define MICROS_PM_RESOURCE_PM_VFS_COMMIT UINT32_C(0x00000020)

enum micros_pm_model_error {
    MICROS_PM_MODEL_OK = 0,
    MICROS_PM_MODEL_ERROR_ARGUMENT,
    MICROS_PM_MODEL_ERROR_STORAGE,
    MICROS_PM_MODEL_ERROR_STATE,
    MICROS_PM_MODEL_ERROR_CAPACITY,
    MICROS_PM_MODEL_ERROR_STALE,
    MICROS_PM_MODEL_ERROR_BUSY,
    MICROS_PM_MODEL_ERROR_INVARIANT,
};

enum micros_pm_protocol_status {
    MICROS_PM_PROTOCOL_OK = 0,
    MICROS_PM_PROTOCOL_BAD_TYPE,
    MICROS_PM_PROTOCOL_BAD_VERSION,
    MICROS_PM_PROTOCOL_MALFORMED,
    MICROS_PM_PROTOCOL_INVARIANT,
};

enum micros_pm_process_state {
    MICROS_PM_PROCESS_FREE = 0,
    MICROS_PM_PROCESS_SPAWNING,
    MICROS_PM_PROCESS_RUNNING,
    MICROS_PM_PROCESS_EXITING,
    MICROS_PM_PROCESS_ZOMBIE,
    MICROS_PM_PROCESS_QUARANTINED,
};

enum micros_pm_spawn_stage {
    MICROS_PM_SPAWN_NONE = 0,
    MICROS_PM_SPAWN_PM_RECORD_RESERVED,
    MICROS_PM_SPAWN_KERNEL_PROCESS_RESERVED,
    MICROS_PM_SPAWN_VFS_IMAGE_PREPARED,
    MICROS_PM_SPAWN_VM_MAPPINGS_FROZEN,
    MICROS_PM_SPAWN_VFS_DESCRIPTORS_PREPARED,
    MICROS_PM_SPAWN_KERNEL_EXECUTION_PREPARED,
    MICROS_PM_SPAWN_PM_VFS_COMMITTED,
};

enum micros_pm_exit_stage {
    MICROS_PM_EXIT_STAGE_NONE = 0,
    MICROS_PM_EXIT_STAGE_STOPPED,
    MICROS_PM_EXIT_STAGE_VM_RELEASE_PENDING,
    MICROS_PM_EXIT_STAGE_KERNEL_PROCESS_EMPTY,
};

enum micros_pm_wait_action {
    MICROS_PM_WAIT_ACTION_NONE = 0,
    MICROS_PM_WAIT_ACTION_REPLY,
    MICROS_PM_WAIT_ACTION_BLOCKED,
};

enum micros_pm_spawn_rollback_resource {
    MICROS_PM_ROLLBACK_NONE = 0,
    MICROS_PM_ROLLBACK_PM_VFS_COMMIT,
    MICROS_PM_ROLLBACK_KERNEL_EXECUTION,
    MICROS_PM_ROLLBACK_VFS_DESCRIPTORS,
    MICROS_PM_ROLLBACK_VM_MAPPINGS,
    MICROS_PM_ROLLBACK_VFS_IMAGE,
    MICROS_PM_ROLLBACK_KERNEL_PROCESS,
};

struct micros_pm_request {
    uint32_t type;
    uint32_t flags;
    micros_endpoint_t source;
    uint32_t reserved;
    uint64_t reply_token;
    uint64_t child_pid;
    int32_t exit_code;
    uint32_t grant;
    uint32_t request_size;
    uint32_t signal_number;
    uint32_t signal_disposition;
    uint32_t target_scope;
    uint64_t signal_mask;
    uint64_t signal_handler_pc;
    uint64_t signal_restorer_pc;
    uint64_t secondary_id;
    uint32_t cred_a;
    uint32_t cred_b;
    uint32_t cred_c;
    uint32_t cred_count;
    uint32_t cred_groups[MICROS_CRED_GROUPS_MAX];
    uint32_t time_arg0;
    uint32_t time_arg1;
    uint64_t time_val0;
    uint64_t time_val1;
};

struct micros_pm_command_name {
    uint32_t length;
    uint8_t bytes[MICROS_PM_PROCESS_COMMAND_CAPACITY];
};

struct micros_pm_spawn_resources {
    uint64_t parent_reply_token;
    uint64_t kernel_transaction;
    uint64_t vfs_image_token;
    uint64_t vm_load_token;
    uint64_t mapping_generation;
    uint64_t vfs_descriptor_token;
    uint64_t kernel_prepared_token;
    uint64_t pm_vfs_commit_token;
    micros_endpoint_t prepared_endpoint;
    bool rollback_active;
    bool rollback_parent_lost;
    uint16_t reserved0;
    uint32_t reserved;
};

struct micros_pm_spawn_rollback_action {
    enum micros_pm_spawn_rollback_resource resource;
    enum micros_pm_spawn_stage expected_stage;
    bool complete;
    bool parent_lost;
    uint16_t reserved0;
    uint32_t reserved1;
    uint64_t token;
    uint64_t secondary_token;
    uint64_t reply_token;
    micros_endpoint_t endpoint;
    uint32_t reserved2;
};

struct micros_pm_wait_state {
    bool active;
    bool result_ready;
    uint16_t reserved;
    uint32_t flags;
    uint64_t selector;
    uint64_t reply_token;
    struct micros_pm_process_handle pending_child;
};

struct micros_pm_wait_outcome {
    enum micros_pm_wait_action action;
    enum micros_pm_result result;
    uint64_t reply_token;
    uint64_t child_pid;
    enum micros_pm_exit_kind exit_kind;
    int32_t exit_code;
    uint32_t child_uid;
    bool nowait;
    bool waitid_info;
    bool traced_stop;
    struct micros_pm_process_handle parent;
    struct micros_pm_process_handle child;
};

enum {
    MICROS_PM_WAIT_OUTCOME_CAPACITY = 3,
};

struct micros_pm_wait_outcomes {
    uint32_t count;
    uint32_t reserved;
    struct micros_pm_wait_outcome
        entries[MICROS_PM_WAIT_OUTCOME_CAPACITY];
};

struct micros_pm_exit_effects {
    bool aborted_spawn;
    uint8_t reserved0[3];
    uint32_t rollback_resources;
    struct micros_pm_process_handle aborted_child;
    uint32_t reparented_count;
    uint32_t reserved1;
};

enum {
    MICROS_PM_SIGNAL_HANDLER_CAPACITY = 128,
    MICROS_PM_TIMER_CAPACITY = 32,
    MICROS_PM_SIGQUEUE_CAPACITY = 64,
    MICROS_PM_SIGQUEUE_PER_PROCESS_MAX = 32,
};

#define MICROS_PM_TIMER_FLAG_ACTIVE UINT8_C(0x01)
#define MICROS_PM_TIMER_FLAG_ARMED UINT8_C(0x02)
#define MICROS_PM_TIMER_FLAG_ITIMER_REAL UINT8_C(0x04)
#define MICROS_PM_TIMER_FLAG_SIGEV_NONE UINT8_C(0x08)
#define MICROS_PM_TIMER_FLAG_ABSTIME UINT8_C(0x10)
#define MICROS_PM_TIMER_FLAG_DEFINED_MASK UINT8_C(0x1f)

struct micros_pm_timer_entry {
    uint16_t owner_slot;
    uint8_t clock_id;
    uint8_t signo;
    uint8_t flags;
    uint8_t reserved0;
    uint16_t timer_id;
    uint32_t overruns;
    uint32_t reserved1;
    uint64_t deadline_ns;
    uint64_t interval_ns;
};

_Static_assert(
    sizeof(struct micros_pm_timer_entry) == 32,
    "PM timer entry must have zero unnamed padding"
);

#define MICROS_PM_SIGNAL_FLAG_STOPPED UINT8_C(0x01)
#define MICROS_PM_SIGNAL_FLAG_STOP_UNREPORTED UINT8_C(0x02)
#define MICROS_PM_SIGNAL_FLAG_CONT_UNREPORTED UINT8_C(0x04)
#define MICROS_PM_SIGNAL_FLAG_SIGSUSPEND UINT8_C(0x08)
#define MICROS_PM_SIGNAL_FLAG_NOCLDSTOP UINT8_C(0x10)
#define MICROS_PM_SIGNAL_FLAG_SIGWAIT UINT8_C(0x20)
#define MICROS_PM_SIGNAL_FLAG_SIGWAIT_TIMEOUT UINT8_C(0x40)
#define MICROS_PM_SIGNAL_FLAG_DEFINED_MASK UINT8_C(0x7f)

struct micros_pm_sigaction_entry {
    uint16_t owner_slot;
    uint8_t signo;
    uint8_t flags;
    uint32_t reserved;
    uint64_t sa_mask;
    uint64_t handler_pc;
    uint64_t restorer_pc;
};

struct micros_pm_sigqueue_entry {
    uint16_t owner_slot;
    uint8_t signo;
    uint8_t reserved0;
    int32_t si_code;
    uint64_t seq;
    uint64_t sender_pid;
    uint32_t sender_uid;
    uint32_t reserved1;
    uint64_t si_value;
};

_Static_assert(
    sizeof(struct micros_pm_sigaction_entry) == 32,
    "PM sigaction entry must have zero unnamed padding"
);
_Static_assert(
    sizeof(struct micros_pm_sigqueue_entry) == 40,
    "PM sigqueue entry must have zero unnamed padding"
);

struct micros_pm_signal_state {
    uint64_t mask;
    uint64_t pending;
    uint64_t ignored;
    uint64_t caught;
    uint64_t sigsuspend_saved_mask;
    uint64_t sigsuspend_reply_token;
    uint8_t flags;
    uint8_t stop_signal;
    uint8_t deferred_kill_signal;
    uint8_t reserved[5];
};

struct micros_pm_process_record {
    enum micros_pm_process_state state;
    uint32_t generation;
    uint64_t pid;
    struct micros_pm_process_handle parent;
    bool init_candidate;
    bool reaper;
    uint16_t reserved0;
    micros_endpoint_t endpoint;
    uint64_t load_token;
    uint64_t mapping_generation;
    enum micros_pm_spawn_stage spawn_stage;
    struct micros_pm_spawn_resources spawn;
    enum micros_pm_exit_stage exit_stage;
    enum micros_pm_exit_kind exit_kind;
    int32_t exit_code;
    uint32_t reserved1;
    uint64_t exit_transaction;
    struct micros_pm_wait_state wait;
    struct micros_pm_command_name command;
    bool reap_pending;
    bool has_execd;
    bool has_ctty;
    uint8_t ngroups;
    uint8_t sleep_clock_id;
    uint8_t sleep_flags;
    int8_t nice_value;
    uint8_t reserved2;
    uint64_t sleep_reply_token;
    uint64_t sleep_deadline_ns;
    uint64_t pgid;
    uint64_t sid;
    uint32_t ruid;
    uint32_t euid;
    uint32_t suid;
    uint32_t rgid;
    uint32_t egid;
    uint32_t sgid;
    uint32_t groups[MICROS_CRED_GROUPS_MAX];
    struct micros_pm_signal_state signals;
};

#define MICROS_PM_TRACE_FLAG_STOPPED UINT8_C(0x01)
#define MICROS_PM_TRACE_FLAG_STOP_UNREPORTED UINT8_C(0x02)
#define MICROS_PM_TRACE_FLAG_FAULT_CLAIMED UINT8_C(0x04)
#define MICROS_PM_TRACE_FLAG_BYPASS_ONCE UINT8_C(0x08)
#define MICROS_PM_TRACE_FLAG_SYSGOOD UINT8_C(0x10)
#define MICROS_PM_TRACE_FLAG_SYSCALL UINT8_C(0x20)
#define MICROS_PM_TRACE_FLAG_SYSCALL_STOP UINT8_C(0x40)

struct micros_pm_rusage_counts {
    uint64_t utime_ns;
    uint64_t stime_ns;
    uint64_t maxrss_kib;
    uint64_t minflt;
    uint64_t majflt;
    uint64_t nvcsw;
    uint64_t nivcsw;
};

struct micros_pm_process_ext {
    struct micros_pm_rusage_counts self_rusage;
    struct micros_pm_rusage_counts child_rusage;
    uint64_t rlim_core_cur;
    uint64_t rlim_core_max;
    uint32_t rlim_stack_cur;
    uint32_t rlim_stack_max;
    uint32_t rlim_as_cur;
    uint32_t rlim_as_max;
    uint64_t itimer_virt_deadline_ns;
    uint64_t itimer_virt_interval_ns;
    uint64_t itimer_prof_deadline_ns;
    uint64_t itimer_prof_interval_ns;
    struct micros_pm_process_handle tracer;
    uint8_t trace_flags;
    uint8_t trace_stop_signal;
    uint8_t rlim_nofile_cur;
    uint8_t rlim_nofile_max;
    uint32_t wait_rusage_grant;
    uint64_t rlim_fsize_cur;
    uint64_t rlim_fsize_max;
    uint64_t rlim_data_cur;
    uint64_t rlim_data_max;
    uint64_t rlim_cpu_cur;
    uint64_t rlim_cpu_max;
    uint64_t rlim_cpu_warn_count;
    uint64_t trace_event_msg;
};

_Static_assert(
    sizeof(struct micros_pm_process_ext) == 256,
    "PM process ext sidecar must have zero unnamed padding"
);

#include "micros/container.h"
#include "micros/sandbox.h"

struct micros_pm_sandbox_state {
    uint32_t flags;
    uint32_t promises;
    uint32_t exec_promises;
    uint32_t reserved;
};

struct micros_pm_uts_ns {
    uint8_t in_use;
    uint8_t refcount;
    uint8_t hostname_len;
    uint8_t reserved;
    char hostname[MICROS_UTS_HOSTNAME_MAX];
};

struct micros_pm_pid_ns {
    uint8_t in_use;
    uint8_t refcount;
    uint8_t init_exited;
    uint8_t reserved0;
    uint32_t reserved1;
    uint64_t last_ns_pid;
    struct micros_pm_process_handle init_process;
};

struct micros_pm_cgroup {
    uint8_t in_use;
    uint8_t id;
    uint16_t reserved0;
    uint32_t pids_current;
    uint32_t pids_max;
    uint32_t pids_events;
    uint32_t cpu_weight;
    uint32_t reserved1;
    uint64_t memory_max_bytes;
    uint64_t cpu_usage_ns;
    char name[MICROS_CGROUP_NAME_MAX];
};

struct micros_pm_container_proc {
    uint64_t ns_pid;
    uint8_t uts_ns;
    uint8_t pid_ns;
    uint8_t pending_pid_ns;
    uint8_t mnt_ns;
    uint8_t cgroup_id;
    uint8_t net_ns;
    uint8_t reserved[2];
};

_Static_assert(
    sizeof(struct micros_pm_sandbox_state) == 16,
    "PM sandbox state must have zero unnamed padding"
);
_Static_assert(
    sizeof(struct micros_pm_uts_ns) == 68,
    "PM uts_ns must have zero unnamed padding"
);
_Static_assert(
    sizeof(struct micros_pm_pid_ns) == 24,
    "PM pid_ns must have zero unnamed padding"
);
_Static_assert(
    sizeof(struct micros_pm_cgroup) == 72,
    "PM cgroup must have zero unnamed padding"
);
_Static_assert(
    sizeof(struct micros_pm_container_proc) == 16,
    "PM container_proc must have zero unnamed padding"
);

struct micros_pm_table {
    uint64_t initialization_magic;
    bool runtime_enabled;
    bool init_attempted;
    bool pid_exhausted;
    uint8_t reserved0[5];
    uint64_t last_pid;
    uint64_t ctty_sid;
    uint64_t ctty_fg_pgid;
    int64_t realtime_offset_ns;
    uint64_t kernel_timer_deadline_ns;
    uint16_t next_timer_id;
    uint16_t timer_reserved[3];
    struct micros_pm_process_handle reaper;
    uint64_t allocation_origin;
    struct micros_pm_process_handle spawning;
    uint16_t endpoint_owners[MICROS_PROCESS_CAPACITY];
    struct micros_pm_process_record
        records[MICROS_PM_PROCESS_CAPACITY];
    struct micros_pm_sigaction_entry
        signal_handlers[MICROS_PM_SIGNAL_HANDLER_CAPACITY];
    struct micros_pm_timer_entry
        timers[MICROS_PM_TIMER_CAPACITY];
    struct micros_pm_process_ext
        ext[MICROS_PM_PROCESS_CAPACITY];
    uint64_t next_sigqueue_seq;
    struct micros_pm_sigqueue_entry
        sigqueue[MICROS_PM_SIGQUEUE_CAPACITY];
    uint64_t timer_sival[MICROS_PM_TIMER_CAPACITY];
    struct micros_pm_sandbox_state
        sandbox[MICROS_PM_PROCESS_CAPACITY];
    struct micros_pm_uts_ns
        uts_ns[MICROS_UTS_NS_CAPACITY];
    struct micros_pm_pid_ns
        pid_ns[MICROS_PID_NS_CAPACITY];
    struct micros_pm_cgroup
        cgroups[MICROS_CGROUP_CAPACITY];
    struct micros_pm_container_proc
        container[MICROS_PM_PROCESS_CAPACITY];
};

_Static_assert(
    sizeof(struct micros_pm_process_record) == 376,
    "PM process record must remain compact with zero unnamed padding"
);
_Static_assert(
    sizeof(struct micros_pm_table) == 51968,
    "PM table size changed unexpectedly"
);

enum micros_pm_protocol_status micros_pm_decode_request(
    const struct micros_ipc_message *message,
    struct micros_pm_request *request
);

enum micros_pm_model_error micros_pm_command_name_build(
    const uint8_t *request_bytes,
    size_t request_size,
    struct micros_pm_command_name *command
);

bool micros_pm_command_name_validate(
    const struct micros_pm_command_name *command
);

enum micros_pm_model_error micros_pm_process_snapshot_build(
    const struct micros_pm_table *table,
    uint8_t page[MICROS_PM_PROCESS_LIST_BUFFER_SIZE],
    uint32_t *record_count
);

enum micros_pm_model_error micros_pm_process_snapshot_build_for_caller(
    const struct micros_pm_table *table,
    uint16_t viewer_slot,
    uint8_t page[MICROS_PM_PROCESS_LIST_BUFFER_SIZE],
    uint32_t *record_count
);

enum micros_pm_model_error micros_pm_system_snapshot_build(
    const struct micros_pm_table *table,
    const struct micros_kernel_system_snapshot *kernel_snapshot,
    uint8_t page[MICROS_PM_PROCESS_LIST_BUFFER_SIZE],
    uint32_t *record_count
);

enum micros_pm_model_error micros_pm_system_snapshot_build_for_caller(
    const struct micros_pm_table *table,
    uint16_t viewer_slot,
    const struct micros_kernel_system_snapshot *kernel_snapshot,
    uint8_t page[MICROS_PM_PROCESS_LIST_BUFFER_SIZE],
    uint32_t *record_count
);

enum micros_pm_model_error micros_pm_build_result(
    uint32_t request_type,
    enum micros_pm_result result,
    uint64_t child_pid,
    enum micros_pm_exit_kind exit_kind,
    int32_t exit_code,
    struct micros_ipc_message *message
);

uint8_t micros_pm_nice_to_kernel_priority(int8_t nice_value);

enum micros_pm_model_error micros_pm_build_process_list_result(
    enum micros_pm_result result,
    uint32_t record_count,
    struct micros_ipc_message *message
);

enum micros_pm_model_error micros_pm_build_service_result(
    enum micros_pm_result result,
    uint64_t pid,
    uint8_t rs_state,
    uint8_t restart_count,
    uint8_t max_restarts,
    uint8_t state_policy,
    uint32_t instance_id,
    micros_endpoint_t endpoint,
    struct micros_ipc_message *message
);

enum micros_pm_model_error micros_pm_build_sigaction_result(
    enum micros_pm_result result,
    uint32_t old_flags,
    uint32_t old_disposition,
    uint64_t old_handler_pc,
    uint64_t old_restorer_pc,
    uint64_t old_mask,
    struct micros_ipc_message *message
);

enum micros_pm_model_error micros_pm_build_cred_result(
    enum micros_pm_result result,
    uint32_t ngroups,
    uint32_t ruid,
    uint32_t euid,
    uint32_t suid,
    uint32_t rgid,
    uint32_t egid,
    uint32_t sgid,
    struct micros_ipc_message *message
);

enum micros_pm_model_error micros_pm_build_groups_result(
    enum micros_pm_result result,
    uint32_t ngroups,
    const uint32_t groups[MICROS_CRED_GROUPS_MAX],
    struct micros_ipc_message *message
);

enum micros_pm_model_error micros_pm_build_sigprocmask_result(
    enum micros_pm_result result,
    uint64_t old_mask,
    uint64_t pending_mask,
    struct micros_ipc_message *message
);

enum micros_pm_model_error micros_pm_build_sigwait_result(
    enum micros_pm_result result,
    uint32_t signo,
    int32_t si_code,
    uint32_t si_pid,
    uint32_t si_uid,
    uint64_t si_value,
    struct micros_ipc_message *message
);

enum micros_pm_model_error micros_pm_table_initialize(
    struct micros_pm_table *table
);

enum micros_pm_model_error micros_pm_table_validate(
    const struct micros_pm_table *table
);

enum micros_pm_model_error micros_pm_table_validate_metadata(
    const struct micros_pm_table *table
);

enum micros_pm_model_error micros_pm_enable_runtime(
    struct micros_pm_table *table,
    const struct micros_ipc_message *message
);

enum micros_pm_model_error micros_pm_begin_init(
    struct micros_pm_table *table,
    struct micros_pm_process_handle *child,
    uint64_t *pid
);

enum micros_pm_model_error micros_pm_begin_init_named(
    struct micros_pm_table *table,
    const struct micros_pm_command_name *command,
    struct micros_pm_process_handle *child,
    uint64_t *pid
);

enum micros_pm_model_error micros_pm_begin_spawn(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t reply_token,
    struct micros_pm_process_handle *child,
    uint64_t *pid
);

enum micros_pm_model_error micros_pm_begin_spawn_named(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t reply_token,
    const struct micros_pm_command_name *command,
    struct micros_pm_process_handle *child,
    uint64_t *pid
);

enum micros_pm_model_error micros_pm_spawn_reserve_kernel(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t transaction
);

enum micros_pm_model_error micros_pm_spawn_prepare_image(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t image_token
);

enum micros_pm_model_error micros_pm_spawn_freeze_mappings(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t load_token,
    uint64_t mapping_generation
);

enum micros_pm_model_error micros_pm_spawn_prepare_descriptors(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t descriptor_token
);

enum micros_pm_model_error micros_pm_spawn_prepare_execution(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t prepared_token,
    micros_endpoint_t endpoint
);

enum micros_pm_model_error micros_pm_spawn_commit_hidden(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t commit_token
);

enum micros_pm_model_error micros_pm_spawn_activate(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    micros_endpoint_t endpoint,
    uint64_t *reply_token
);

enum micros_pm_model_error micros_pm_exec_complete(
    struct micros_pm_table *table,
    struct micros_pm_process_handle process,
    uint64_t final_load_token,
    uint64_t mapping_generation,
    const struct micros_pm_command_name *command
);

enum micros_pm_model_error micros_pm_fork_complete(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    const struct micros_pm_command_name *command,
    uint64_t child_pid,
    micros_endpoint_t child_endpoint,
    uint64_t load_token,
    uint64_t mapping_generation,
    struct micros_pm_process_handle *child
);

enum micros_pm_model_error micros_pm_spawn_rollback_begin(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    enum micros_pm_spawn_stage expected_stage,
    uint64_t parent_reply_token,
    bool parent_lost,
    struct micros_pm_spawn_rollback_action *action
);

enum micros_pm_model_error micros_pm_spawn_rollback_ack(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    enum micros_pm_spawn_stage expected_stage,
    enum micros_pm_spawn_rollback_resource resource,
    uint64_t token,
    uint64_t secondary_token,
    micros_endpoint_t endpoint,
    struct micros_pm_spawn_rollback_action *action
);

enum micros_pm_model_error micros_pm_exit_begin(
    struct micros_pm_table *table,
    struct micros_pm_process_handle process,
    uint64_t transaction,
    enum micros_pm_exit_kind exit_kind,
    int32_t exit_code,
    struct micros_pm_exit_effects *effects
);

enum micros_pm_model_error micros_pm_exit_detach(
    struct micros_pm_table *table,
    struct micros_pm_process_handle process,
    uint64_t transaction
);

enum micros_pm_model_error micros_pm_exit_release_vm(
    struct micros_pm_table *table,
    struct micros_pm_process_handle process,
    uint64_t transaction
);

enum micros_pm_model_error micros_pm_exit_release_process(
    struct micros_pm_table *table,
    struct micros_pm_process_handle process,
    uint64_t transaction,
    struct micros_pm_wait_outcomes *outcomes
);

enum micros_pm_model_error micros_pm_wait_begin(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t selector,
    uint32_t flags,
    uint64_t reply_token,
    struct micros_pm_wait_outcome *outcome
);

enum micros_pm_model_error micros_pm_wait_resume(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    struct micros_pm_wait_outcome *outcome
);

enum micros_pm_model_error micros_pm_wait_reply_complete(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t reply_token,
    bool accepted
);

enum micros_pm_model_error micros_pm_find_running_by_endpoint(
    const struct micros_pm_table *table,
    micros_endpoint_t endpoint,
    struct micros_pm_process_handle *process,
    uint64_t *pid
);

enum micros_pm_model_error micros_pm_process_resolve(
    const struct micros_pm_table *table,
    struct micros_pm_process_handle handle,
    const struct micros_pm_process_record **record
);

#endif

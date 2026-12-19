#ifndef MICROS_SERVERS_PM_INTERNAL_H
#define MICROS_SERVERS_PM_INTERNAL_H

#include <stddef.h>

#include "servers/pm/pm_core.h"

#define MICROS_PM_INITIALIZATION_MAGIC UINT64_C(0x4d4943524f53504d)
#define MICROS_PM_ENDPOINT_SLOT_MASK ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1)

struct pm_spawn_activation_plan {
    struct micros_pm_table *table;
    struct micros_pm_process_record *record;
    struct micros_pm_process_handle child;
    micros_endpoint_t endpoint;
    bool init_candidate;
    uint64_t parent_reply_token;
    uint64_t load_token;
    uint64_t mapping_generation;
};

struct pm_exit_begin_plan {
    struct micros_pm_table *table;
    struct micros_pm_process_record *record;
    struct micros_pm_process_handle process;
    struct micros_pm_process_handle reaper;
    enum micros_pm_exit_kind exit_kind;
    int32_t exit_code;
};

void pm_common_zero_bytes(void *value, size_t size);
void pm_common_copy_bytes(void *destination, const void *source, size_t size);
bool pm_common_bytes_are_zero(const uint8_t *bytes, size_t size);
static inline enum micros_pm_model_error pm_table_is_initialized(
    const struct micros_pm_table *table
)
{
    if (table == NULL) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    return table->initialization_magic == MICROS_PM_INITIALIZATION_MAGIC
        ? MICROS_PM_MODEL_OK : MICROS_PM_MODEL_ERROR_INVARIANT;
}
enum micros_pm_model_error pm_core_find_running_by_endpoint_prevalidated(
    const struct micros_pm_table *table,
    micros_endpoint_t endpoint,
    struct micros_pm_process_handle *process,
    uint64_t *pid
);
bool pm_common_find_running_by_endpoint_fast(
    const struct micros_pm_table *table,
    micros_endpoint_t endpoint,
    struct micros_pm_process_handle *process,
    uint64_t *pid
);
uint64_t pm_common_read_u64_le(const uint8_t *bytes);
void pm_common_write_u64_le(uint8_t *bytes, uint64_t value);
bool pm_common_handle_is_none(struct micros_pm_process_handle handle);
bool pm_common_handles_equal(
    struct micros_pm_process_handle left,
    struct micros_pm_process_handle right
);
bool pm_common_endpoint_is_concrete(micros_endpoint_t endpoint);
void pm_common_clear_record(
    struct micros_pm_process_record *record,
    enum micros_pm_process_state state
);
struct micros_pm_process_handle pm_common_record_handle(
    uint16_t slot,
    const struct micros_pm_process_record *record
);
enum micros_pm_model_error pm_common_resolve_record(
    const struct micros_pm_table *table,
    struct micros_pm_process_handle handle,
    const struct micros_pm_process_record **record
);
bool pm_validation_record_is_valid(
    const struct micros_pm_table *table,
    uint16_t slot,
    const struct micros_pm_process_record *record
);
enum micros_pm_model_error pm_validation_resolve_record(
    const struct micros_pm_table *table,
    struct micros_pm_process_handle handle,
    const struct micros_pm_process_record **record
);
enum micros_pm_model_error pm_validation_resolve_spawning_record(
    struct micros_pm_table *table,
    struct micros_pm_process_handle handle,
    enum micros_pm_spawn_stage expected_stage,
    struct micros_pm_process_record **record
);
enum micros_pm_model_error pm_validation_check_endpoint(
    const struct micros_pm_table *table,
    micros_endpoint_t endpoint,
    uint16_t excluded_slot
);
enum micros_pm_model_error pm_validation_child_scope(
    const struct micros_pm_table *table,
    struct micros_pm_process_handle parent
);
void pm_common_release_record(struct micros_pm_process_record *record);
void pm_common_clear_wait(struct micros_pm_wait_state *wait);
void pm_common_rusage_add(
    struct micros_pm_rusage_counts *dst,
    const struct micros_pm_rusage_counts *src
);
bool pm_wait_notify_tracer_stop(
    struct micros_pm_table *table,
    struct micros_pm_process_handle tracee,
    int32_t signal_code,
    struct micros_pm_wait_outcome *outcome
);
bool pm_common_wait_matches_child(
    const struct micros_pm_wait_state *wait,
    const struct micros_pm_process_record *child
);
bool pm_common_record_is_child_of(
    const struct micros_pm_process_record *record,
    struct micros_pm_process_handle parent
);
bool pm_common_has_matching_child(
    const struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t selector,
    uint32_t flags
);
bool pm_wait_stage_result(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    struct micros_pm_wait_outcome *outcome
);
bool pm_wait_stage_child(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    struct micros_pm_process_handle child,
    struct micros_pm_wait_outcome *outcome
);
bool pm_wait_notify_status_change(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    enum micros_pm_exit_kind kind,
    int32_t signal_code,
    struct micros_pm_wait_outcome *outcome
);
void pm_signal_clear_process(struct micros_pm_table *table, uint16_t slot);
void pm_signal_reset_on_exec(struct micros_pm_table *table, uint16_t slot);
bool pm_signal_can_fork(const struct micros_pm_table *table, uint16_t parent_slot);
void pm_signal_inherit_on_fork(
    struct micros_pm_table *table,
    uint16_t parent_slot,
    uint16_t child_slot
);
const struct micros_pm_sigaction_entry *pm_signal_find_handler(
    const struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo
);
void pm_signal_reset_handler_to_default(
    struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo
);
enum micros_pm_result pm_signal_apply_sigaction(
    struct micros_pm_table *table,
    uint16_t slot,
    const struct micros_pm_request *request,
    uint32_t *old_flags,
    uint32_t *old_disposition,
    uint64_t *old_handler_pc,
    uint64_t *old_restorer_pc,
    uint64_t *old_mask
);
void pm_signal_apply_sigprocmask(
    struct micros_pm_table *table,
    uint16_t slot,
    uint32_t how,
    uint64_t mask,
    uint64_t *old_mask,
    uint64_t *pending_mask
);
bool pm_signal_find_running_by_pid(
    const struct micros_pm_table *table,
    uint64_t pid,
    struct micros_pm_process_handle *handle
);
bool pm_signal_queue_has_space(
    const struct micros_pm_table *table,
    uint16_t slot
);
bool pm_signal_queue_push(
    struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo,
    int32_t si_code,
    uint64_t sender_pid,
    uint32_t sender_uid,
    uint64_t si_value
);
bool pm_signal_queue_peek(
    const struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo,
    int32_t *si_code,
    uint32_t *si_pid,
    uint32_t *si_uid,
    uint64_t *si_value,
    size_t *index_out
);
bool pm_signal_queue_pop_index(
    struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo,
    size_t index
);
void pm_signal_queue_discard_signo(
    struct micros_pm_table *table,
    uint16_t slot,
    uint32_t signo
);
void pm_signal_queue_discard_mask(
    struct micros_pm_table *table,
    uint16_t slot,
    uint64_t mask
);
bool pm_signal_state_is_clear(const struct micros_pm_signal_state *signals);
bool pm_signal_record_is_valid(
    const struct micros_pm_table *table,
    uint16_t slot,
    const struct micros_pm_process_record *record
);
bool pm_signal_pool_is_valid(const struct micros_pm_table *table);
void pm_timer_clear_process(
    struct micros_pm_table *table,
    uint16_t slot,
    bool include_itimer
);
bool pm_timer_pool_is_valid(const struct micros_pm_table *table);
enum micros_pm_model_error pm_spawn_prepare_activation(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    micros_endpoint_t endpoint,
    struct pm_spawn_activation_plan *plan
);
enum micros_pm_model_error pm_spawn_check_capacity(const struct micros_pm_table *table);
void pm_spawn_commit_activation(
    const struct pm_spawn_activation_plan *plan,
    uint64_t *reply_token
);
enum micros_pm_model_error pm_exit_prepare_begin(
    struct micros_pm_table *table,
    struct micros_pm_process_handle process,
    enum micros_pm_exit_kind exit_kind,
    int32_t exit_code,
    struct pm_exit_begin_plan *plan
);
void pm_exit_commit_begin(
    const struct pm_exit_begin_plan *plan,
    uint64_t transaction,
    struct micros_pm_exit_effects *effects
);
void pm_container_table_init(struct micros_pm_table *table);
void pm_container_init_root_process(
    struct micros_pm_table *table,
    uint16_t slot,
    uint64_t pid
);
bool pm_container_can_fork(
    struct micros_pm_table *table,
    uint16_t parent_slot
);
uint64_t pm_container_predict_child_ns_pid(
    const struct micros_pm_table *table,
    uint16_t parent_slot,
    uint64_t child_global_pid
);
void pm_container_inherit_child(
    struct micros_pm_table *table,
    uint16_t child_slot,
    uint16_t parent_slot,
    uint64_t child_global_pid
);
struct micros_pm_process_handle pm_container_reaper_for_child(
    const struct micros_pm_table *table,
    uint16_t child_slot,
    struct micros_pm_process_handle exiting_parent
);
void pm_container_on_exit_begin(
    struct micros_pm_table *table,
    uint16_t slot
);
void pm_container_release_slot(
    struct micros_pm_table *table,
    uint16_t slot
);
void pm_container_rollback_slot(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child
);
uint64_t pm_container_visible_pid(
    const struct micros_pm_table *table,
    uint16_t viewer_slot,
    uint16_t target_slot
);
uint64_t pm_container_visible_global_id(
    const struct micros_pm_table *table,
    uint16_t viewer_slot,
    uint64_t global_id
);
uint64_t pm_container_resolve_pgrp_for_caller(
    const struct micros_pm_table *table,
    uint16_t caller_slot,
    uint64_t req_pgid
);
bool pm_container_find_running_for_caller(
    const struct micros_pm_table *table,
    uint16_t caller_slot,
    uint64_t pid,
    struct micros_pm_process_handle *out
);
uint64_t pm_container_resolve_wait_selector(
    const struct micros_pm_table *table,
    uint16_t parent_slot,
    uint64_t selector,
    uint32_t flags
);
bool pm_container_is_ns_init(
    const struct micros_pm_table *table,
    uint16_t slot
);
bool pm_container_table_is_valid(const struct micros_pm_table *table);

#endif

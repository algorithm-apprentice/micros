#include "servers/pm/pm_internal.h"

#include "micros/spawn.h"
#include "micros/user_address_space.h"
#include "micros/vm_dynamic.h"

static enum micros_pm_model_error resolve_forward_spawning_record(
    struct micros_pm_table *table,
    struct micros_pm_process_handle handle,
    enum micros_pm_spawn_stage expected_stage,
    struct micros_pm_process_record **record
)
{
    enum micros_pm_model_error error;

    error = pm_validation_resolve_spawning_record(
        table,
        handle,
        expected_stage,
        record
    );
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    if ((*record)->spawn.rollback_active) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }
    return MICROS_PM_MODEL_OK;
}

static enum micros_pm_model_error find_free_slot(
    const struct micros_pm_table *table,
    uint16_t *slot
)
{
    uint16_t index = (uint16_t)table->allocation_origin;

    if (table->allocation_origin >= MICROS_PM_PROCESS_CAPACITY) {
        return MICROS_PM_MODEL_ERROR_INVARIANT;
    }
    for (uint16_t inspected = 0; inspected < MICROS_PM_PROCESS_CAPACITY; ++inspected) {
        const struct micros_pm_process_record *record = &table->records[index];

        if (record->state < MICROS_PM_PROCESS_FREE || record->state > MICROS_PM_PROCESS_QUARANTINED) {
            return MICROS_PM_MODEL_ERROR_INVARIANT;
        }
        if (record->state == MICROS_PM_PROCESS_FREE || record->state == MICROS_PM_PROCESS_QUARANTINED) {
            if (!pm_validation_record_is_valid(table, index, record)) {
                return MICROS_PM_MODEL_ERROR_INVARIANT;
            }
            if (record->state == MICROS_PM_PROCESS_FREE) {
                *slot = index;
                return MICROS_PM_MODEL_OK;
            }
        }
        index = (uint16_t)((index + 1) % MICROS_PM_PROCESS_CAPACITY);
    }
    return MICROS_PM_MODEL_ERROR_CAPACITY;
}

enum micros_pm_model_error pm_spawn_check_capacity(const struct micros_pm_table *table)
{
    uint16_t slot;

    if (table->pid_exhausted || table->last_pid == UINT64_MAX) {
        return MICROS_PM_MODEL_ERROR_CAPACITY;
    }
    return find_free_slot(table, &slot);
}

static enum micros_pm_model_error allocate_record(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    bool init_candidate,
    uint64_t parent_reply_token,
    const struct micros_pm_command_name *command,
    struct micros_pm_process_handle *child,
    uint64_t *pid
)
{
    struct micros_pm_process_record *record;
    struct micros_pm_process_handle new_handle;
    uint64_t new_pid;
    uint16_t slot;
    enum micros_pm_model_error error;

    if (table->pid_exhausted || table->last_pid == UINT64_MAX) {
        return MICROS_PM_MODEL_ERROR_CAPACITY;
    }
    error = find_free_slot(table, &slot);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }

    new_pid = table->last_pid + 1;
    record = &table->records[slot];
    ++record->generation;
    pm_common_clear_record(record, MICROS_PM_PROCESS_SPAWNING);
    pm_common_zero_bytes(&table->ext[slot], sizeof(table->ext[slot]));
    pm_common_zero_bytes(&table->sandbox[slot], sizeof(table->sandbox[slot]));
    if (init_candidate || pm_common_handle_is_none(parent)) {
        table->ext[slot].rlim_core_cur = 0;
        table->ext[slot].rlim_core_max = MICROS_PM_CORE_LIMIT_DEFAULT;
        table->ext[slot].rlim_nofile_cur = MICROS_SPAWN_DESCRIPTOR_CAPACITY;
        table->ext[slot].rlim_nofile_max = MICROS_SPAWN_DESCRIPTOR_CAPACITY;
        table->ext[slot].rlim_stack_cur =
            (uint32_t)(MICROS_APPLICATION_STACK_TOP - MICROS_APPLICATION_STACK_BASE);
        table->ext[slot].rlim_stack_max =
            (uint32_t)(MICROS_APPLICATION_STACK_TOP - MICROS_APPLICATION_STACK_BASE);
        table->ext[slot].rlim_as_cur =
            MICROS_VM_DYNAMIC_LIMIT - MICROS_USER_VIRTUAL_BASE;
        table->ext[slot].rlim_as_max =
            MICROS_VM_DYNAMIC_LIMIT - MICROS_USER_VIRTUAL_BASE;
        table->ext[slot].rlim_fsize_cur = MICROS_PM_RLIM_INFINITY;
        table->ext[slot].rlim_fsize_max = MICROS_PM_RLIM_INFINITY;
        table->ext[slot].rlim_data_cur = MICROS_PM_RLIM_INFINITY;
        table->ext[slot].rlim_data_max = MICROS_PM_RLIM_INFINITY;
        table->ext[slot].rlim_cpu_cur = MICROS_PM_RLIM_INFINITY;
        table->ext[slot].rlim_cpu_max = MICROS_PM_RLIM_INFINITY;
        table->ext[slot].rlim_cpu_warn_count = 0;
    } else {
        table->ext[slot].rlim_core_cur = table->ext[parent.slot].rlim_core_cur;
        table->ext[slot].rlim_core_max = table->ext[parent.slot].rlim_core_max;
        table->ext[slot].rlim_nofile_cur = table->ext[parent.slot].rlim_nofile_cur;
        table->ext[slot].rlim_nofile_max = table->ext[parent.slot].rlim_nofile_max;
        table->ext[slot].rlim_stack_cur = table->ext[parent.slot].rlim_stack_cur;
        table->ext[slot].rlim_stack_max = table->ext[parent.slot].rlim_stack_max;
        table->ext[slot].rlim_as_cur = table->ext[parent.slot].rlim_as_cur;
        table->ext[slot].rlim_as_max = table->ext[parent.slot].rlim_as_max;
        table->ext[slot].rlim_fsize_cur = table->ext[parent.slot].rlim_fsize_cur;
        table->ext[slot].rlim_fsize_max = table->ext[parent.slot].rlim_fsize_max;
        table->ext[slot].rlim_data_cur = table->ext[parent.slot].rlim_data_cur;
        table->ext[slot].rlim_data_max = table->ext[parent.slot].rlim_data_max;
        table->ext[slot].rlim_cpu_cur = table->ext[parent.slot].rlim_cpu_cur;
        table->ext[slot].rlim_cpu_max = table->ext[parent.slot].rlim_cpu_max;
        table->ext[slot].rlim_cpu_warn_count = 0;
        table->sandbox[slot] = table->sandbox[parent.slot];
        if ((table->sandbox[slot].flags & MICROS_SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE) != 0U) {
            table->sandbox[slot].flags |= MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE;
            table->sandbox[slot].promises = table->sandbox[slot].exec_promises;
        }
    }
    record->pid = new_pid;
    record->parent = parent;
    record->init_candidate = init_candidate;
    pm_common_copy_bytes(&record->command, command, sizeof(record->command));
    record->spawn.parent_reply_token = parent_reply_token;
    record->spawn_stage = MICROS_PM_SPAWN_PM_RECORD_RESERVED;

    if (init_candidate || pm_common_handle_is_none(parent)) {
        pm_container_init_root_process(table, slot, new_pid);
    } else {
        pm_container_inherit_child(table, slot, parent.slot, new_pid);
    }
    table->last_pid = new_pid;
    if (new_pid == UINT64_MAX) {
        table->pid_exhausted = true;
    }
    new_handle = pm_common_record_handle(slot, record);
    table->spawning = new_handle;
    table->allocation_origin = (slot + 1) % MICROS_PM_PROCESS_CAPACITY;
    *child = new_handle;
    *pid = new_pid;
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_begin_init(
    struct micros_pm_table *table,
    struct micros_pm_process_handle *child,
    uint64_t *pid
)
{
    static const struct micros_pm_command_name command = {
        .length = 4,
        .bytes = {'t', 'e', 's', 't'},
    };

    return micros_pm_begin_init_named(table, &command, child, pid);
}

enum micros_pm_model_error micros_pm_begin_init_named(
    struct micros_pm_table *table,
    const struct micros_pm_command_name *command,
    struct micros_pm_process_handle *child,
    uint64_t *pid
)
{
    struct micros_pm_process_handle parent;
    enum micros_pm_model_error error;

    if (
        table == NULL
        || !micros_pm_command_name_validate(command)
        || child == NULL
        || pid == NULL
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = micros_pm_table_validate_metadata(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    if (
        !table->runtime_enabled
        || table->init_attempted
        || !pm_common_handle_is_none(table->spawning)
        || !pm_common_handle_is_none(table->reaper)
        || table->last_pid != 0
    ) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }

    pm_common_zero_bytes(&parent, sizeof(parent));
    error = allocate_record(table, parent, true, 0, command, child, pid);
    if (error == MICROS_PM_MODEL_OK) {
        table->init_attempted = true;
    }
    return error;
}

enum micros_pm_model_error micros_pm_begin_spawn(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t reply_token,
    struct micros_pm_process_handle *child,
    uint64_t *pid
)
{
    static const struct micros_pm_command_name command = {
        .length = 4,
        .bytes = {'t', 'e', 's', 't'},
    };

    return micros_pm_begin_spawn_named(
        table,
        parent,
        reply_token,
        &command,
        child,
        pid
    );
}

enum micros_pm_model_error micros_pm_begin_spawn_named(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t reply_token,
    const struct micros_pm_command_name *command,
    struct micros_pm_process_handle *child,
    uint64_t *pid
)
{
    const struct micros_pm_process_record *parent_record;
    enum micros_pm_model_error error;

    if (
        table == NULL
        || reply_token == 0
        || !micros_pm_command_name_validate(command)
        || child == NULL
        || pid == NULL
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = micros_pm_table_validate_metadata(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    if (
        !table->runtime_enabled
        || pm_common_handle_is_none(table->reaper)
        || !pm_common_handle_is_none(table->spawning)
    ) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }
    error = pm_validation_resolve_record(table, parent, &parent_record);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    if (parent_record->state != MICROS_PM_PROCESS_RUNNING) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }
    if (!pm_container_can_fork(table, parent.slot)) {
        return MICROS_PM_MODEL_ERROR_CAPACITY;
    }
    return allocate_record(
        table,
        parent,
        false,
        reply_token,
        command,
        child,
        pid
    );
}

enum micros_pm_model_error micros_pm_spawn_reserve_kernel(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t transaction
)
{
    struct micros_pm_process_record *record;
    enum micros_pm_model_error error;

    if (table == NULL || transaction == 0) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = pm_table_is_initialized(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = resolve_forward_spawning_record(
        table,
        child,
        MICROS_PM_SPAWN_PM_RECORD_RESERVED,
        &record
    );
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }

    record->spawn.kernel_transaction = transaction;
    record->spawn_stage = MICROS_PM_SPAWN_KERNEL_PROCESS_RESERVED;
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_spawn_prepare_image(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t image_token
)
{
    struct micros_pm_process_record *record;
    enum micros_pm_model_error error;

    if (table == NULL || image_token == 0) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = pm_table_is_initialized(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = resolve_forward_spawning_record(
        table,
        child,
        MICROS_PM_SPAWN_KERNEL_PROCESS_RESERVED,
        &record
    );
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }

    record->spawn.vfs_image_token = image_token;
    record->spawn_stage = MICROS_PM_SPAWN_VFS_IMAGE_PREPARED;
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_spawn_freeze_mappings(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t load_token,
    uint64_t mapping_generation
)
{
    struct micros_pm_process_record *record;
    enum micros_pm_model_error error;

    if (
        table == NULL
        || load_token == 0
        || mapping_generation == 0
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = pm_table_is_initialized(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = resolve_forward_spawning_record(
        table,
        child,
        MICROS_PM_SPAWN_VFS_IMAGE_PREPARED,
        &record
    );
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }

    record->spawn.vm_load_token = load_token;
    record->spawn.mapping_generation = mapping_generation;
    record->spawn_stage = MICROS_PM_SPAWN_VM_MAPPINGS_FROZEN;
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_spawn_prepare_descriptors(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t descriptor_token
)
{
    struct micros_pm_process_record *record;
    enum micros_pm_model_error error;

    if (table == NULL || descriptor_token == 0) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = pm_table_is_initialized(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = resolve_forward_spawning_record(
        table,
        child,
        MICROS_PM_SPAWN_VM_MAPPINGS_FROZEN,
        &record
    );
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }

    record->spawn.vfs_descriptor_token = descriptor_token;
    record->spawn_stage
        = MICROS_PM_SPAWN_VFS_DESCRIPTORS_PREPARED;
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_spawn_prepare_execution(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t prepared_token,
    micros_endpoint_t endpoint
)
{
    struct micros_pm_process_record *record;
    enum micros_pm_model_error error;

    if (
        table == NULL
        || prepared_token == 0
        || !pm_common_endpoint_is_concrete(endpoint)
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = pm_table_is_initialized(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = resolve_forward_spawning_record(
        table,
        child,
        MICROS_PM_SPAWN_VFS_DESCRIPTORS_PREPARED,
        &record
    );
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = pm_validation_check_endpoint(table, endpoint, child.slot);
    if (error != MICROS_PM_MODEL_OK) {
        return error == MICROS_PM_MODEL_ERROR_STATE ? MICROS_PM_MODEL_ERROR_ARGUMENT : error;
    }

    record->spawn.kernel_prepared_token = prepared_token;
    record->spawn.prepared_endpoint = endpoint;
    record->spawn_stage
        = MICROS_PM_SPAWN_KERNEL_EXECUTION_PREPARED;
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_spawn_commit_hidden(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    uint64_t commit_token
)
{
    struct micros_pm_process_record *record;
    enum micros_pm_model_error error;

    if (table == NULL || commit_token == 0) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = pm_table_is_initialized(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = resolve_forward_spawning_record(
        table,
        child,
        MICROS_PM_SPAWN_KERNEL_EXECUTION_PREPARED,
        &record
    );
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }

    record->spawn.pm_vfs_commit_token = commit_token;
    record->spawn_stage = MICROS_PM_SPAWN_PM_VFS_COMMITTED;
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error pm_spawn_prepare_activation(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    micros_endpoint_t endpoint,
    struct pm_spawn_activation_plan *plan
)
{
    struct micros_pm_process_record *record;
    struct pm_spawn_activation_plan candidate;
    enum micros_pm_model_error error;

    if (
        table == NULL
        || plan == NULL
        || !pm_common_endpoint_is_concrete(endpoint)
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = pm_table_is_initialized(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = resolve_forward_spawning_record(
        table,
        child,
        MICROS_PM_SPAWN_PM_VFS_COMMITTED,
        &record
    );
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    if (record->spawn.prepared_endpoint != endpoint) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = pm_validation_check_endpoint(table, endpoint, child.slot);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }

    pm_common_zero_bytes(&candidate, sizeof(candidate));
    candidate.table = table;
    candidate.record = record;
    candidate.child = child;
    candidate.endpoint = endpoint;
    candidate.init_candidate = record->init_candidate;
    candidate.parent_reply_token = record->spawn.parent_reply_token;
    candidate.load_token = record->spawn.vm_load_token;
    candidate.mapping_generation = record->spawn.mapping_generation;
    pm_common_copy_bytes(plan, &candidate, sizeof(*plan));
    return MICROS_PM_MODEL_OK;
}

void pm_spawn_commit_activation(
    const struct pm_spawn_activation_plan *plan,
    uint64_t *reply_token
)
{
    struct micros_pm_process_record *record = plan->record;

    record->state = MICROS_PM_PROCESS_RUNNING;
    record->init_candidate = false;
    record->endpoint = plan->endpoint;
    record->load_token = plan->load_token;
    record->mapping_generation = plan->mapping_generation;
    record->spawn_stage = MICROS_PM_SPAWN_NONE;
    pm_common_zero_bytes(&record->spawn, sizeof(record->spawn));
    record->spawn.prepared_endpoint = MICROS_ENDPOINT_NONE;
    plan->table->endpoint_owners[plan->endpoint & MICROS_PM_ENDPOINT_SLOT_MASK] = plan->child.slot + 1;
    pm_common_zero_bytes(&plan->table->spawning, sizeof(plan->table->spawning));
    if (plan->init_candidate) {
        record->reaper = true;
        record->pgid = 1;
        record->sid = 1;
        record->has_ctty = true;
        record->has_execd = false;
        plan->table->reaper = plan->child;
        plan->table->ctty_sid = 1;
        plan->table->ctty_fg_pgid = 1;
    } else {
        const struct micros_pm_process_record *parent =
            &plan->table->records[record->parent.slot];

        record->pgid = parent->pgid;
        record->sid = parent->sid;
        record->has_ctty = parent->has_ctty;
        record->has_execd = false;
        record->ruid = parent->ruid;
        record->euid = parent->euid;
        record->suid = parent->euid;
        record->rgid = parent->rgid;
        record->egid = parent->egid;
        record->sgid = parent->egid;
        record->ngroups = parent->ngroups;
        record->nice_value = parent->nice_value;
        for (size_t g = 0; g < MICROS_CRED_GROUPS_MAX; ++g) {
            record->groups[g] = parent->groups[g];
        }
    }
    *reply_token = plan->parent_reply_token;
}

enum micros_pm_model_error micros_pm_spawn_activate(
    struct micros_pm_table *table,
    struct micros_pm_process_handle child,
    micros_endpoint_t endpoint,
    uint64_t *reply_token
)
{
    struct pm_spawn_activation_plan plan;
    enum micros_pm_model_error error;

    if (reply_token == NULL) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = pm_spawn_prepare_activation(table, child, endpoint, &plan);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    pm_spawn_commit_activation(&plan, reply_token);
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_exec_complete(
    struct micros_pm_table *table,
    struct micros_pm_process_handle process,
    uint64_t final_load_token,
    uint64_t mapping_generation,
    const struct micros_pm_command_name *command
)
{
    const struct micros_pm_process_record *resolved;
    struct micros_pm_process_record *record;
    enum micros_pm_model_error error;

    if (
        table == NULL
        || final_load_token == 0
        || mapping_generation == 0
        || command == NULL
        || !micros_pm_command_name_validate(command)
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = micros_pm_table_validate_metadata(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = pm_validation_resolve_record(table, process, &resolved);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    record = &table->records[process.slot];
    if (
        record->state != MICROS_PM_PROCESS_RUNNING
        || !pm_common_handle_is_none(table->spawning)
    ) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }
    record->load_token = final_load_token;
    record->mapping_generation = mapping_generation;
    pm_common_copy_bytes(&record->command, command, sizeof(record->command));
    record->has_execd = true;
    record->suid = record->euid;
    record->sgid = record->egid;
    pm_signal_reset_on_exec(table, process.slot);
    pm_timer_clear_process(table, process.slot, false);
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_fork_complete(
    struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    const struct micros_pm_command_name *command,
    uint64_t child_pid,
    micros_endpoint_t child_endpoint,
    uint64_t load_token,
    uint64_t mapping_generation,
    struct micros_pm_process_handle *child
)
{
    const struct micros_pm_process_record *parent_record;
    struct micros_pm_process_record *record;
    uint16_t slot;
    enum micros_pm_model_error error;

    if (
        table == NULL
        || command == NULL
        || !micros_pm_command_name_validate(command)
        || child_pid == 0
        || !pm_common_endpoint_is_concrete(child_endpoint)
        || load_token == 0
        || mapping_generation == 0
        || child == NULL
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = micros_pm_table_validate_metadata(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    if (
        !table->runtime_enabled
        || !pm_common_handle_is_none(table->spawning)
        || table->pid_exhausted
        || table->last_pid == UINT64_MAX
        || child_pid != table->last_pid + 1
    ) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }
    error = pm_validation_resolve_record(table, parent, &parent_record);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    if (parent_record->state != MICROS_PM_PROCESS_RUNNING) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }
    if (!pm_signal_can_fork(table, parent.slot) || !pm_container_can_fork(table, parent.slot)) {
        return MICROS_PM_MODEL_ERROR_CAPACITY;
    }
    error = find_free_slot(table, &slot);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    error = pm_validation_check_endpoint(table, child_endpoint, slot);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }

    record = &table->records[slot];
    ++record->generation;
    pm_common_clear_record(record, MICROS_PM_PROCESS_RUNNING);
    pm_common_zero_bytes(&table->ext[slot], sizeof(table->ext[slot]));
    table->sandbox[slot] = table->sandbox[parent.slot];
    table->ext[slot].rlim_core_cur = table->ext[parent.slot].rlim_core_cur;
    table->ext[slot].rlim_core_max = table->ext[parent.slot].rlim_core_max;
    table->ext[slot].rlim_nofile_cur = table->ext[parent.slot].rlim_nofile_cur;
    table->ext[slot].rlim_nofile_max = table->ext[parent.slot].rlim_nofile_max;
    table->ext[slot].rlim_stack_cur = table->ext[parent.slot].rlim_stack_cur;
    table->ext[slot].rlim_stack_max = table->ext[parent.slot].rlim_stack_max;
    table->ext[slot].rlim_as_cur = table->ext[parent.slot].rlim_as_cur;
    table->ext[slot].rlim_as_max = table->ext[parent.slot].rlim_as_max;
    table->ext[slot].rlim_fsize_cur = table->ext[parent.slot].rlim_fsize_cur;
    table->ext[slot].rlim_fsize_max = table->ext[parent.slot].rlim_fsize_max;
    table->ext[slot].rlim_data_cur = table->ext[parent.slot].rlim_data_cur;
    table->ext[slot].rlim_data_max = table->ext[parent.slot].rlim_data_max;
    table->ext[slot].rlim_cpu_cur = table->ext[parent.slot].rlim_cpu_cur;
    table->ext[slot].rlim_cpu_max = table->ext[parent.slot].rlim_cpu_max;
    table->ext[slot].rlim_cpu_warn_count = 0;
    record->pid = child_pid;
    record->parent = parent;
    record->endpoint = child_endpoint;
    record->load_token = load_token;
    record->mapping_generation = mapping_generation;
    pm_common_copy_bytes(&record->command, command, sizeof(record->command));
    record->pgid = parent_record->pgid;
    record->sid = parent_record->sid;
    record->has_ctty = parent_record->has_ctty;
    record->has_execd = false;
    record->ruid = parent_record->ruid;
    record->euid = parent_record->euid;
    record->suid = parent_record->suid;
    record->rgid = parent_record->rgid;
    record->egid = parent_record->egid;
    record->sgid = parent_record->sgid;
    record->ngroups = parent_record->ngroups;
    record->nice_value = parent_record->nice_value;
    pm_container_inherit_child(table, slot, parent.slot, child_pid);
    for (size_t g = 0; g < MICROS_CRED_GROUPS_MAX; ++g) {
        record->groups[g] = parent_record->groups[g];
    }
    pm_signal_inherit_on_fork(table, parent.slot, slot);
    table->endpoint_owners[child_endpoint & MICROS_PM_ENDPOINT_SLOT_MASK] = slot + 1;
    table->last_pid = child_pid;
    if (child_pid == UINT64_MAX) {
        table->pid_exhausted = true;
    }
    table->allocation_origin = (slot + 1) % MICROS_PM_PROCESS_CAPACITY;
    *child = pm_common_record_handle(slot, record);
    return MICROS_PM_MODEL_OK;
}

#include "servers/pm/pm_internal.h"

#include <stddef.h>

_Static_assert(sizeof(struct micros_pm_process_record) == 376, "PM record storage contract");
_Static_assert(sizeof(struct micros_pm_table) == 52480, "PM table storage contract");

enum micros_pm_model_error micros_pm_table_initialize(
    struct micros_pm_table *table
)
{
    size_t index;

    if (table == NULL) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }

    pm_common_zero_bytes(table, sizeof(*table));
    table->initialization_magic = MICROS_PM_INITIALIZATION_MAGIC;
    for (index = 0; index < MICROS_PM_PROCESS_CAPACITY; ++index) {
        table->records[index].endpoint = MICROS_ENDPOINT_NONE;
        table->records[index].spawn.prepared_endpoint
            = MICROS_ENDPOINT_NONE;
    }
    pm_container_table_init(table);
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_enable_runtime(
    struct micros_pm_table *table,
    const struct micros_ipc_message *message
)
{
    enum micros_pm_model_error error;

    if (table == NULL || message == NULL) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = micros_pm_table_validate(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    if (table->runtime_enabled) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }
    if (
        message->source != MICROS_ENDPOINT_NONE
        || message->type != MICROS_IPC_TYPE_KERNEL_NOTIFICATION
        || message->reply_token != 0
        || pm_common_read_u64_le(&message->payload[0])
            != MICROS_KERNEL_EVENT_BOOTSTRAP_SEALED
        || !pm_common_bytes_are_zero(&message->payload[8], 40)
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }

    table->runtime_enabled = true;
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_process_resolve(
    const struct micros_pm_table *table,
    struct micros_pm_process_handle handle,
    const struct micros_pm_process_record **record
)
{
    enum micros_pm_model_error error;

    if (table == NULL || record == NULL) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = micros_pm_table_validate_metadata(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }
    return pm_validation_resolve_record(table, handle, record);
}

enum micros_pm_model_error micros_pm_find_running_by_endpoint(
    const struct micros_pm_table *table,
    micros_endpoint_t endpoint,
    struct micros_pm_process_handle *process,
    uint64_t *pid
)
{
    const struct micros_pm_process_record *record;
    struct micros_pm_process_handle found;
    uint16_t owner;
    enum micros_pm_model_error error;

    if (
        table == NULL
        || process == NULL
        || pid == NULL
        || !pm_common_endpoint_is_concrete(endpoint)
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    error = micros_pm_table_validate_metadata(table);
    if (error != MICROS_PM_MODEL_OK) {
        return error;
    }

    owner = table->endpoint_owners[endpoint & MICROS_PM_ENDPOINT_SLOT_MASK];
    if (owner == 0) {
        return MICROS_PM_MODEL_ERROR_STALE;
    }
    if (owner > MICROS_PM_PROCESS_CAPACITY) {
        return MICROS_PM_MODEL_ERROR_INVARIANT;
    }
    record = &table->records[owner - 1];
    found = pm_common_record_handle(owner - 1, record);
    if (pm_validation_resolve_record(table, found, &record) != MICROS_PM_MODEL_OK
        || !pm_common_endpoint_is_concrete(record->endpoint)
        || (record->endpoint & MICROS_PM_ENDPOINT_SLOT_MASK) != (endpoint & MICROS_PM_ENDPOINT_SLOT_MASK)
        || (record->state != MICROS_PM_PROCESS_RUNNING
            && (record->state != MICROS_PM_PROCESS_EXITING || record->exit_stage != MICROS_PM_EXIT_STAGE_STOPPED))) {
        return MICROS_PM_MODEL_ERROR_INVARIANT;
    }
    if (record->endpoint != endpoint || record->state != MICROS_PM_PROCESS_RUNNING) {
        return MICROS_PM_MODEL_ERROR_STALE;
    }
    *process = found;
    *pid = record->pid;
    return MICROS_PM_MODEL_OK;
}

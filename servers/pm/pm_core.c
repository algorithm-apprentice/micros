#include "servers/pm/pm_internal.h"
#include "lib/runtime/memory.h"

#include <stddef.h>

_Static_assert(sizeof(struct micros_pm_process_record) == 376, "PM record storage contract");
_Static_assert(sizeof(struct micros_pm_table) == 52480, "PM table storage contract");

/* ---- Shared byte, identity, record-resolution, and child-query primitives ---- */

void pm_common_zero_bytes(void *value, size_t size)
{
    (void)micros_runtime_memset(value, 0, size);
}

void pm_common_copy_bytes(void *destination, const void *source, size_t size)
{
    if (destination != source) {
        (void)micros_runtime_memcpy(destination, source, size);
    }
}

bool pm_common_bytes_are_zero(const uint8_t *bytes, size_t size)
{
    while (size >= 8U) {
        if ((bytes[0] | bytes[1] | bytes[2] | bytes[3]
             | bytes[4] | bytes[5] | bytes[6] | bytes[7]) != 0U) {
            return false;
        }
        bytes += 8U;
        size -= 8U;
    }
    while (size != 0U) {
        if (*bytes++ != 0U) {
            return false;
        }
        --size;
    }
    return true;
}

uint64_t pm_common_read_u64_le(const uint8_t *bytes)
{
    uint64_t value = 0;
    size_t index;

    for (index = 0; index < 8; ++index) {
        value |= (uint64_t)bytes[index] << (index * 8);
    }
    return value;
}

void pm_common_write_u64_le(uint8_t *bytes, uint64_t value)
{
    size_t index;

    for (index = 0; index < 8; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

bool pm_common_handle_is_none(struct micros_pm_process_handle handle)
{
    return (
        handle.slot == 0
        && handle.reserved == 0
        && handle.generation == 0
    );
}

bool pm_common_handles_equal(
    struct micros_pm_process_handle left,
    struct micros_pm_process_handle right
)
{
    return (
        left.slot == right.slot
        && left.reserved == right.reserved
        && left.generation == right.generation
    );
}

bool pm_common_endpoint_is_concrete(micros_endpoint_t endpoint)
{
    uint32_t slot_mask = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;
    uint32_t slot = endpoint & slot_mask;
    uint32_t generation = endpoint >> MICROS_ENDPOINT_SLOT_BITS;

    return (
        endpoint != MICROS_ENDPOINT_NONE
        && endpoint != MICROS_ENDPOINT_ANY
        && slot < MICROS_PROCESS_CAPACITY
        && generation != 0
        && generation <= MICROS_ENDPOINT_GENERATION_MAX
    );
}

void pm_common_clear_record(
    struct micros_pm_process_record *record,
    enum micros_pm_process_state state
)
{
    uint32_t generation = record->generation;

    pm_common_zero_bytes(record, sizeof(*record));
    record->state = state;
    record->generation = generation;
    record->endpoint = MICROS_ENDPOINT_NONE;
    record->spawn.prepared_endpoint = MICROS_ENDPOINT_NONE;
}

struct micros_pm_process_handle pm_common_record_handle(
    uint16_t slot,
    const struct micros_pm_process_record *record
)
{
    struct micros_pm_process_handle handle;

    pm_common_zero_bytes(&handle, sizeof(handle));
    handle.slot = slot;
    handle.generation = record->generation;
    return handle;
}

enum micros_pm_model_error pm_common_resolve_record(
    const struct micros_pm_table *table,
    struct micros_pm_process_handle handle,
    const struct micros_pm_process_record **record
)
{
    const struct micros_pm_process_record *candidate;

    if (
        table == NULL
        || record == NULL
        || handle.reserved != 0
        || handle.generation == 0
        || handle.slot >= MICROS_PM_PROCESS_CAPACITY
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }

    candidate = &table->records[handle.slot];
    if (
        candidate->state == MICROS_PM_PROCESS_FREE
        || candidate->state == MICROS_PM_PROCESS_QUARANTINED
        || candidate->generation != handle.generation
    ) {
        return MICROS_PM_MODEL_ERROR_STALE;
    }

    *record = candidate;
    return MICROS_PM_MODEL_OK;
}

void pm_common_release_record(struct micros_pm_process_record *record)
{
    if (record->generation == UINT32_MAX) {
        pm_common_clear_record(record, MICROS_PM_PROCESS_QUARANTINED);
    } else {
        pm_common_clear_record(record, MICROS_PM_PROCESS_FREE);
    }
}

void pm_common_clear_wait(struct micros_pm_wait_state *wait)
{
    pm_common_zero_bytes(wait, sizeof(*wait));
}

static uint64_t pm_sat_add_u64(uint64_t a, uint64_t b)
{
    return UINT64_MAX - a < b ? UINT64_MAX : a + b;
}

void pm_common_rusage_add(
    struct micros_pm_rusage_counts *dst,
    const struct micros_pm_rusage_counts *src
)
{
    dst->utime_ns = pm_sat_add_u64(dst->utime_ns, src->utime_ns);
    dst->stime_ns = pm_sat_add_u64(dst->stime_ns, src->stime_ns);
    if (src->maxrss_kib > dst->maxrss_kib) {
        dst->maxrss_kib = src->maxrss_kib;
    }
    dst->minflt = pm_sat_add_u64(dst->minflt, src->minflt);
    dst->majflt = pm_sat_add_u64(dst->majflt, src->majflt);
    dst->nvcsw = pm_sat_add_u64(dst->nvcsw, src->nvcsw);
    dst->nivcsw = pm_sat_add_u64(dst->nivcsw, src->nivcsw);
}

bool pm_common_wait_matches_child(
    const struct micros_pm_wait_state *wait,
    const struct micros_pm_process_record *child
)
{
    if ((wait->flags & MICROS_PM_WAIT_PGID) != 0) {
        return wait->selector != 0 && wait->selector == child->pgid;
    }
    return wait->selector == 0 || wait->selector == child->pid;
}

bool pm_common_record_is_child_of(
    const struct micros_pm_process_record *record,
    struct micros_pm_process_handle parent
)
{
    return (
        record->state != MICROS_PM_PROCESS_FREE
        && record->state != MICROS_PM_PROCESS_QUARANTINED
        && pm_common_handles_equal(record->parent, parent)
    );
}

bool pm_common_has_matching_child(
    const struct micros_pm_table *table,
    struct micros_pm_process_handle parent,
    uint64_t selector,
    uint32_t flags
)
{
    struct micros_pm_wait_state probe = {
        .flags = flags,
        .selector = selector,
    };
    size_t index;

    for (index = 0; index < MICROS_PM_PROCESS_CAPACITY; ++index) {
        const struct micros_pm_process_record *record = &table->records[index];

        if (
            (pm_common_record_is_child_of(record, parent)
             || (record->state == MICROS_PM_PROCESS_RUNNING
                 && pm_common_handles_equal(table->ext[index].tracer, parent)))
            && pm_common_wait_matches_child(&probe, record)
        ) {
            return true;
        }
    }
    return false;
}

/* ---- Table initialization, runtime gate, and public record lookup ---- */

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
        table->records[index].spawn.prepared_endpoint = MICROS_ENDPOINT_NONE;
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

bool pm_common_find_running_by_endpoint_fast(
    const struct micros_pm_table *table,
    micros_endpoint_t endpoint,
    struct micros_pm_process_handle *process,
    uint64_t *pid
)
{
    uint16_t owner;
    const struct micros_pm_process_record *record;

    if (!pm_common_endpoint_is_concrete(endpoint)) {
        return false;
    }
    owner = table->endpoint_owners[endpoint & MICROS_PM_ENDPOINT_SLOT_MASK];
    if (owner == 0U || owner > MICROS_PM_PROCESS_CAPACITY) {
        return false;
    }
    record = &table->records[owner - 1U];
    if (record->state != MICROS_PM_PROCESS_RUNNING || record->endpoint != endpoint) {
        return false;
    }
    *process = pm_common_record_handle((uint16_t)(owner - 1U), record);
    if (pid != NULL) {
        *pid = record->pid;
    }
    return true;
}

enum micros_pm_model_error pm_core_find_running_by_endpoint_prevalidated(
    const struct micros_pm_table *table,
    micros_endpoint_t endpoint,
    struct micros_pm_process_handle *process,
    uint64_t *pid
)
{
    const struct micros_pm_process_record *record;
    struct micros_pm_process_handle found;
    uint16_t owner;

    if (
        table == NULL
        || process == NULL
        || pid == NULL
        || !pm_common_endpoint_is_concrete(endpoint)
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    owner = table->endpoint_owners[endpoint & MICROS_PM_ENDPOINT_SLOT_MASK];
    if (owner == 0) {
        return MICROS_PM_MODEL_ERROR_STALE;
    }
    if (owner > MICROS_PM_PROCESS_CAPACITY) {
        return MICROS_PM_MODEL_ERROR_INVARIANT;
    }
    record = &table->records[owner - 1];
    found = pm_common_record_handle((uint16_t)(owner - 1), record);
    if (pm_validation_resolve_record(table, found, &record) != MICROS_PM_MODEL_OK
        || !pm_common_endpoint_is_concrete(record->endpoint)
        || (record->endpoint & MICROS_PM_ENDPOINT_SLOT_MASK)
            != (endpoint & MICROS_PM_ENDPOINT_SLOT_MASK)
        || (record->state != MICROS_PM_PROCESS_RUNNING
            && (record->state != MICROS_PM_PROCESS_EXITING
                || record->exit_stage != MICROS_PM_EXIT_STAGE_STOPPED))) {
        return MICROS_PM_MODEL_ERROR_INVARIANT;
    }
    if (record->endpoint != endpoint || record->state != MICROS_PM_PROCESS_RUNNING) {
        return MICROS_PM_MODEL_ERROR_STALE;
    }
    *process = found;
    *pid = record->pid;
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_find_running_by_endpoint(
    const struct micros_pm_table *table,
    micros_endpoint_t endpoint,
    struct micros_pm_process_handle *process,
    uint64_t *pid
)
{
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
    return pm_core_find_running_by_endpoint_prevalidated(table, endpoint, process, pid);
}

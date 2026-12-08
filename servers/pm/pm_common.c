#include "servers/pm/pm_internal.h"
#include "lib/runtime/memory.h"

void pm_common_zero_bytes(void *value, size_t size)
{
    (void)micros_runtime_memset(value, 0, size);
}

bool pm_common_bytes_are_zero(const uint8_t *bytes, size_t size)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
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
    uint32_t slot_mask =
        (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;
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
        const struct micros_pm_process_record *record
            = &table->records[index];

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

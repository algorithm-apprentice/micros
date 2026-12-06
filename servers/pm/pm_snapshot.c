#include "servers/pm/pm_core.h"
#include "servers/pm/pm_internal.h"

#include "lib/spawn/spawn_request.h"
#include "micros/bounded_sort.h"

struct pm_snapshot_entry {
    uint16_t slot;
    uint16_t reserved0;
    uint32_t reserved1;
    uint64_t parent_pid;
};

bool micros_pm_command_name_validate(
    const struct micros_pm_command_name *command
)
{
    size_t index;

    if (
        command == NULL
        || command->length == 0
        || command->length > MICROS_PM_PROCESS_COMMAND_CAPACITY
    ) {
        return false;
    }
    for (index = 0; index < command->length; ++index) {
        if (
            command->bytes[index] < UINT8_C(0x21)
            || command->bytes[index] > UINT8_C(0x7e)
        ) {
            return false;
        }
    }
    return pm_common_bytes_are_zero(
        &command->bytes[command->length],
        sizeof(command->bytes) - command->length
    );
}

enum micros_pm_model_error micros_pm_command_name_build(
    const uint8_t *request_bytes,
    size_t request_size,
    struct micros_pm_command_name *command
)
{
    struct micros_spawn_request request;
    struct micros_pm_command_name candidate;
    const uint8_t *path;
    size_t end;
    size_t start;
    size_t length;
    size_t index;

    if (
        request_bytes == NULL
        || command == NULL
        || micros_spawn_request_decode(
            request_bytes,
            request_size,
            &request
        ) != MICROS_SPAWN_REQUEST_OK
    ) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    path = &request_bytes[request.path.offset];
    end = request.path.size - 1;
    while (end != 0 && path[end - 1] == '/') {
        --end;
    }
    if (end == 0) {
        start = 0;
        end = 1;
    } else {
        start = end;
        while (start != 0 && path[start - 1] != '/') {
            --start;
        }
    }
    length = end - start;
    if (length > MICROS_PM_PROCESS_COMMAND_CAPACITY) {
        length = MICROS_PM_PROCESS_COMMAND_CAPACITY;
    }
    pm_common_zero_bytes(&candidate, sizeof(candidate));
    candidate.length = (uint32_t)length;
    for (index = 0; index < length; ++index) {
        uint8_t byte = path[start + index];

        candidate.bytes[index] = (
            byte >= UINT8_C(0x21)
            && byte <= UINT8_C(0x7e)
        ) ? byte : (uint8_t)'?';
    }
    if (!micros_pm_command_name_validate(&candidate)) {
        return MICROS_PM_MODEL_ERROR_INVARIANT;
    }
    *command = candidate;
    return MICROS_PM_MODEL_OK;
}

static bool pm_snapshot_parent_pid(
    const struct micros_pm_table *table,
    uint16_t slot,
    const struct micros_pm_process_record *record,
    uint64_t *parent_pid
)
{
    struct micros_pm_process_handle handle =
        pm_common_record_handle(slot, record);
    const struct micros_pm_process_record *parent;

    if (pm_common_handle_is_none(record->parent)) {
        *parent_pid = 0;
        return record->reaper && record->pid == 1;
    }
    if (
        pm_common_handles_equal(record->parent, handle)
        || pm_common_resolve_record(
            table,
            record->parent,
            &parent
        ) != MICROS_PM_MODEL_OK
        || parent->state != MICROS_PM_PROCESS_RUNNING
    ) {
        return false;
    }
    *parent_pid = parent->pid;
    return true;
}

static int pm_snapshot_compare_entries(
    const void *left,
    const void *right,
    void *context
)
{
    const struct micros_pm_table *table = context;
    const struct pm_snapshot_entry *a = left;
    const struct pm_snapshot_entry *b = right;
    uint64_t pid_a = table->records[a->slot].pid;
    uint64_t pid_b = table->records[b->slot].pid;

    if (pid_a < pid_b) {
        return -1;
    }
    if (pid_a > pid_b) {
        return 1;
    }
    return a->slot < b->slot ? -1 : (a->slot > b->slot ? 1 : 0);
}

static void pm_snapshot_write_u32(
    uint8_t *bytes,
    uint32_t value
)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void pm_snapshot_write_record(
    uint8_t *bytes,
    const struct micros_pm_process_record *record,
    uint64_t parent_pid
)
{
    size_t index;

    pm_snapshot_write_u32(
        &bytes[0],
        MICROS_PM_PROCESS_RECORD_VERSION
    );
    pm_snapshot_write_u32(
        &bytes[4],
        MICROS_PM_PROCESS_RECORD_SIZE
    );
    pm_snapshot_write_u32(
        &bytes[8],
        record->state == MICROS_PM_PROCESS_RUNNING
            ? ((record->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0
                ? MICROS_PM_PROCESS_PUBLIC_STOPPED
                : MICROS_PM_PROCESS_PUBLIC_RUNNING)
            : MICROS_PM_PROCESS_PUBLIC_ZOMBIE
    );
    pm_snapshot_write_u32(
        &bytes[12],
        record->reaper ? MICROS_PM_PROCESS_FLAG_REAPER : 0
    );
    pm_common_write_u64_le(&bytes[16], record->pid);
    pm_common_write_u64_le(&bytes[24], parent_pid);
    pm_snapshot_write_u32(&bytes[32], record->command.length);
    for (index = 0; index < record->command.length; ++index) {
        bytes[40 + index] = record->command.bytes[index];
    }
}

enum micros_pm_model_error micros_pm_process_snapshot_build(
    const struct micros_pm_table *table,
    uint8_t page[MICROS_PM_PROCESS_LIST_BUFFER_SIZE],
    uint32_t *record_count
)
{
    struct pm_snapshot_entry entries[MICROS_PM_PROCESS_RECORD_CAPACITY];
    uint32_t count = 0;
    bool busy = false;
    size_t index;

    if (table == NULL || page == NULL || record_count == NULL) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    if (micros_pm_table_validate_metadata(table) != MICROS_PM_MODEL_OK) {
        return MICROS_PM_MODEL_ERROR_INVARIANT;
    }
    for (index = 0; index < MICROS_PM_PROCESS_CAPACITY; ++index) {
        const struct micros_pm_process_record *record =
            &table->records[index];

        if (!pm_validation_record_is_valid(table, (uint16_t)index, record)) {
            return MICROS_PM_MODEL_ERROR_INVARIANT;
        }
        if (
            record->state == MICROS_PM_PROCESS_SPAWNING
            || record->state == MICROS_PM_PROCESS_EXITING
        ) {
            busy = true;
            continue;
        }
        if (
            record->state != MICROS_PM_PROCESS_RUNNING
            && record->state != MICROS_PM_PROCESS_ZOMBIE
        ) {
            continue;
        }
        if (
            count == MICROS_PM_PROCESS_RECORD_CAPACITY
            || !micros_pm_command_name_validate(&record->command)
            || !pm_snapshot_parent_pid(
                table,
                (uint16_t)index,
                record,
                &entries[count].parent_pid
            )
        ) {
            return MICROS_PM_MODEL_ERROR_INVARIANT;
        }
        entries[count].slot = (uint16_t)index;
        entries[count].reserved0 = 0;
        entries[count].reserved1 = 0;
        ++count;
    }
    if (busy) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }
    if (
        micros_bounded_sort(
            entries,
            count,
            sizeof(entries[0]),
            pm_snapshot_compare_entries,
            (void *)table
        ) != MICROS_BOUNDED_SORT_OK
    ) {
        return MICROS_PM_MODEL_ERROR_INVARIANT;
    }
    for (index = 1; index < count; ++index) {
        if (
            table->records[entries[index - 1].slot].pid
                >= table->records[entries[index].slot].pid
        ) {
            return MICROS_PM_MODEL_ERROR_INVARIANT;
        }
    }

    pm_common_zero_bytes(page, MICROS_PM_PROCESS_LIST_BUFFER_SIZE);
    for (index = 0; index < count; ++index) {
        pm_snapshot_write_record(
            &page[index * MICROS_PM_PROCESS_RECORD_SIZE],
            &table->records[entries[index].slot],
            entries[index].parent_pid
        );
    }
    *record_count = count;
    return MICROS_PM_MODEL_OK;
}

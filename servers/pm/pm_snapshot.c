#include "servers/pm/pm_core.h"
#include "servers/pm/pm_internal.h"

#include "lib/spawn/spawn_request.h"
#include "micros/bounded_sort.h"
#include "micros/endpoint.h"

struct pm_snapshot_entry {
    uint16_t slot;
    uint16_t reserved0;
    uint32_t reserved1;
    uint64_t parent_pid;
};

struct pm_snapshot_sort_ctx {
    const struct micros_pm_table *table;
    uint16_t viewer_slot;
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
    pm_common_copy_bytes(command, &candidate, sizeof(*command));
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
    const struct pm_snapshot_sort_ctx *ctx = context;
    const struct pm_snapshot_entry *a = left;
    const struct pm_snapshot_entry *b = right;
    uint64_t pid_a = pm_container_visible_pid(ctx->table, ctx->viewer_slot, a->slot);
    uint64_t pid_b = pm_container_visible_pid(ctx->table, ctx->viewer_slot, b->slot);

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
    const struct micros_pm_table *table,
    uint16_t slot,
    uint64_t visible_pid,
    uint64_t parent_pid
)
{
    const struct micros_pm_process_record *record = &table->records[slot];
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
        pm_container_is_ns_init(table, slot) ? MICROS_PM_PROCESS_FLAG_REAPER : 0
    );
    pm_common_write_u64_le(&bytes[16], visible_pid);
    pm_common_write_u64_le(&bytes[24], parent_pid);
    pm_snapshot_write_u32(&bytes[32], record->command.length);
    for (index = 0; index < record->command.length; ++index) {
        bytes[40 + index] = record->command.bytes[index];
    }
}

enum micros_pm_model_error micros_pm_process_snapshot_build_for_caller(
    const struct micros_pm_table *table,
    uint16_t viewer_slot,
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
        uint64_t vis_pid;
        uint64_t parent_pid = 0U;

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
        vis_pid = pm_container_visible_pid(table, viewer_slot, (uint16_t)index);
        if (vis_pid == 0U) {
            continue;
        }
        if (
            count == MICROS_PM_PROCESS_RECORD_CAPACITY
            || !micros_pm_command_name_validate(&record->command)
            || !pm_snapshot_parent_pid(
                table,
                (uint16_t)index,
                record,
                &parent_pid
            )
        ) {
            return MICROS_PM_MODEL_ERROR_INVARIANT;
        }
        if (viewer_slot < MICROS_PM_PROCESS_CAPACITY
            && table->container[viewer_slot].pid_ns != 0U) {
            parent_pid = pm_common_handle_is_none(record->parent)
                ? 0U
                : pm_container_visible_pid(table, viewer_slot, record->parent.slot);
        }
        entries[count].slot = (uint16_t)index;
        entries[count].reserved0 = 0;
        entries[count].reserved1 = 0;
        entries[count].parent_pid = parent_pid;
        ++count;
    }
    if (busy) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }
    {
        struct pm_snapshot_sort_ctx sctx = {table, viewer_slot};

        if (
            micros_bounded_sort(
                entries,
                count,
                sizeof(entries[0]),
                pm_snapshot_compare_entries,
                &sctx
            ) != MICROS_BOUNDED_SORT_OK
        ) {
            return MICROS_PM_MODEL_ERROR_INVARIANT;
        }
    }
    for (index = 1; index < count; ++index) {
        if (
            pm_container_visible_pid(table, viewer_slot, entries[index - 1].slot)
                >= pm_container_visible_pid(table, viewer_slot, entries[index].slot)
        ) {
            return MICROS_PM_MODEL_ERROR_INVARIANT;
        }
    }

    pm_common_zero_bytes(page, MICROS_PM_PROCESS_LIST_BUFFER_SIZE);
    for (index = 0; index < count; ++index) {
        pm_snapshot_write_record(
            &page[index * MICROS_PM_PROCESS_RECORD_SIZE],
            table,
            entries[index].slot,
            pm_container_visible_pid(table, viewer_slot, entries[index].slot),
            entries[index].parent_pid
        );
    }
    *record_count = count;
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_process_snapshot_build(
    const struct micros_pm_table *table,
    uint8_t page[MICROS_PM_PROCESS_LIST_BUFFER_SIZE],
    uint32_t *record_count
)
{
    return micros_pm_process_snapshot_build_for_caller(
        table, UINT16_MAX, page, record_count
    );
}

static void pm_write_system_record(
    uint8_t *bytes,
    uint32_t state,
    uint32_t flags,
    uint32_t pid,
    uint32_t ppid,
    uint32_t pgid,
    uint32_t uid,
    uint32_t endpoint,
    uint8_t priority,
    uint8_t thread_count,
    uint8_t profile,
    uint32_t cpu_ms,
    uint32_t rss_kib,
    const uint8_t *cmd,
    uint8_t cmd_len
)
{
    uint8_t len = cmd_len > MICROS_PM_SYSTEM_COMMAND_CAPACITY
        ? MICROS_PM_SYSTEM_COMMAND_CAPACITY : cmd_len;

    pm_snapshot_write_u32(&bytes[0], MICROS_PM_SYSTEM_RECORD_VERSION);
    pm_snapshot_write_u32(&bytes[4], MICROS_PM_SYSTEM_RECORD_SIZE);
    pm_snapshot_write_u32(&bytes[8], state);
    pm_snapshot_write_u32(&bytes[12], flags);
    pm_snapshot_write_u32(&bytes[16], pid);
    pm_snapshot_write_u32(&bytes[20], ppid);
    pm_snapshot_write_u32(&bytes[24], pgid);
    pm_snapshot_write_u32(&bytes[28], uid);
    pm_snapshot_write_u32(&bytes[32], endpoint);
    bytes[36] = priority;
    bytes[37] = thread_count;
    bytes[38] = profile;
    bytes[39] = len;
    pm_snapshot_write_u32(&bytes[40], cpu_ms);
    pm_snapshot_write_u32(&bytes[44], rss_kib);
    for (uint8_t i = 0; i < len; ++i) {
        bytes[48 + i] = cmd[i];
    }
}

enum micros_pm_model_error micros_pm_system_snapshot_build_for_caller(
    const struct micros_pm_table *table,
    uint16_t viewer_slot,
    const struct micros_kernel_system_snapshot *kernel_snapshot,
    uint8_t page[MICROS_PM_PROCESS_LIST_BUFFER_SIZE],
    uint32_t *record_count
)
{
    struct pm_snapshot_entry entries[MICROS_PM_PROCESS_RECORD_CAPACITY];
    int16_t slot_to_krec[MICROS_PROCESS_CAPACITY];
    const uint32_t slot_mask = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U;
    uint32_t pm_count = 0;
    uint32_t out_count = 0;
    bool busy = false;
    bool viewer_in_ns = (viewer_slot < MICROS_PM_PROCESS_CAPACITY
        && table != NULL
        && table->container[viewer_slot].pid_ns != 0U);

    if (table == NULL || kernel_snapshot == NULL || page == NULL || record_count == NULL) {
        return MICROS_PM_MODEL_ERROR_ARGUMENT;
    }
    if (
        micros_pm_table_validate_metadata(table) != MICROS_PM_MODEL_OK
        || kernel_snapshot->version != MICROS_KERNEL_SYSTEM_SNAPSHOT_VERSION
        || kernel_snapshot->size != MICROS_KERNEL_SYSTEM_SNAPSHOT_SIZE
        || kernel_snapshot->record_count > MICROS_KERNEL_SYSTEM_SNAPSHOT_CAPACITY
    ) {
        return MICROS_PM_MODEL_ERROR_INVARIANT;
    }

    for (size_t index = 0; index < MICROS_PM_PROCESS_CAPACITY; ++index) {
        const struct micros_pm_process_record *record = &table->records[index];
        uint64_t vis_pid;
        uint64_t parent_pid = 0U;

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
        vis_pid = pm_container_visible_pid(table, viewer_slot, (uint16_t)index);
        if (vis_pid == 0U) {
            continue;
        }
        if (
            pm_count == MICROS_PM_PROCESS_RECORD_CAPACITY
            || !micros_pm_command_name_validate(&record->command)
            || !pm_snapshot_parent_pid(
                table, (uint16_t)index, record, &parent_pid
            )
        ) {
            return MICROS_PM_MODEL_ERROR_INVARIANT;
        }
        if (viewer_in_ns) {
            parent_pid = pm_common_handle_is_none(record->parent)
                ? 0U
                : pm_container_visible_pid(table, viewer_slot, record->parent.slot);
        }
        entries[pm_count].slot = (uint16_t)index;
        entries[pm_count].reserved0 = 0;
        entries[pm_count].reserved1 = 0;
        entries[pm_count].parent_pid = parent_pid;
        ++pm_count;
    }
    if (busy) {
        return MICROS_PM_MODEL_ERROR_STATE;
    }
    {
        struct pm_snapshot_sort_ctx sctx = {table, viewer_slot};

        if (
            micros_bounded_sort(
                entries, pm_count, sizeof(entries[0]), pm_snapshot_compare_entries, &sctx
            ) != MICROS_BOUNDED_SORT_OK
        ) {
            return MICROS_PM_MODEL_ERROR_INVARIANT;
        }
    }
    for (uint32_t index = 1; index < pm_count; ++index) {
        if (
            pm_container_visible_pid(table, viewer_slot, entries[index - 1].slot)
                >= pm_container_visible_pid(table, viewer_slot, entries[index].slot)
        ) {
            return MICROS_PM_MODEL_ERROR_INVARIANT;
        }
    }

    /* Build O(1) endpoint-slot -> kernel_snapshot index table. */
    for (size_t s = 0; s < MICROS_PROCESS_CAPACITY; ++s) {
        slot_to_krec[s] = -1;
    }
    for (uint32_t i = 0; i < kernel_snapshot->record_count; ++i) {
        uint32_t ep = kernel_snapshot->records[i].endpoint;
        uint32_t slot = ep & slot_mask;

        if (ep != MICROS_ENDPOINT_NONE && ep != MICROS_ENDPOINT_ANY && slot < MICROS_PROCESS_CAPACITY) {
            slot_to_krec[slot] = (int16_t)i;
        }
    }

    pm_common_zero_bytes(page, MICROS_PM_PROCESS_LIST_BUFFER_SIZE);

    /* 1. Emit live kernel/bootstrap system services only for host PID namespace (pid_ns == 0). */
    for (
        uint32_t i = 0;
        !viewer_in_ns && i < kernel_snapshot->record_count && out_count < MICROS_PM_PROCESS_RECORD_CAPACITY;
        ++i
    ) {
        const struct micros_kernel_process_info *krec = &kernel_snapshot->records[i];
        static const uint8_t fallback_name[3] = {'s', 'v', 'c'};
        uint32_t kstate;
        uint32_t kflags;

        if (
            krec->privilege_profile == 0
            || krec->privilege_profile == MICROS_PRIVILEGE_PROFILE_APPLICATION
        ) {
            continue;
        }
        kstate = (krec->ready_linked != 0 || krec->runtime_flags == 0)
            ? MICROS_PM_PROCESS_PUBLIC_RUNNING
            : MICROS_PM_PROCESS_PUBLIC_SLEEPING;
        kflags = MICROS_PM_PROCESS_FLAG_SERVICE
            | (krec->ready_linked != 0 ? MICROS_PM_PROCESS_FLAG_READY : 0);
        pm_write_system_record(
            &page[out_count * MICROS_PM_SYSTEM_RECORD_SIZE],
            kstate,
            kflags,
            0,
            0,
            0,
            0,
            krec->endpoint,
            krec->priority,
            krec->thread_count,
            (uint8_t)krec->privilege_profile,
            krec->cpu_ms,
            krec->rss_kib,
            krec->name_length != 0 ? krec->name : fallback_name,
            krec->name_length != 0 ? krec->name_length : 3U
        );
        ++out_count;
    }

    /* 2. Emit PM-owned user applications enriched with live kernel attributes in O(1). */
    for (
        uint32_t i = 0;
        i < pm_count && out_count < MICROS_PM_PROCESS_RECORD_CAPACITY;
        ++i
    ) {
        const struct micros_pm_process_record *rec = &table->records[entries[i].slot];
        const struct micros_kernel_process_info *krec = NULL;
        uint32_t ustate;
        uint32_t uflags = 0;
        uint8_t prio = 0;
        uint8_t tcount = 0;
        uint32_t cpu_ms = 0;
        uint32_t rss_kib = 0;

        if (
            rec->state == MICROS_PM_PROCESS_RUNNING
            && rec->endpoint != MICROS_ENDPOINT_NONE
            && rec->endpoint != MICROS_ENDPOINT_ANY
        ) {
            uint32_t slot = rec->endpoint & slot_mask;
            if (slot < MICROS_PROCESS_CAPACITY && slot_to_krec[slot] >= 0) {
                const struct micros_kernel_process_info *cand =
                    &kernel_snapshot->records[slot_to_krec[slot]];
                if (cand->endpoint == rec->endpoint) {
                    krec = cand;
                }
            }
        }

        if (pm_container_is_ns_init(table, entries[i].slot)) {
            uflags |= MICROS_PM_PROCESS_FLAG_REAPER;
        }
        if (rec->has_ctty) {
            uflags |= MICROS_PM_PROCESS_FLAG_TTY;
        }
        if (rec->state == MICROS_PM_PROCESS_ZOMBIE) {
            ustate = MICROS_PM_PROCESS_PUBLIC_ZOMBIE;
        } else if ((rec->signals.flags & MICROS_PM_SIGNAL_FLAG_STOPPED) != 0) {
            ustate = MICROS_PM_PROCESS_PUBLIC_STOPPED;
        } else if (krec != NULL && krec->ready_linked == 0 && krec->runtime_flags != 0) {
            ustate = MICROS_PM_PROCESS_PUBLIC_SLEEPING;
        } else {
            ustate = MICROS_PM_PROCESS_PUBLIC_RUNNING;
        }
        if (krec != NULL) {
            if (krec->ready_linked != 0) {
                uflags |= MICROS_PM_PROCESS_FLAG_READY;
            }
            prio = krec->priority;
            tcount = krec->thread_count;
            cpu_ms = krec->cpu_ms;
            rss_kib = krec->rss_kib;
        }
        pm_write_system_record(
            &page[out_count * MICROS_PM_SYSTEM_RECORD_SIZE],
            ustate,
            uflags,
            (uint32_t)pm_container_visible_pid(table, viewer_slot, entries[i].slot),
            (uint32_t)entries[i].parent_pid,
            (uint32_t)pm_container_visible_global_id(table, viewer_slot, rec->pgid),
            rec->euid,
            rec->endpoint,
            prio,
            tcount,
            MICROS_PRIVILEGE_PROFILE_APPLICATION,
            cpu_ms,
            rss_kib,
            rec->command.bytes,
            (uint8_t)rec->command.length
        );
        ++out_count;
    }

    *record_count = out_count;
    return MICROS_PM_MODEL_OK;
}

enum micros_pm_model_error micros_pm_system_snapshot_build(
    const struct micros_pm_table *table,
    const struct micros_kernel_system_snapshot *kernel_snapshot,
    uint8_t page[MICROS_PM_PROCESS_LIST_BUFFER_SIZE],
    uint32_t *record_count
)
{
    return micros_pm_system_snapshot_build_for_caller(
        table, UINT16_MAX, kernel_snapshot, page, record_count
    );
}

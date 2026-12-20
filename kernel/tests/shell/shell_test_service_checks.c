#include "kernel/tests/shell/shell_test_internal.h"

static const struct vfs_process_record *init_shell_vfs_process(
    const struct vfs_state *state,
    endpoint_t endpoint
)
{
    size_t index;

    for (index = 0; index < VFS_PROCESS_CAPACITY; ++index) {
        if (
            state->processes[index].state
                == VFS_PROCESS_ACTIVE
            && state->processes[index].endpoint == endpoint
        ) {
            return &state->processes[index];
        }
    }
    return NULL;
}

static bool init_shell_command_is_init(
    const struct pm_command_name *command
)
{
    static const uint8_t expected[] = {'i', 'n', 'i', 't'};

    return command->length == sizeof(expected)
        && elf_spawn_resource_bytes_equal(
            command->bytes,
            expected,
            sizeof(expected)
        );
}

static bool init_shell_only_init_pm(
    const struct pm_table *table,
    endpoint_t endpoint
)
{
    size_t index;
    size_t running = 0;

    for (index = 0; index < PM_PROCESS_CAPACITY; ++index) {
        const struct pm_process_record *record =
            &table->records[index];

        if (record->state == PM_PROCESS_RUNNING) {
            if (
                record->pid != 1
                || !record->reaper
                || record->endpoint != endpoint
                || record->wait.active
                || record->reap_pending
                || !init_shell_command_is_init(&record->command)
            ) {
                return false;
            }
            ++running;
        } else if (record->state != PM_PROCESS_FREE) {
            return false;
        }
    }
    return running == 1
        && table->runtime_enabled
        && table->init_attempted
        && table->kernel_timer_deadline_ns == 0;
}

static bool init_shell_only_init_vfs(
    const struct vfs_state *state,
    endpoint_t endpoint
)
{
    const struct vfs_process_record *init =
        init_shell_vfs_process(state, endpoint);
    size_t processes = 0;
    uint64_t references = 0;
    size_t vnodes = 0;
    size_t index;

    if (
        init == NULL
        || state->spawn.phase != VFS_SPAWN_IDLE
        || state->client_page_owner != VFS_PAGE_FREE
        || state->backend_page_owner != VFS_PAGE_FREE
        || state->tty_page_owner != VFS_PAGE_FREE
        || state->async_mfs_inflight != 0U
        || state->async_buf_in_use_mask != 0U
    ) {
        return false;
    }
    for (index = 0; index < VFS_PENDING_OPERATION_CAPACITY; ++index) {
        if (state->pending_ops[index].state != VFS_PENDING_NONE) {
            return false;
        }
    }
    for (index = 0; index < VFS_PROCESS_CAPACITY; ++index) {
        processes += state->processes[index].state
            == VFS_PROCESS_ACTIVE;
    }
    for (index = 0; index < VFS_DESCRIPTOR_CAPACITY; ++index) {
        uint16_t open_file = init->descriptors[index];

        if (index < 3) {
            if (
                open_file == 0
                || open_file > VFS_OPEN_FILE_CAPACITY
                || state->open_files[open_file - 1].state
                    != VFS_OPEN_FILE_ACTIVE
                || state->open_files[open_file - 1].kind
                    != VFS_OBJECT_CONSOLE
            ) {
                return false;
            }
        } else if (open_file != 0) {
            return false;
        }
    }
    for (index = 0; index < VFS_OPEN_FILE_CAPACITY; ++index) {
        if (
            state->open_files[index].state
                == VFS_OPEN_FILE_ACTIVE
        ) {
            references += state->open_files[index].reference_count;
        }
    }
    for (index = 0; index < VFS_VNODE_CAPACITY; ++index) {
        if (
            state->vnodes[index].state == VFS_VNODE_ACTIVE
        ) {
            if (!state->vnodes[index].mount_root) {
                return false;
            }
            ++vnodes;
        }
    }
    return processes == 1 && references == 3 && vnodes == 1;
}

static bool init_shell_only_init_vm(
    const struct vm_state *state
)
{
    size_t mappings = 0;
    size_t index;

    if (
        state->phase != VM_LOADER_IDLE
        || state->transaction.load_token != 0
    ) {
        return false;
    }
    for (
        index = 0;
        index < VM_MAPPING_RECORD_CAPACITY;
        ++index
    ) {
        const struct vm_mapping_record *record =
            &state->mapping_records[index];

        if (record->phase != VM_MAPPING_RECORD_UNUSED) {
            if (
                record->phase != VM_MAPPING_RECORD_ACTIVE
                || record->semantic_pid != 1
            ) {
                return false;
            }
            ++mappings;
        }
    }
    return mappings == 1;
}

static bool init_shell_terminal_empty(
    const struct tty_service_state *tty,
    const struct tty_uart_state *uart
)
{
    return tty->owned
        && !tty->pending_read.active
        && !tty->pending_write.active
        && !tty->read_completion.active
        && !tty->write_completion.active
        && tty->terminal.ldisc.input_count == 0
        && tty->terminal.ldisc.current_line_length == 0
        && tty->terminal.ldisc.completed_line_count == 0
        && tty->terminal.read_staging_length == 0
        && !tty->terminal.read_staging_eof
        && uart->raw_count == 0
        && uart->raw_head == uart->raw_tail
        && uart->raw_head < TTY_UART_RAW_INPUT_CAPACITY
        && uart->output_count == 0
        && uart->output_head == uart->output_tail
        && uart->output_head < TTY_UART_OUTPUT_CAPACITY
        && !uart->output_stopped
        && (uart->interrupt_enable & UINT8_C(0x02)) == 0;
}

bool init_shell_test_services_idle(
    const struct elf_spawn_service_resources *snapshot,
    endpoint_t endpoint
)
{
    size_t index;

    if (
        snapshot == NULL
        || !init_shell_only_init_pm(&snapshot->pm, endpoint)
        || !init_shell_only_init_vfs(&snapshot->vfs, endpoint)
        || !init_shell_only_init_vm(&snapshot->vm)
        || snapshot->coordinator.spawn_pending
        || snapshot->coordinator.parent_lost
        || snapshot->coordinator.pending_parent_reply != 0
        || !init_shell_terminal_empty(&snapshot->tty, &snapshot->uart)
    ) {
        return false;
    }
    for (index = 0; index < RAMFS_NODE_CAPACITY; ++index) {
        if (
            snapshot->ramfs.nodes[index].live
            && snapshot->ramfs.nodes[index].reference_count
                != (index == 0 ? 1U : 0U)
        ) {
            return false;
        }
    }
    return true;
}

#include "tests/qemu/elf_spawn_resources.h"

#define SAME(a, b, member) \
    micros_elf_spawn_resource_bytes_equal( \
        &(a)->member, &(b)->member, sizeof((a)->member) \
    )

static bool bytes_are_zero(const uint8_t *bytes, size_t size)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
    }
    return true;
}

static bool same_pm(
    const struct micros_pm_table *a, const struct micros_pm_table *b
)
{
    size_t index;

    if (
        a->initialization_magic != b->initialization_magic
        || a->runtime_enabled != b->runtime_enabled
        || a->init_attempted != b->init_attempted
        || a->pid_exhausted != b->pid_exhausted
        || b->last_pid < a->last_pid
        || a->kernel_timer_deadline_ns != b->kernel_timer_deadline_ns
        || !SAME(a, b, timer_reserved)
        || !SAME(a, b, timers)
        || !SAME(a, b, reaper)
        || a->allocation_origin >= MICROS_PM_PROCESS_CAPACITY
        || b->allocation_origin >= MICROS_PM_PROCESS_CAPACITY
        || !SAME(a, b, spawning)
        || !SAME(a, b, endpoint_owners)
    ) {
        return false;
    }
    for (index = 0; index < MICROS_PM_PROCESS_CAPACITY; ++index) {
        struct micros_pm_process_record current;

        micros_elf_spawn_resource_copy(&current, &b->records[index], sizeof(current));

        if (current.state == MICROS_PM_PROCESS_FREE) {
            current.generation = a->records[index].generation;
        }
        if (!micros_elf_spawn_resource_bytes_equal(
            &a->records[index], &current, sizeof(current)
        )) {
            return false;
        }
    }
    return true;
}

static bool same_or_rotated_ep(micros_endpoint_t a, micros_endpoint_t b)
{
    uint32_t slot_mask = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U;

    return a == b
        || (a != 0U
            && b != 0U
            && (a & slot_mask) == (b & slot_mask)
            && (b >> MICROS_ENDPOINT_SLOT_BITS) >= (a >> MICROS_ENDPOINT_SLOT_BITS));
}

static bool same_coordinator(
    const struct micros_pm_coordinator *a, const struct micros_pm_coordinator *b
)
{
    return (
        a->initialization_magic == b->initialization_magic
        && a->table == b->table
        && a->bindings.self == b->bindings.self
        && a->bindings.vm == b->bindings.vm
        && a->bindings.vfs == b->bindings.vfs
        && a->bindings.rs == b->bindings.rs
        && same_or_rotated_ep(a->bindings.blk, b->bindings.blk)
        && same_or_rotated_ep(a->bindings.tty, b->bindings.tty)
        && same_or_rotated_ep(a->bindings.mfs, b->bindings.mfs)
        && same_or_rotated_ep(a->bindings.net, b->bindings.net)
        && same_or_rotated_ep(a->bindings.sched, b->bindings.sched)
        && b->last_spawn_token >= a->last_spawn_token
        && a->pending_parent_reply == b->pending_parent_reply
        && a->spawn_pending == b->spawn_pending
        && a->parent_lost == b->parent_lost
        && a->pending_reincarnate == b->pending_reincarnate
        && a->reserved0 == b->reserved0
    );
}

static bool same_vfs(
    const struct micros_vfs_state *a, const struct micros_vfs_state *b
)
{
    size_t ramfs_ep_off = offsetof(struct micros_vfs_state, ramfs_endpoint);
    size_t after_net_off =
        offsetof(struct micros_vfs_state, net_endpoint) + sizeof(a->net_endpoint);
    size_t tty_req_off = offsetof(struct micros_vfs_state, next_tty_request_id);
    size_t metadata = offsetof(struct micros_vfs_state, client_page_owner);
    size_t pages = offsetof(struct micros_vfs_state, client_page);

    return (
        micros_elf_spawn_resource_bytes_equal(a, b, ramfs_ep_off)
        && same_or_rotated_ep(a->ramfs_endpoint, b->ramfs_endpoint)
        && same_or_rotated_ep(a->tty_endpoint, b->tty_endpoint)
        && same_or_rotated_ep(a->net_endpoint, b->net_endpoint)
        && micros_elf_spawn_resource_bytes_equal(
            (const uint8_t *)a + after_net_off,
            (const uint8_t *)b + after_net_off,
            tty_req_off - after_net_off
        )
        && b->next_tty_request_id >= a->next_tty_request_id
        && b->last_image_token >= a->last_image_token
        && b->last_descriptor_token >= a->last_descriptor_token
        && micros_elf_spawn_resource_bytes_equal(
            (const uint8_t *)a + metadata,
            (const uint8_t *)b + metadata, pages - metadata
        )
        && bytes_are_zero(a->spawn_request_bytes, sizeof(a->spawn_request_bytes))
        && bytes_are_zero(b->spawn_request_bytes, sizeof(b->spawn_request_bytes))
        && bytes_are_zero(a->spawn_executable_bytes, sizeof(a->spawn_executable_bytes))
        && bytes_are_zero(b->spawn_executable_bytes, sizeof(b->spawn_executable_bytes))
    );
}

static bool tty_input_is_empty_and_zero(
    const struct micros_tty_state *state
)
{
    return state->ldisc.input_head < MICROS_TTY_INPUT_CAPACITY
        && state->ldisc.input_count == 0
        && state->ldisc.current_line_length == 0
        && state->ldisc.completed_line_count == 0
        && bytes_are_zero(
            (const uint8_t *)state->ldisc.input,
            sizeof(state->ldisc.input)
        );
}

static bool same_terminal(
    const struct micros_tty_state *a,
    const struct micros_tty_state *b,
    bool normalize_empty_heads
)
{
    return (
        a->initialization_magic == b->initialization_magic
        && SAME(a, b, ldisc.input)
        && (
            a->ldisc.input_head == b->ldisc.input_head
            || (
                normalize_empty_heads
                && tty_input_is_empty_and_zero(a)
                && tty_input_is_empty_and_zero(b)
            )
        )
        && a->ldisc.input_count == b->ldisc.input_count
        && a->ldisc.current_line_length == b->ldisc.current_line_length
        && a->ldisc.completed_line_count == b->ldisc.completed_line_count
        && a->ldisc.output_stopped == b->ldisc.output_stopped
        && a->read_staging_length == b->read_staging_length
        && a->read_staging_eof == b->read_staging_eof
        && SAME(a, b, ldisc.termios)
        && SAME(a, b, ldisc.winsize)
        && a->receive_error_count == b->receive_error_count
        && a->input_drop_count == b->input_drop_count
        && a->echo_drop_count == b->echo_drop_count
    );
}

static bool same_tty(
    const struct micros_tty_service_state *a,
    const struct micros_tty_service_state *b,
    bool normalize_empty_heads
)
{
    return (
        a->initialization_magic == b->initialization_magic
        && same_or_rotated_ep(a->self_endpoint, b->self_endpoint)
        && a->vfs_endpoint == b->vfs_endpoint
        && a->owned == b->owned
        && same_terminal(&a->terminal, &b->terminal, normalize_empty_heads)
        && SAME(a, b, pending_read)
        && bytes_are_zero((const uint8_t *)&a->pending_write, sizeof(a->pending_write))
        && bytes_are_zero((const uint8_t *)&b->pending_write, sizeof(b->pending_write))
        && SAME(a, b, read_completion)
        && SAME(a, b, write_completion)
    );
}

static bool same_uart(
    const struct micros_tty_uart_state *a,
    const struct micros_tty_uart_state *b,
    bool normalize_empty_heads
)
{
    bool raw_same = normalize_empty_heads
        ? (
            a->initialization_magic == b->initialization_magic
            && a->interrupt_enable == b->interrupt_enable
            && a->modem_control == b->modem_control
            && a->output_stopped == b->output_stopped
            && a->raw_count == 0 && b->raw_count == 0
            && a->raw_head == a->raw_tail && b->raw_head == b->raw_tail
            && a->raw_head < MICROS_TTY_UART_RAW_INPUT_CAPACITY
            && b->raw_head < MICROS_TTY_UART_RAW_INPUT_CAPACITY
        )
        : (
            micros_elf_spawn_resource_bytes_equal(
                a, b, offsetof(struct micros_tty_uart_state, output_head)
            )
            && SAME(a, b, raw_input)
        );

    return (
        raw_same
        && a->output_count == 0 && b->output_count == 0
        && a->output_head == a->output_tail && b->output_head == b->output_tail
        && a->output_head < MICROS_TTY_UART_OUTPUT_CAPACITY
        && b->output_head < MICROS_TTY_UART_OUTPUT_CAPACITY
        && (a->interrupt_enable & UINT8_C(0x02)) == 0
        && (b->interrupt_enable & UINT8_C(0x02)) == 0
    );
}

static bool vm_allocator_hints_are_valid(const struct micros_elf_spawn_service_resources *snapshot)
{
    const struct micros_vm_state *state = &snapshot->vm;
    uint64_t managed = state->boot_summary.managed_frame_count;

    if (managed == 0 || managed > MICROS_VM_MAX_MANAGED_FRAMES
        || managed != snapshot->boot_info.header.managed_frame_count
        || state->free_page_cache_count > MICROS_VM_FREE_PAGE_CACHE_CAPACITY
        || state->allocation_origin > managed) {
        return false;
    }
    for (size_t index = 0; index < state->free_page_cache_count; ++index) {
        uint32_t frame = state->free_page_cache[index];
        uint8_t local;
        bool available;

        if (frame >= managed) {
            return false;
        }
        local = snapshot->boot_info.frame_states[frame];
        available = (state->free_bitmap[frame / 64] & (UINT64_C(1) << (frame % 64))) != 0;
        if ((local != MICROS_VM_LOCAL_FRAME_FREE
             && (local < MICROS_VM_LOCAL_FRAME_TRANSFERABLE || local > MICROS_VM_LOCAL_FRAME_PROCESS_PAGE_TABLE))
            || available != (local == MICROS_VM_LOCAL_FRAME_FREE)) {
            return false;
        }
    }
    return true;
}

static bool same_vm(
    const struct micros_elf_spawn_service_resources *a,
    const struct micros_elf_spawn_service_resources *b
)
{
    size_t suffix = offsetof(struct micros_vm_state, executable_header);

    return vm_allocator_hints_are_valid(a) && vm_allocator_hints_are_valid(b)
        && micros_elf_spawn_resource_bytes_equal(&a->vm, &b->vm,
            offsetof(struct micros_vm_state, allocation_origin))
        && micros_elf_spawn_resource_bytes_equal(
            (const uint8_t *)&a->vm + suffix, (const uint8_t *)&b->vm + suffix, sizeof(a->vm) - suffix);
}

static bool same_ramfs(
    const struct micros_ramfs_state *a, const struct micros_ramfs_state *b
)
{
    size_t index;

    if (
        a->initialization_magic != b->initialization_magic
        || a->vfs_endpoint != b->vfs_endpoint
        || a->phase != b->phase
        || a->node_count != b->node_count
        || a->allocated_block_count != b->allocated_block_count
        || a->node_search >= MICROS_RAMFS_NODE_CAPACITY
        || b->node_search >= MICROS_RAMFS_NODE_CAPACITY
        || a->block_search >= MICROS_RAMFS_BLOCK_CAPACITY
        || b->block_search >= MICROS_RAMFS_BLOCK_CAPACITY
        || !SAME(a, b, block_owner)
        || !SAME(a, b, block_logical)
        || !SAME(a, b, data)
    ) {
        return false;
    }
    for (index = 0; index < MICROS_RAMFS_NODE_CAPACITY; ++index) {
        struct micros_ramfs_node current;

        micros_elf_spawn_resource_copy(&current, &b->nodes[index], sizeof(current));
        if (!current.live) {
            if (current.generation < a->nodes[index].generation) {
                return false;
            }
            current.generation = a->nodes[index].generation;
        }
        if (!micros_elf_spawn_resource_bytes_equal(
            &a->nodes[index], &current, sizeof(current)
        )) {
            return false;
        }
    }
    return true;
}

static bool same_service_resources(
    const struct micros_elf_spawn_service_resources *baseline,
    const struct micros_elf_spawn_service_resources *current,
    bool normalize_empty_heads
)
{
    return (
        baseline != NULL && current != NULL
        && same_pm(&baseline->pm, &current->pm)
        && same_coordinator(&baseline->coordinator, &current->coordinator)
        && same_vm(baseline, current)
        && SAME(baseline, current, boot_info)
        && same_vfs(&baseline->vfs, &current->vfs)
        && same_ramfs(&baseline->ramfs, &current->ramfs)
        && same_tty(&baseline->tty, &current->tty, normalize_empty_heads)
        && same_uart(&baseline->uart, &current->uart, normalize_empty_heads)
    );
}

bool micros_elf_spawn_same_service_resources(
    const struct micros_elf_spawn_service_resources *baseline,
    const struct micros_elf_spawn_service_resources *current
)
{
    return same_service_resources(baseline, current, false);
}

#ifdef MICROS_BUILD_SHELL_TEST
bool micros_shell_same_service_resources(
    const struct micros_elf_spawn_service_resources *baseline,
    const struct micros_elf_spawn_service_resources *current
)
{
    return same_service_resources(baseline, current, true);
}
#endif

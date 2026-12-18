#include "tests/qemu/elf_spawn_resources.h"

#define SAME(a, b, member) \
    micros_elf_spawn_resource_bytes_equal( \
        &(a)->member, &(b)->member, sizeof((a)->member) \
    )

void micros_elf_spawn_resource_copy(void *destination, const void *source, size_t size)
{
    uint8_t *to = destination;
    const uint8_t *from = source;
    size_t index;

    for (index = 0; index < size; ++index) {
        to[index] = from[index];
    }
}

bool micros_elf_spawn_resource_bytes_equal(
    const void *left, const void *right, size_t size
)
{
    const unsigned char *a = left;
    const unsigned char *b = right;
    size_t index;

    for (index = 0; index < size; ++index) {
        if (a[index] != b[index]) {
            return false;
        }
    }
    return true;
}

static bool profile_is_reincarnatable(uint32_t profile)
{
    return profile == MICROS_PRIVILEGE_PROFILE_BLK
        || profile == MICROS_PRIVILEGE_PROFILE_TTY
        || profile == MICROS_PRIVILEGE_PROFILE_MFS
        || profile == MICROS_PRIVILEGE_PROFILE_NET
        || profile == MICROS_PRIVILEGE_PROFILE_SCHED;
}

static bool same_or_rotated_endpoint(
    micros_endpoint_t a,
    micros_endpoint_t b,
    bool allow_rotation
)
{
    uint32_t slot_mask = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U;

    if (a == b) {
        return true;
    }
    if (!allow_rotation || a == 0U || b == 0U) {
        return false;
    }
    return (a & slot_mask) == (b & slot_mask)
        && (b >> MICROS_ENDPOINT_SLOT_BITS) >= (a >> MICROS_ENDPOINT_SLOT_BITS);
}

static bool same_process(
    const struct micros_process *a, const struct micros_process *b
)
{
    bool allow_rotation = a->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
        && b->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
        && a->privilege_profile == b->privilege_profile
        && profile_is_reincarnatable(a->privilege_profile);

    return (
        a->slot_state == b->slot_state
        && (a->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
            || (allow_rotation ? b->generation >= a->generation : a->generation == b->generation))
        && a->live_thread_count == b->live_thread_count
        && a->address_space_root == b->address_space_root
        && same_or_rotated_endpoint(a->primary_endpoint, b->primary_endpoint, allow_rotation)
        && a->privilege_profile == b->privilege_profile
        && a->endpoint_lifecycle_consumed == b->endpoint_lifecycle_consumed
        && a->sole_thread.slot == b->sole_thread.slot
        && (allow_rotation
            ? b->sole_thread.generation >= a->sole_thread.generation
            : a->sole_thread.generation == b->sole_thread.generation)
    );
}

#define SAME_HANDLE(a, b) ((a).slot == (b).slot && (a).generation == (b).generation)

static bool same_thread(
    const struct micros_kernel_objects *obj_a,
    const struct micros_kernel_objects *obj_b,
    const struct micros_thread *a,
    const struct micros_thread *b,
    bool multi_hart
)
{
    bool allow_rotation = a->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
        && b->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
        && a->owner.slot == b->owner.slot
        && a->owner.slot < MICROS_PROCESS_CAPACITY
        && obj_a->processes[a->owner.slot].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
        && obj_b->processes[b->owner.slot].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
        && obj_a->processes[a->owner.slot].privilege_profile
            == obj_b->processes[b->owner.slot].privilege_profile
        && profile_is_reincarnatable(obj_a->processes[a->owner.slot].privilege_profile);

    return (
        a->slot_state == b->slot_state
        && (a->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
            || (allow_rotation
                ? (b->generation >= a->generation
                   && b->generation == obj_b->processes[b->owner.slot].sole_thread.generation)
                : a->generation == b->generation))
        && (allow_rotation
            ? (a->owner.slot == b->owner.slot
               && b->owner.generation >= a->owner.generation
               && b->owner.generation == obj_b->processes[b->owner.slot].generation)
            : SAME_HANDLE(a->owner, b->owner))
        && a->context_attached == b->context_attached
        && a->kernel_stack_bottom == b->kernel_stack_bottom
        && a->kernel_stack_top == b->kernel_stack_top
        && a->runtime_flags == b->runtime_flags
        && a->scheduler_assigned == b->scheduler_assigned
        && a->scheduler_preemptible == b->scheduler_preemptible
        && a->scheduler_priority == b->scheduler_priority
        && (multi_hart
            ? (!a->scheduler_assigned
                || (a->scheduler_hart.generation != 0 && b->scheduler_hart.generation != 0))
            : SAME_HANDLE(a->scheduler_hart, b->scheduler_hart))
        && a->quantum_counter_ticks == b->quantum_counter_ticks
        && a->ready_linked == b->ready_linked
        && (multi_hart || SAME_HANDLE(a->ready_next, b->ready_next))
        && a->ipc_queue_kind == b->ipc_queue_kind
        && SAME_HANDLE(a->ipc_next, b->ipc_next)
        && SAME(a, b, ipc_outbound_message)
        && a->ipc_send_destination == b->ipc_send_destination
        && a->ipc_receive_source == b->ipc_receive_source
        && (a->ipc_receive_buffer == 0) == (b->ipc_receive_buffer == 0)
        && a->ipc_delivery_pending == b->ipc_delivery_pending
        && SAME(a, b, ipc_inbound_message)
        && a->ipc_staged_result == b->ipc_staged_result
        && a->ipc_reply_token == b->ipc_reply_token
        && a->ipc_reply_callee == b->ipc_reply_callee
        && a->ipc_reply_phase == b->ipc_reply_phase
        && SAME_HANDLE(a->ipc_request_receiver, b->ipc_request_receiver)
    );
}

static bool same_hart(
    const struct micros_hart *a,
    const struct micros_hart *b,
    bool multi_hart
)
{
    size_t prio;

    if (
        a->slot_state != b->slot_state
        || (a->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && a->generation != b->generation)
        || a->hardware_id != b->hardware_id
        || a->trap_installed != b->trap_installed
        || a->idle_primary_stack_bottom != b->idle_primary_stack_bottom
        || a->idle_primary_stack_top != b->idle_primary_stack_top
        || a->trap.emergency_stack_bottom != b->trap.emergency_stack_bottom
        || a->trap.emergency_stack_top != b->trap.emergency_stack_top
        || a->interrupt_depth != b->interrupt_depth
        || a->preempt_disable_count != b->preempt_disable_count
        || a->timer.initialized != b->timer.initialized
        || a->timer.active != b->timer.active
        || a->timer.interval != b->timer.interval
        || a->timer.test_stop_after != b->timer.test_stop_after
    ) {
        return false;
    }
    if (multi_hart) {
        return true;
    }
    if (
        a->trap.primary_stack_bottom != b->trap.primary_stack_bottom
        || a->trap.primary_stack_top != b->trap.primary_stack_top
        || !SAME_HANDLE(a->current_thread, b->current_thread)
        || a->ready_count != b->ready_count
        || a->reschedule_pending != b->reschedule_pending
    ) {
        return false;
    }
    for (prio = 0; prio < MICROS_SCHEDULER_PRIORITY_COUNT; ++prio) {
        if (!SAME_HANDLE(a->ready_head[prio], b->ready_head[prio])
            || !SAME_HANDLE(a->ready_tail[prio], b->ready_tail[prio])) {
            return false;
        }
    }
    return true;
}

static bool same_endpoints(
    const struct micros_kernel_objects *obj_a,
    const struct micros_kernel_objects *obj_b,
    const struct micros_endpoint_record *a,
    const struct micros_endpoint_record *b
)
{
    size_t i;

    for (i = 0; i < MICROS_PROCESS_CAPACITY; ++i) {
        bool allow_rotation = obj_a->processes[i].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && obj_b->processes[i].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && obj_a->processes[i].privilege_profile == obj_b->processes[i].privilege_profile
            && profile_is_reincarnatable(obj_a->processes[i].privilege_profile);
        bool owner_ok = allow_rotation
            ? (a[i].owner.slot == b[i].owner.slot
               && b[i].owner.generation >= a[i].owner.generation
               && b[i].owner.generation == obj_b->processes[i].generation)
            : SAME_HANDLE(a[i].owner, b[i].owner);
        bool rx_head_ok = allow_rotation
            ? (a[i].receiver_head.slot == b[i].receiver_head.slot
               && (a[i].receiver_head.generation == b[i].receiver_head.generation
                   || (a[i].receiver_head.generation != 0U
                       && b[i].receiver_head.generation >= a[i].receiver_head.generation
                       && b[i].receiver_head.generation
                           == obj_b->processes[i].sole_thread.generation)))
            : SAME_HANDLE(a[i].receiver_head, b[i].receiver_head);
        bool rx_tail_ok = allow_rotation
            ? (a[i].receiver_tail.slot == b[i].receiver_tail.slot
               && (a[i].receiver_tail.generation == b[i].receiver_tail.generation
                   || (a[i].receiver_tail.generation != 0U
                       && b[i].receiver_tail.generation >= a[i].receiver_tail.generation
                       && b[i].receiver_tail.generation
                           == obj_b->processes[i].sole_thread.generation)))
            : SAME_HANDLE(a[i].receiver_tail, b[i].receiver_tail);

        if (
            a[i].state != b[i].state
            || !owner_ok
            || !same_or_rotated_endpoint(a[i].value, b[i].value, allow_rotation)
            || (allow_rotation && b[i].value != obj_b->processes[i].primary_endpoint)
            || !SAME_HANDLE(a[i].sender_head, b[i].sender_head)
            || !rx_head_ok
            || !rx_tail_ok
            || a[i].pending_notification_sources != b[i].pending_notification_sources
            || a[i].pending_kernel_events != b[i].pending_kernel_events
            || !micros_elf_spawn_resource_bytes_equal(
                a[i].pending_events, b[i].pending_events, sizeof(a[i].pending_events)
            )
        ) {
            return false;
        }
    }
    return true;
}

static bool same_objects(
    const struct micros_kernel_objects *a, const struct micros_kernel_objects *b
)
{
    size_t index;
    bool multi_hart;
    uint32_t ready_a = 0;
    uint32_t ready_b = 0;
    size_t active_a = 0;
    size_t active_b = 0;
    struct micros_thread_handle running_a = {0, 0};
    struct micros_thread_handle running_b = {0, 0};

    if (
        a->initialization_magic != b->initialization_magic
        || a->max_threads_per_process != b->max_threads_per_process
        || a->max_harts != b->max_harts
        || a->live_process_count != b->live_process_count
        || a->live_thread_count != b->live_thread_count
        || a->registered_hart_count != b->registered_hart_count
    ) {
        return false;
    }
    multi_hart = a->registered_hart_count > 1;
    for (index = 0; index < MICROS_PROCESS_CAPACITY; ++index) {
        if (!same_process(&a->processes[index], &b->processes[index])) {
            return false;
        }
    }
    for (index = 0; index < MICROS_THREAD_CAPACITY; ++index) {
        if (!same_thread(a, b, &a->threads[index], &b->threads[index], multi_hart)) {
            return false;
        }
    }
    for (index = 0; index < MICROS_HART_CAPACITY; ++index) {
        if (!same_hart(&a->harts[index], &b->harts[index], multi_hart)) {
            return false;
        }
        if (a->harts[index].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE) {
            ready_a += a->harts[index].ready_count;
            ready_b += b->harts[index].ready_count;
            if (a->harts[index].current_thread.generation != 0) {
                ++active_a;
                running_a = a->harts[index].current_thread;
            }
            if (b->harts[index].current_thread.generation != 0) {
                ++active_b;
                running_b = b->harts[index].current_thread;
            }
        }
    }
    if (multi_hart) {
        if (ready_a != ready_b || active_a != active_b) {
            return false;
        }
        if (active_a == 1 && !SAME_HANDLE(running_a, running_b)) {
            return false;
        }
    }
    return true;
}

static bool idle_grant_index_is_valid(const struct micros_grant_registry *registry)
{
    uint64_t free_slots[MICROS_GRANT_MASK_WORDS] = {0};
    uint64_t seen[MICROS_GRANT_MASK_WORDS] = {0};
    micros_grant_t cursor = registry->free_head;
    const uint32_t slot_mask = (UINT32_C(1) << MICROS_GRANT_SLOT_BITS) - 1;

    if (registry->active_count != 0) {
        return false;
    }
    for (size_t slot = 0; slot < MICROS_GRANT_CAPACITY; ++slot) {
        const struct micros_grant_record *record = &registry->grants[slot];
        const unsigned char *bytes = (const unsigned char *)record;

        if (record->generation == 0 || record->generation > MICROS_GRANT_GENERATION_MAX
            || record->grantor_link.previous != MICROS_GRANT_NONE || record->grantor_link.next != MICROS_GRANT_NONE
            || record->grantee_link.previous != MICROS_GRANT_NONE || record->grantee_link.next != MICROS_GRANT_NONE) {
            return false;
        }
        for (size_t byte = offsetof(struct micros_grant_record, grantor); byte < sizeof(*record); ++byte) {
            if (bytes[byte] != 0) {
                return false;
            }
        }
        if (record->state == MICROS_GRANT_SLOT_FREE) {
            if (((record->generation << MICROS_GRANT_SLOT_BITS) | (uint32_t)slot) == MICROS_GRANT_NONE) {
                return false;
            }
            free_slots[slot >> 6] |= UINT64_C(1) << (slot & 63U);
        } else if (record->state != MICROS_GRANT_SLOT_QUARANTINED || record->free_next != MICROS_GRANT_NONE
                   || (record->generation != MICROS_GRANT_GENERATION_MAX
                       && (slot != MICROS_GRANT_CAPACITY - 1 || record->generation != MICROS_GRANT_GENERATION_MAX - 1))) {
            return false;
        }
    }
    for (size_t slot = 0; slot < MICROS_PROCESS_CAPACITY; ++slot) {
        if (registry->participants[slot].endpoint != MICROS_ENDPOINT_NONE
            || registry->participants[slot].head != MICROS_GRANT_NONE) {
            return false;
        }
    }
    while (cursor != MICROS_GRANT_NONE) {
        size_t slot = cursor & slot_mask;
        uint32_t generation = cursor >> MICROS_GRANT_SLOT_BITS;
        const struct micros_grant_record *record;
        uint64_t bit;

        if (slot >= MICROS_GRANT_CAPACITY || generation == 0) {
            return false;
        }
        record = &registry->grants[slot];
        bit = UINT64_C(1) << (slot & 63U);
        if ((seen[slot >> 6] & bit) != 0 || record->state != MICROS_GRANT_SLOT_FREE || record->generation != generation) {
            return false;
        }
        seen[slot >> 6] |= bit;
        cursor = record->free_next;
    }
    return micros_elf_spawn_resource_bytes_equal(seen, free_slots, sizeof(seen));
}

static bool same_grants(
    const struct micros_grant_registry *a, const struct micros_grant_registry *b
)
{
    size_t index;

    if (
        a->initialization_magic != b->initialization_magic
        || !idle_grant_index_is_valid(a) || !idle_grant_index_is_valid(b)
    ) {
        return false;
    }
    for (index = 0; index < MICROS_GRANT_CAPACITY; ++index) {
        const struct micros_grant_record *baseline = &a->grants[index];
        const struct micros_grant_record *current = &b->grants[index];

        if (
            baseline->state != current->state
            || current->generation < baseline->generation
            || (baseline->state == MICROS_GRANT_SLOT_QUARANTINED
                && current->generation != baseline->generation)
        ) {
            return false;
        }
    }
    return true;
}

static bool same_frame_owners(
    const struct micros_kernel_objects *obj_a,
    const struct micros_kernel_objects *obj_b,
    const struct micros_frame_ownership *a,
    const struct micros_frame_ownership *b
)
{
    size_t count = a->managed_frame_count;

    if (
        count > MICROS_FRAME_ALLOCATOR_MAX_MANAGED_FRAMES
        || !micros_elf_spawn_resource_bytes_equal(
            a, b, offsetof(struct micros_frame_ownership, owners)
        )
        || !micros_elf_spawn_resource_bytes_equal(
            a->handoff_targets, b->handoff_targets, count
        )
    ) {
        return false;
    }
    for (size_t f = 0; f < count; ++f) {
        const struct micros_frame_owner *oa = &a->owners[f];
        const struct micros_frame_owner *ob = &b->owners[f];

        if (micros_elf_spawn_resource_bytes_equal(oa, ob, sizeof(*oa))) {
            continue;
        }
        if (
            (oa->kind == MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE
             || oa->kind == MICROS_FRAME_OWNER_PROCESS_USER
             || oa->kind == MICROS_FRAME_OWNER_VM_WIRED)
            && oa->kind == ob->kind
            && oa->slot == ob->slot
            && oa->reserved == ob->reserved
            && oa->slot < MICROS_PROCESS_CAPACITY
            && obj_a->processes[oa->slot].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && obj_b->processes[ob->slot].slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && obj_a->processes[oa->slot].privilege_profile
                == obj_b->processes[ob->slot].privilege_profile
            && profile_is_reincarnatable(obj_a->processes[oa->slot].privilege_profile)
            && oa->generation == obj_a->processes[oa->slot].generation
            && ob->generation == obj_b->processes[ob->slot].generation
            && ob->generation >= oa->generation
        ) {
            continue;
        }
        return false;
    }
    return true;
}

static bool same_vm_mapping(
    const struct micros_vm_kernel_mapping_record *a,
    const struct micros_vm_kernel_mapping_record *b
)
{
    return (
        a->load_token == b->load_token
        && a->mapping_generation == b->mapping_generation
        && a->exit_token == b->exit_token
        && SAME_HANDLE(a->process, b->process)
        && a->phase == b->phase
        && a->entry_count == b->entry_count
        && a->root_physical_address == b->root_physical_address
        && SAME(a, b, table_frames)
        && a->entry == b->entry
        && a->stack_pointer == b->stack_pointer
        && a->file_page == b->file_page
        && a->dynamic_page_count == b->dynamic_page_count
        && a->dynamic_table_count == b->dynamic_table_count
        && a->hidden_page_count == b->hidden_page_count
        && a->shared_mapped_count == b->shared_mapped_count
        && a->shared_hidden_count == b->shared_hidden_count
        && a->dynamic_reserved == b->dynamic_reserved
        && SAME(a, b, entries)
    );
}

static bool same_kernel_vm(
    const struct micros_vm_handoff_state *a, const struct micros_vm_handoff_state *b
)
{
    size_t i;

    if (
        a->initialization_magic != b->initialization_magic
        || a->phase != b->phase
        || a->service_id != b->service_id
        || a->endpoint != b->endpoint
        || a->image_id != b->image_id
        || a->profile_id != b->profile_id
        || !SAME_HANDLE(a->process, b->process)
        || !SAME_HANDLE(a->thread, b->thread)
        || a->root_physical_address != b->root_physical_address
        || a->boot_info_address != b->boot_info_address
        || a->boot_info_size != b->boot_info_size
        || a->reserved != b->reserved
        || !SAME(a, b, summary)
        || b->last_load_token < a->last_load_token
        || b->last_mapping_generation < a->last_mapping_generation
        || a->load.phase != b->load.phase
        || a->load.scratch_phase != b->load.scratch_phase
        || a->load.process_reservation_token != b->load.process_reservation_token
        || a->load.load_token != b->load.load_token
        || !SAME_HANDLE(a->load.process, b->load.process)
        || a->load.reserved != b->load.reserved
        || !SAME(&a->load, &b->load, scratch)
    ) {
        return false;
    }
    for (i = 0; i < MICROS_PROCESS_CAPACITY; ++i) {
        if (!same_vm_mapping(&a->mappings[i], &b->mappings[i])) {
            return false;
        }
    }
    return true;
}

static bool same_kernel_pm(
    const struct micros_pm_control_state *a, const struct micros_pm_control_state *b
)
{
    return (
        a->initialization_magic == b->initialization_magic
        && a->service_id == b->service_id
        && a->endpoint == b->endpoint
        && a->profile_id == b->profile_id
        && a->reserved == b->reserved
        && SAME_HANDLE(a->process, b->process)
        && SAME_HANDLE(a->thread, b->thread)
        && b->last_transaction >= a->last_transaction
        && b->last_prepared_token >= a->last_prepared_token
        && b->last_exit_token >= a->last_exit_token
        && a->reservation_origin < MICROS_PROCESS_CAPACITY
        && b->reservation_origin < MICROS_PROCESS_CAPACITY
        && a->active_transaction == b->active_transaction
        && SAME_HANDLE(a->reserved_process, b->reserved_process)
        && a->prepared.token == b->prepared.token
        && a->prepared.reservation_token == b->prepared.reservation_token
        && a->prepared.load_token == b->prepared.load_token
        && a->prepared.mapping_generation == b->prepared.mapping_generation
        && a->prepared.initial_sstatus == b->prepared.initial_sstatus
        && SAME_HANDLE(a->prepared.process, b->prepared.process)
        && SAME_HANDLE(a->prepared.thread, b->prepared.thread)
        && SAME_HANDLE(a->prepared.hart, b->prepared.hart)
        && a->prepared.endpoint == b->prepared.endpoint
        && a->prepared.fork_parent_endpoint == b->prepared.fork_parent_endpoint
        && a->exit.phase == b->exit.phase
        && a->exit.reserved == b->exit.reserved
        && a->exit.token == b->exit.token
        && a->exit.load_token == b->exit.load_token
        && a->exit.mapping_generation == b->exit.mapping_generation
        && SAME_HANDLE(a->exit.process, b->exit.process)
        && SAME_HANDLE(a->exit.thread, b->exit.thread)
        && a->exit.endpoint == b->exit.endpoint
        && a->exit.reserved_tail == b->exit.reserved_tail
        && a->exec.phase == b->exec.phase
        && a->exec.caller_endpoint == b->exec.caller_endpoint
        && SAME_HANDLE(a->exec.caller, b->exec.caller)
        && SAME_HANDLE(a->exec.caller_thread, b->exec.caller_thread)
        && a->exec.old_load_token == b->exec.old_load_token
        && a->exec.old_mapping_generation == b->exec.old_mapping_generation
        && a->exec.staging_load_token == b->exec.staging_load_token
        && a->exec.staging_mapping_generation == b->exec.staging_mapping_generation
        && a->exec.final_load_token == b->exec.final_load_token
    );
}

bool micros_elf_spawn_same_kernel_resources(
    const struct micros_elf_spawn_kernel_resources *baseline,
    const struct micros_elf_spawn_kernel_resources *current
)
{
    return (
        baseline != NULL && current != NULL
        && same_objects(&baseline->objects, &current->objects)
        && SAME(&baseline->endpoints, &current->endpoints, initialization_magic)
        && SAME(&baseline->endpoints, &current->endpoints, profile_count)
        && current->endpoints.last_reply_token >= baseline->endpoints.last_reply_token
        && SAME(&baseline->endpoints, &current->endpoints, profiles)
        && same_endpoints(
            &baseline->objects, &current->objects,
            baseline->endpoints.endpoints, current->endpoints.endpoints
        )
        && same_grants(&baseline->grants, &current->grants)
        && SAME(baseline, current, allocator)
        && same_frame_owners(
            &baseline->objects, &current->objects, &baseline->ownership, &current->ownership
        )
        && same_kernel_vm(&baseline->vm, &current->vm)
        && same_kernel_pm(&baseline->pm, &current->pm)
        && baseline->table_count <= MICROS_ELF_SPAWN_TABLE_CAPACITY
        && baseline->table_count == current->table_count
        && baseline->reserved == current->reserved
        && micros_elf_spawn_resource_bytes_equal(
            baseline->tables, current->tables,
            baseline->table_count * sizeof(baseline->tables[0])
        )
    );
}

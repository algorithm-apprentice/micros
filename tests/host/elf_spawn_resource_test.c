#include "tests/host/elf_spawn_fixture_test_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "tests/qemu/elf_spawn_resources.h"

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #condition); \
            return false; \
        } \
    } while (0)

static struct {
    struct micros_elf_spawn_resources baseline;
    struct micros_elf_spawn_resources current;
} resource_context;

static inline micros_grant_t grant_tok(uint32_t gen, size_t slot)
{
    return (gen << MICROS_GRANT_SLOT_BITS) | (uint32_t)slot;
}

static void reset_resources(void)
{
    struct micros_elf_spawn_resources *baseline = &resource_context.baseline;
    struct micros_kernel_objects *objects = &baseline->kernel.objects;
    struct micros_pm_process_record *init = &baseline->services.pm.records[0];

    memset(&resource_context, 0, sizeof(resource_context));
    objects->live_process_count = 1;
    objects->live_thread_count = 1;
    objects->processes[6].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    objects->processes[6].generation = 1;
    objects->processes[6].primary_endpoint = UINT32_C(0x1006);
    objects->processes[6].privilege_profile = MICROS_PRIVILEGE_PROFILE_APPLICATION;
    objects->processes[6].address_space_root = UINT64_C(0x90000000);
    objects->threads[0].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    objects->threads[0].generation = 1;
    objects->threads[0].owner = (struct micros_process_handle){6, 1};
    objects->threads[0].context_attached = true;
    objects->threads[0].scheduler_assigned = true;
    objects->threads[0].ready_linked = true;
    baseline->kernel.ownership.managed_frame_count = 64;
    baseline->kernel.ownership.owners[1].kind = MICROS_FRAME_OWNER_KERNEL_RETAINED;
    baseline->kernel.allocator.allocated_bitmap[0] = 2;
    baseline->kernel.pm.last_transaction = 1;
    baseline->kernel.pm.reservation_origin = 7;
    baseline->kernel.pm.last_prepared_token = 1;
    baseline->kernel.vm.last_load_token = 1;
    baseline->kernel.vm.last_mapping_generation = 1;
    baseline->kernel.grants.free_head = grant_tok(1, 0);
    for (size_t slot = 0; slot < MICROS_GRANT_CAPACITY; ++slot) {
        struct micros_grant_record *record = &baseline->kernel.grants.grants[slot];

        record->generation = 1;
        record->free_next = slot == MICROS_GRANT_CAPACITY - 1
            ? MICROS_GRANT_NONE
            : grant_tok(1, slot + 1);
        record->grantor_link = (struct micros_grant_link){MICROS_GRANT_NONE, MICROS_GRANT_NONE};
        record->grantee_link = record->grantor_link;
    }
    for (size_t slot = 0; slot < MICROS_PROCESS_CAPACITY; ++slot) {
        baseline->kernel.grants.participants[slot] =
            (struct micros_grant_endpoint_index){MICROS_ENDPOINT_NONE, MICROS_GRANT_NONE};
    }
    baseline->kernel.table_count = 1;
    baseline->kernel.tables[0].physical_address = UINT64_C(0x90000000);
    baseline->kernel.tables[0].entries[0] = UINT64_C(0x20000001);
    init->state = MICROS_PM_PROCESS_RUNNING;
    init->generation = 1;
    init->pid = 1;
    init->reaper = true;
    init->endpoint = UINT32_C(0x1006);
    baseline->services.pm.last_pid = 1;
    baseline->services.pm.allocation_origin = 1;
    baseline->services.pm.endpoint_owners[6] = 1;
    baseline->services.coordinator.last_spawn_token = 1;
    baseline->services.vm.phase = MICROS_VM_LOADER_IDLE;
    baseline->services.vm.boot_summary.managed_frame_count = 8;
    baseline->services.vm.free_bitmap[0] = UINT64_C(0xfe);
    baseline->services.vm.allocation_origin = 8;
    baseline->services.boot_info.header.managed_frame_count = 8;
    baseline->services.boot_info.frame_states[0] = MICROS_VM_LOCAL_FRAME_KERNEL;
    for (size_t index = 1; index < 8; ++index) {
        baseline->services.boot_info.frame_states[index] = MICROS_VM_LOCAL_FRAME_FREE;
    }
    baseline->services.vfs.processes[0].state = MICROS_VFS_PROCESS_ACTIVE;
    baseline->services.vfs.processes[0].endpoint = init->endpoint;
    baseline->services.vfs.open_files[0].state = MICROS_VFS_OPEN_FILE_ACTIVE;
    baseline->services.vfs.open_files[0].reference_count = 3;
    baseline->services.vfs.vnodes[0].state = MICROS_VFS_VNODE_ACTIVE;
    baseline->services.vfs.vnodes[0].local_reference_count = 2;
    baseline->services.ramfs.nodes[0].live = true;
    baseline->services.ramfs.nodes[0].reference_count = 1;
    baseline->services.tty.owned = true;
    resource_context.current = *baseline;
}

static bool corrupt_grants_are_rejected(void)
{
    const struct micros_elf_spawn_kernel_resources *baseline = &resource_context.baseline.kernel;
    const struct micros_elf_spawn_kernel_resources *current = &resource_context.current.kernel;

    return !micros_elf_spawn_same_kernel_resources(baseline, current)
        && !micros_elf_spawn_same_kernel_resources(current, baseline)
        && !micros_elf_spawn_same_kernel_resources(current, current);
}

static bool test_quiescent_grant_history(void)
{
    const struct micros_elf_spawn_kernel_resources *baseline = &resource_context.baseline.kernel;
    struct micros_elf_spawn_kernel_resources *current = &resource_context.current.kernel;

    reset_resources();
    /* Allocate 0/1, then retire 0/1: the valid free stack becomes 1/0/2/... . */
    current->grants.grants[0].generation = 2;
    current->grants.grants[1].generation = 2;
    current->grants.free_head = grant_tok(2, 1);
    current->grants.grants[1].free_next = grant_tok(2, 0);
    current->grants.grants[0].free_next = grant_tok(1, 2);
    CHECK(micros_elf_spawn_same_kernel_resources(baseline, current));
    CHECK(!micros_elf_spawn_same_kernel_resources(current, baseline));
    reset_resources();
    current->grants.initialization_magic++;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    return true;
}

static bool test_corrupt_quiescent_grants(void)
{
    static const size_t dirty_offsets[] = {
        offsetof(struct micros_grant_record, grantor_link.previous),
        offsetof(struct micros_grant_record, grantor_link.next),
        offsetof(struct micros_grant_record, grantee_link.previous),
        offsetof(struct micros_grant_record, grantee_link.next),
        offsetof(struct micros_grant_record, grantor.slot),
        offsetof(struct micros_grant_record, grantor.generation),
        offsetof(struct micros_grant_record, grantor_endpoint),
        offsetof(struct micros_grant_record, grantee_endpoint),
        offsetof(struct micros_grant_record, base),
        offsetof(struct micros_grant_record, length),
        offsetof(struct micros_grant_record, permissions),
        sizeof(struct micros_grant_record) - 1,
    };
    struct micros_grant_registry *grants = &resource_context.current.kernel.grants;
    uint8_t *record = (uint8_t *)&grants->grants[0];

    for (size_t index = 0; index < sizeof(dirty_offsets) / sizeof(dirty_offsets[0]); ++index) {
        reset_resources();
        record[dirty_offsets[index]] ^= 1;
        CHECK(corrupt_grants_are_rejected());
    }
    reset_resources();
    grants->active_count = 1;
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    grants->grants[0].state = MICROS_GRANT_SLOT_ACTIVE;
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    grants->grants[0].state = (enum micros_grant_slot_state)3;
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    grants->grants[0].generation = 0;
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    grants->grants[0].generation = MICROS_GRANT_GENERATION_MAX + 1;
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    grants->grants[MICROS_GRANT_CAPACITY - 1].generation = MICROS_GRANT_GENERATION_MAX;
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    grants->free_head = MICROS_GRANT_NONE;
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    grants->grants[0].free_next = grant_tok(2, 1);
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    grants->grants[0].free_next = grant_tok(1, 2);
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    grants->grants[2].free_next = grant_tok(1, 1);
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    grants->participants[3].endpoint = UINT32_C(0x1003);
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    grants->participants[3].head = grant_tok(1, 0);
    CHECK(corrupt_grants_are_rejected());
    return true;
}

static bool test_quarantined_grant_resources(void)
{
    const size_t last = MICROS_GRANT_CAPACITY - 1;
    const struct micros_elf_spawn_kernel_resources *baseline = &resource_context.baseline.kernel;
    struct micros_elf_spawn_kernel_resources *current = &resource_context.current.kernel;
    struct micros_grant_record *record = &current->grants.grants[last];

    reset_resources();
    record->state = MICROS_GRANT_SLOT_QUARANTINED;
    record->generation = MICROS_GRANT_GENERATION_MAX - 1;
    current->grants.grants[last - 1].free_next = MICROS_GRANT_NONE;
    CHECK(micros_elf_spawn_same_kernel_resources(current, current));
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    resource_context.baseline.kernel.grants = current->grants;
    CHECK(micros_elf_spawn_same_kernel_resources(baseline, current));
    record->generation = MICROS_GRANT_GENERATION_MAX;
    CHECK(micros_elf_spawn_same_kernel_resources(current, current));
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    record->generation = 1;
    CHECK(corrupt_grants_are_rejected());
    record->generation = MICROS_GRANT_GENERATION_MAX - 1;
    record->free_next = grant_tok(1, 0);
    CHECK(corrupt_grants_are_rejected());
    record->free_next = MICROS_GRANT_NONE;
    current->grants.grants[last - 1].free_next =
        ((MICROS_GRANT_GENERATION_MAX - 1) << MICROS_GRANT_SLOT_BITS) | (uint32_t)last;
    CHECK(corrupt_grants_are_rejected());
    reset_resources();
    current->grants.free_head = MICROS_GRANT_NONE;
    for (size_t slot = 0; slot < MICROS_GRANT_CAPACITY; ++slot) {
        current->grants.grants[slot].state = MICROS_GRANT_SLOT_QUARANTINED;
        current->grants.grants[slot].generation = MICROS_GRANT_GENERATION_MAX;
        current->grants.grants[slot].free_next = MICROS_GRANT_NONE;
    }
    CHECK(micros_elf_spawn_same_kernel_resources(current, current));
    return true;
}

bool test_elf_spawn_kernel_resource_oracle(void)
{
    struct micros_elf_spawn_kernel_resources *current = &resource_context.current.kernel;
    const struct micros_elf_spawn_kernel_resources *baseline = &resource_context.baseline.kernel;

    CHECK(test_quiescent_grant_history());
    CHECK(test_corrupt_quiescent_grants());
    CHECK(test_quarantined_grant_resources());
    reset_resources();
    CHECK(micros_elf_spawn_same_kernel_resources(baseline, current));
    current->pm.reservation_origin = 63;
    CHECK(micros_elf_spawn_same_kernel_resources(baseline, current));
    current->pm.reservation_origin = 64;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current)
          && !micros_elf_spawn_same_kernel_resources(current, baseline)
          && !micros_elf_spawn_same_kernel_resources(current, current));
    reset_resources();
    current->objects.processes[6].generation++;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->objects.processes[9].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->objects.threads[0].ipc_reply_token = 17;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->objects.threads[0].ipc_reply_phase = MICROS_IPC_REPLY_PHASE_RETURNED;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->objects.threads[0].ipc_request_receiver = (struct micros_thread_handle){7, 3};
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->endpoints.endpoints[6].pending_kernel_events = 1;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->endpoints.profiles[1].operations = MICROS_PRIVILEGE_OPERATION_SEND;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->grants.grants[0].state = MICROS_GRANT_SLOT_ACTIVE;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->grants.free_head = grant_tok(2, 0);
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->grants.participants[0] =
        (struct micros_grant_endpoint_index){UINT32_C(0x1000), grant_tok(1, 0)};
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->grants.grants[0].free_next = grant_tok(1, 0);
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->ownership.owners[1].slot = 7;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->allocator.allocated_bitmap[0] ^= 4;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->pm.active_transaction = 8;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    reset_resources();
    current->tables[0].entries[5] ^= 1;
    CHECK(!micros_elf_spawn_same_kernel_resources(baseline, current));
    return true;
}

bool test_elf_spawn_service_resource_oracle(void)
{
    struct micros_elf_spawn_service_resources *current = &resource_context.current.services;
    const struct micros_elf_spawn_service_resources *baseline = &resource_context.baseline.services;

    reset_resources();
    CHECK(micros_elf_spawn_same_service_resources(baseline, current));
    current->pm.allocation_origin = 63;
    CHECK(micros_elf_spawn_same_service_resources(baseline, current));
    current->pm.allocation_origin = 64;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current)
          && !micros_elf_spawn_same_service_resources(current, baseline)
          && !micros_elf_spawn_same_service_resources(current, current));
    reset_resources();
    current->pm.endpoint_owners[6] = 0;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->pm.endpoint_owners[7] = 2;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->pm.spawning = (struct micros_pm_process_handle){1, 0, 1};
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->vm.allocation_origin = 2;
    current->vm.free_page_cache_count = 2;
    current->vm.free_page_cache[0] = 3;
    current->vm.free_page_cache[1] = 5;
    current->vm.free_page_cache[19] = UINT32_MAX;
    CHECK(micros_elf_spawn_same_service_resources(baseline, current));
    current->vm.free_page_cache_count = 21;
    CHECK(!micros_elf_spawn_same_service_resources(current, current));
    current->vm.free_page_cache_count = 2;
    current->vm.allocation_origin = 9;
    CHECK(!micros_elf_spawn_same_service_resources(current, current));
    current->vm.allocation_origin = 2;
    current->vm.free_page_cache[1] = 8;
    CHECK(!micros_elf_spawn_same_service_resources(current, current));
    current->vm.free_page_cache[1] = 0;
    CHECK(!micros_elf_spawn_same_service_resources(current, current));
    current->vm.free_page_cache[1] = 5;
    current->vm.free_bitmap[0] ^= UINT64_C(1) << 5;
    CHECK(!micros_elf_spawn_same_service_resources(current, current));
    reset_resources();
    current->vm.free_bitmap[0] ^= UINT64_C(1) << 6;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->pm.records[1].state = MICROS_PM_PROCESS_ZOMBIE;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->coordinator.spawn_pending = true;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->vm.mapping_records[7].phase = MICROS_VM_MAPPING_RECORD_ACTIVE;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->vfs.processes[0].descriptors[1] = 2;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->vfs.open_files[0].reference_count++;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->vfs.vnodes[0].backend_reference_count++;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->vfs.backend_page_owner = MICROS_VFS_PAGE_SYNCHRONOUS;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->ramfs.nodes[0].reference_count++;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    reset_resources();
    current->tty.pending_write.active = true;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current)
          && !micros_elf_spawn_same_service_resources(current, current));
    reset_resources();
    current->tty.pending_write.grant = 17;
    CHECK(!micros_elf_spawn_same_service_resources(current, current));
    reset_resources();
    current->uart.output_count = 1;
    current->uart.output_head = 1;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current)
          && !micros_elf_spawn_same_service_resources(current, current));
    reset_resources();
    current->uart.output_head = 1;
    CHECK(!micros_elf_spawn_same_service_resources(current, current));
    reset_resources();
    current->uart.output_head = MICROS_TTY_UART_OUTPUT_CAPACITY;
    current->uart.output_tail = MICROS_TTY_UART_OUTPUT_CAPACITY;
    CHECK(!micros_elf_spawn_same_service_resources(current, current));
    reset_resources();
    current->uart.interrupt_enable |= UINT8_C(0x02);
    CHECK(!micros_elf_spawn_same_service_resources(current, current));
    reset_resources();
    current->tty.pending_read.active = true;
    CHECK(!micros_elf_spawn_same_service_resources(baseline, current));
    return true;
}

bool test_elf_spawn_resource_counter_and_inactive_byte_policy(void)
{
    struct micros_elf_spawn_resources *current = &resource_context.current;
    const struct micros_elf_spawn_resources *baseline = &resource_context.baseline;

    reset_resources();
    current->kernel.objects.processes[9].generation++;
    current->kernel.objects.threads[9].generation++;
    current->kernel.grants.grants[0].generation++;
    current->kernel.grants.free_head = grant_tok(2, 0);
    current->kernel.grants.grants[1].generation++;
    current->kernel.grants.grants[0].free_next = grant_tok(2, 1);
    current->kernel.endpoints.last_reply_token++;
    current->kernel.pm.last_transaction++;
    current->kernel.pm.reservation_origin = 11;
    current->kernel.pm.last_prepared_token++;
    current->kernel.pm.last_exit_token++;
    current->kernel.vm.last_load_token++;
    current->kernel.vm.last_mapping_generation++;
    current->kernel.objects.threads[0].remaining_counter_ticks++;
    current->kernel.objects.threads[0].user_context.sepc = UINT64_C(0x40000080);
    current->services.pm.last_pid = 3;
    current->services.pm.allocation_origin = 3;
    current->services.pm.records[1].generation++;
    current->services.coordinator.last_spawn_token = 3;
    current->services.coordinator.request_bytes[0] = 5;
    current->services.vfs.next_tty_request_id++;
    current->services.vfs.last_image_token++;
    current->services.vfs.last_descriptor_token++;
    current->services.vfs.client_page[0] = 9;
    current->services.vfs.backend_page[0] = 10;
    current->services.ramfs.scratch[0] = 11;
    current->services.tty.terminal.read_staging[0] = 12;
    current->services.uart.output[0] = 13;
    current->services.uart.output_head = 7;
    current->services.uart.output_tail = 7;
    CHECK(micros_elf_spawn_same_kernel_resources(&baseline->kernel, &current->kernel));
    CHECK(micros_elf_spawn_same_service_resources(&baseline->services, &current->services));

    /* ADR-0254: generation rotation on reincarnated NET/SCHED services is accepted strictly
     * when process, thread, endpoint, frame-ownership, and VFS net_endpoint stay consistent;
     * generation regression or rotation on non-reincarnatable profiles is rejected. */
    reset_resources();
    {
        struct micros_elf_spawn_resources *base = &resource_context.baseline;
        struct micros_elf_spawn_resources *cur = &resource_context.current;

        base->kernel.objects.processes[7].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
        base->kernel.objects.processes[7].generation = 1;
        base->kernel.objects.processes[7].primary_endpoint =
            (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 7U;
        base->kernel.objects.processes[7].privilege_profile = MICROS_PRIVILEGE_PROFILE_NET;
        base->kernel.objects.processes[7].sole_thread = (struct micros_thread_handle){7, 1};
        base->kernel.objects.threads[7].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
        base->kernel.objects.threads[7].generation = 1;
        base->kernel.objects.threads[7].owner = (struct micros_process_handle){7, 1};
        base->kernel.endpoints.endpoints[7].state = MICROS_ENDPOINT_STATE_ACTIVE;
        base->kernel.endpoints.endpoints[7].owner = (struct micros_process_handle){7, 1};
        base->kernel.endpoints.endpoints[7].value =
            (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 7U;
        base->kernel.endpoints.endpoints[7].receiver_head = (struct micros_thread_handle){7, 1};
        base->kernel.endpoints.endpoints[7].receiver_tail = (struct micros_thread_handle){7, 1};
        base->kernel.ownership.owners[2] = (struct micros_frame_owner){
            .generation = 1, .slot = 7, .kind = MICROS_FRAME_OWNER_PROCESS_USER, .reserved = 0
        };
        base->services.vfs.net_endpoint = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) | 7U;
        *cur = *base;

        cur->kernel.objects.processes[7].generation = 3;
        cur->kernel.objects.processes[7].primary_endpoint =
            (UINT32_C(3) << MICROS_ENDPOINT_SLOT_BITS) | 7U;
        cur->kernel.objects.processes[7].sole_thread.generation = 3;
        cur->kernel.objects.threads[7].generation = 3;
        cur->kernel.objects.threads[7].owner.generation = 3;
        cur->kernel.endpoints.endpoints[7].owner.generation = 3;
        cur->kernel.endpoints.endpoints[7].value =
            (UINT32_C(3) << MICROS_ENDPOINT_SLOT_BITS) | 7U;
        cur->kernel.endpoints.endpoints[7].receiver_head.generation = 3;
        cur->kernel.endpoints.endpoints[7].receiver_tail.generation = 3;
        cur->kernel.ownership.owners[2].generation = 3;
        cur->services.vfs.net_endpoint = (UINT32_C(3) << MICROS_ENDPOINT_SLOT_BITS) | 7U;
        CHECK(micros_elf_spawn_same_kernel_resources(&base->kernel, &cur->kernel));
        CHECK(micros_elf_spawn_same_service_resources(&base->services, &cur->services));
        /* Generation regression (cur -> base) must be rejected. */
        CHECK(!micros_elf_spawn_same_kernel_resources(&cur->kernel, &base->kernel));
        CHECK(!micros_elf_spawn_same_service_resources(&cur->services, &base->services));
        /* Stale frame owner generation mismatch must be rejected. */
        cur->kernel.ownership.owners[2].generation = 2;
        CHECK(!micros_elf_spawn_same_kernel_resources(&base->kernel, &cur->kernel));
        cur->kernel.ownership.owners[2].generation = 3;
        /* Rotation on a non-reincarnatable process (slot 6 APPLICATION) must be rejected. */
        cur->kernel.objects.processes[6].generation = 2;
        CHECK(!micros_elf_spawn_same_kernel_resources(&base->kernel, &cur->kernel));
    }
    return true;
}

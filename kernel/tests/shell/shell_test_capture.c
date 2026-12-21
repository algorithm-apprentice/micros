#include "kernel/tests/shell/shell_test_internal.h"

#include "kernel/pm/pm_control_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/bootstrap_memory.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/grant_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"

static bool init_shell_frame_address(
    const struct frame_ownership *ledger,
    uint64_t frame,
    uint64_t *address
)
{
    size_t index;

    for (index = 0; index < ledger->managed_range_count; ++index) {
        const struct frame_range_snapshot *range =
            &ledger->managed_ranges[index];

        if (
            frame >= range->bitmap_offset
            && frame - range->bitmap_offset < range->frame_count
        ) {
            *address = range->base
                + (frame - range->bitmap_offset)
                    * FRAME_SIZE;
            return true;
        }
    }
    return false;
}

static bool init_shell_capture_page_tables(
    struct elf_spawn_kernel_resources *snapshot
)
{
    const struct frame_ownership *ledger =
        &snapshot->ownership;
    uint64_t frame;

    snapshot->table_count = 0;
    snapshot->reserved = 0;
    for (frame = 0; frame < ledger->managed_frame_count; ++frame) {
        if (
            ledger->owners[frame].kind
                == FRAME_OWNER_PROCESS_PAGE_TABLE
        ) {
            struct elf_spawn_page_table *table;
            uint64_t address;

            if (
                snapshot->table_count
                    == ELF_SPAWN_TABLE_CAPACITY
                || !init_shell_frame_address(
                    ledger,
                    frame,
                    &address
                )
            ) {
                return false;
            }
            table = &snapshot->tables[snapshot->table_count++];
            table->physical_address = address;
            elf_spawn_resource_copy(
                table->entries,
                phys_to_virt_const(address),
                FRAME_SIZE
            );
        }
    }
    return true;
}

bool init_shell_test_capture_kernel(
    struct elf_spawn_kernel_resources *snapshot
)
{
    const struct kernel_objects *objects =
        kernel_object_runtime_registry();
    const struct endpoint_registry *endpoints =
        ipc_runtime_registry();
    const struct grant_registry *grants =
        grant_runtime_registry();
    const struct frame_allocator *allocator =
        bootstrap_frame_allocator();
    const struct frame_ownership *ownership =
        frame_ownership_runtime_ledger();
    const struct vm_handoff_state *vm =
        vm_handoff_runtime_state();
    const struct pm_control_state *pm =
        pm_control_runtime_state();

    if (
        snapshot == NULL
        || objects == NULL
        || endpoints == NULL
        || grants == NULL
        || allocator == NULL
        || ownership == NULL
        || vm == NULL
        || pm == NULL
    ) {
        return false;
    }
    elf_spawn_resource_copy(
        &snapshot->objects,
        objects,
        sizeof(*objects)
    );
    elf_spawn_resource_copy(
        &snapshot->endpoints,
        endpoints,
        sizeof(*endpoints)
    );
    elf_spawn_resource_copy(
        &snapshot->grants,
        grants,
        sizeof(*grants)
    );
    elf_spawn_resource_copy(
        &snapshot->allocator,
        allocator,
        sizeof(*allocator)
    );
    if (ownership->managed_frame_count > FRAME_ALLOCATOR_MAX_MANAGED_FRAMES) {
        return false;
    }
    elf_spawn_resource_copy(
        &snapshot->ownership,
        ownership,
        offsetof(struct frame_ownership, owners)
    );
    elf_spawn_resource_copy(
        snapshot->ownership.owners,
        ownership->owners,
        (size_t)ownership->managed_frame_count * sizeof(ownership->owners[0])
    );
    elf_spawn_resource_copy(
        snapshot->ownership.handoff_targets,
        ownership->handoff_targets,
        (size_t)ownership->managed_frame_count * sizeof(ownership->handoff_targets[0])
    );
    elf_spawn_resource_copy(
        snapshot->ownership.process_frames,
        ownership->process_frames,
        sizeof(ownership->process_frames)
    );
    elf_spawn_resource_copy(
        &snapshot->vm,
        vm,
        sizeof(*vm)
    );
    elf_spawn_resource_copy(
        &snapshot->pm,
        pm,
        sizeof(*pm)
    );
    return init_shell_capture_page_tables(snapshot);
}

#include "kernel/tests/shell/shell_test_internal.h"

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "kernel/platform/plic.h"
#include "kernel/pm/pm_control_runtime.h"
#include "kernel/tty/tty_handoff_runtime.h"
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/grant_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"

bool init_shell_test_read_process(
    struct micros_process_handle process,
    uint64_t address,
    void *destination,
    size_t size,
    uint32_t required
)
{
    uint8_t *output = destination;
    size_t offset = 0;

    if (
        destination == NULL
        || address < MICROS_USER_VIRTUAL_BASE
        || address >= MICROS_USER_VIRTUAL_END
        || size > MICROS_USER_VIRTUAL_END - address
    ) {
        return false;
    }
    while (offset < size) {
        uint64_t physical;
        uint32_t permissions;
        size_t contiguous;
        size_t chunk;

        if (
            micros_user_address_space_translate(
                process,
                address + offset,
                &physical,
                &permissions,
                &contiguous
            ) != MICROS_USER_ADDRESS_SPACE_OK
            || contiguous == 0
            || (permissions & required) != required
        ) {
            return false;
        }
        chunk = size - offset < contiguous
            ? size - offset : contiguous;
        micros_elf_spawn_resource_copy(
            output + offset,
            micros_phys_to_virt_const(physical),
            chunk
        );
        offset += chunk;
    }
    return true;
}

bool init_shell_test_current_process(
    struct micros_process_handle *process,
    micros_endpoint_t *endpoint
)
{
    const struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_registry();
    const struct micros_thread *thread;
    const struct micros_process *resolved;
    struct micros_thread_handle current;

    if (
        process == NULL
        || endpoint == NULL
        || objects == NULL
        || micros_hart_current_thread(
            objects,
            micros_kernel_object_runtime_current_hart_handle(),
            &current
        ) != MICROS_KERNEL_OBJECT_OK
        || micros_thread_resolve(
            objects,
            current,
            &thread
        ) != MICROS_KERNEL_OBJECT_OK
        || micros_process_resolve(
            objects,
            thread->owner,
            &resolved
        ) != MICROS_KERNEL_OBJECT_OK
        || resolved->privilege_profile
            != MICROS_PRIVILEGE_PROFILE_APPLICATION
    ) {
        return false;
    }
    *process = thread->owner;
    *endpoint = resolved->primary_endpoint;
    return true;
}

static bool init_shell_live_roots_valid(
    const struct micros_kernel_objects *objects
)
{
    size_t index;

    for (index = 0; index < MICROS_PROCESS_CAPACITY; ++index) {
        const struct micros_process *process =
            &objects->processes[index];
        struct micros_process_handle handle = {
            (uint16_t)index,
            process->generation,
        };

        if (
            process->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && micros_user_address_space_validate(handle)
                != MICROS_USER_ADDRESS_SPACE_OK
        ) {
            return false;
        }
    }
    for (index = 0; index < MICROS_THREAD_CAPACITY; ++index) {
        const struct micros_thread *thread =
            &objects->threads[index];
        struct micros_ipc_message ignored;

        if (
            thread->slot_state == MICROS_KERNEL_OBJECT_SLOT_LIVE
            && thread->ipc_receive_buffer != 0
            && !init_shell_test_read_process(
                thread->owner,
                thread->ipc_receive_buffer,
                &ignored,
                sizeof(ignored),
                MICROS_SV39_PERMISSION_READ
                    | MICROS_SV39_PERMISSION_WRITE
            )
        ) {
            return false;
        }
    }
#ifdef MICROS_BUILD_FORK_TEST
    /* Regression check: validating live process slot 0 succeeds while a live
     * VM_SHARED frame's refcount (owner.generation) collides with slot 0's generation. */
    {
        const struct micros_frame_ownership *ledger = micros_frame_ownership_runtime_ledger();
        const struct micros_process *slot0 = &objects->processes[0];
        struct micros_process_handle handle0 = {0, slot0->generation};
        uint64_t free_physical = 0;
        uint64_t shared_index = 0;
        bool promoted = false;
        size_t range_index;

        if (
            ledger == NULL
            || ledger->allocator == NULL
            || slot0->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
            || slot0->generation == 0
        ) {
            return false;
        }
        for (
            range_index = 0;
            range_index < ledger->allocator->managed_range_count && free_physical == 0;
            ++range_index
        ) {
            const struct micros_managed_frame_range *range =
                &ledger->allocator->managed_ranges[range_index];
            uint64_t offset;

            for (offset = 0; offset < range->frame_count; ++offset) {
                if (ledger->owners[range->bitmap_offset + offset].kind == MICROS_FRAME_OWNER_FREE) {
                    free_physical = range->base + offset * MICROS_FRAME_SIZE;
                    break;
                }
            }
        }
        if (
            free_physical == 0
            || micros_frame_ownership_runtime_dynamic_page_preflight(
                handle0, free_physical, MICROS_FRAME_OWNER_FREE,
                MICROS_FRAME_OWNER_VM_WIRED, &shared_index
            ) != MICROS_FRAME_OWNERSHIP_OK
        ) {
            return false;
        }
        micros_frame_ownership_runtime_dynamic_page_commit(
            handle0, shared_index, MICROS_FRAME_OWNER_FREE, MICROS_FRAME_OWNER_VM_WIRED
        );
        if (
            micros_frame_ownership_runtime_shared_share_preflight(
                handle0, free_physical, true, &shared_index, &promoted
            ) != MICROS_FRAME_OWNERSHIP_OK
            || !promoted
        ) {
            return false;
        }
        micros_frame_ownership_runtime_shared_share_commit(shared_index, true, true);
        if (handle0.generation == 1) {
            if (
                micros_frame_ownership_runtime_shared_release_preflight(
                    free_physical, &shared_index
                ) != MICROS_FRAME_OWNERSHIP_OK
            ) {
                return false;
            }
            micros_frame_ownership_runtime_shared_release_commit(shared_index);
        } else {
            uint32_t extra;

            for (extra = 2; extra < handle0.generation; ++extra) {
                if (
                    micros_frame_ownership_runtime_shared_share_preflight(
                        handle0, free_physical, true, &shared_index, &promoted
                    ) != MICROS_FRAME_OWNERSHIP_OK
                    || promoted
                ) {
                    return false;
                }
                micros_frame_ownership_runtime_shared_share_commit(shared_index, false, true);
            }
        }
        if (
            ledger->owners[shared_index].kind != MICROS_FRAME_OWNER_VM_SHARED
            || ledger->owners[shared_index].slot != handle0.slot
            || ledger->owners[shared_index].generation != handle0.generation
            || micros_frame_ownership_runtime_validate(objects) != MICROS_FRAME_OWNERSHIP_OK
            || micros_user_address_space_validate(handle0) != MICROS_USER_ADDRESS_SPACE_OK
        ) {
            return false;
        }
        {
            uint32_t release_count;

            for (release_count = 0; release_count < handle0.generation; ++release_count) {
                if (
                    micros_frame_ownership_runtime_shared_release_preflight(
                        free_physical, &shared_index
                    ) != MICROS_FRAME_OWNERSHIP_OK
                ) {
                    return false;
                }
                micros_frame_ownership_runtime_shared_release_commit(shared_index);
            }
        }
        if (
            ledger->owners[shared_index].kind != MICROS_FRAME_OWNER_FREE
            || micros_frame_ownership_runtime_validate(objects) != MICROS_FRAME_OWNERSHIP_OK
        ) {
            return false;
        }
    }
#endif
    return true;
}

bool init_shell_test_runtime_valid(void)
{
    const struct micros_bootstrap_control_state *bootstrap =
        micros_bootstrap_runtime_state();
    const struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_registry();
    const struct micros_endpoint_registry *endpoints =
        micros_ipc_runtime_registry();
    const struct micros_tty_handoff_runtime_state *tty =
        micros_tty_handoff_runtime_state();
    size_t index;

    if (
        bootstrap == NULL
        || objects == NULL
        || endpoints == NULL
        || tty == NULL
        || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        || bootstrap->entry_count
            != MICROS_INIT_SHELL_SERVICE_COUNT
        || micros_bootstrap_runtime_validate()
            != MICROS_BOOTSTRAP_OK
        || micros_kernel_object_runtime_validate()
            != MICROS_KERNEL_OBJECT_OK
        || micros_ipc_runtime_validate() != MICROS_ENDPOINT_OK
        || micros_grant_runtime_validate() != MICROS_GRANT_OK
        || micros_frame_ownership_runtime_validate(objects)
            != MICROS_FRAME_OWNERSHIP_OK
        || micros_vm_handoff_runtime_validate(
            bootstrap,
            endpoints,
            objects
        ) != MICROS_VM_HANDOFF_OK
        || micros_pm_control_runtime_validate(
            bootstrap,
            endpoints,
            objects
        ) != MICROS_PM_CONTROL_OK
        || micros_tty_handoff_runtime_validate(
            bootstrap,
            endpoints,
            objects
        ) != MICROS_TTY_HANDOFF_OK
        || tty->handoff.console_phase != MICROS_TTY_CONSOLE_OWNED
        || tty->handoff.route_phase != MICROS_TTY_ROUTE_IDLE
        || tty->handoff.claimed_source != 0
        || tty->handoff.deadline_armed
        || !uart_console_handoff_is_active()
        || !riscv_external_interrupt_is_enabled()
        || !micros_plic_validate(MICROS_PLIC_ENABLED)
        || !init_shell_live_roots_valid(objects)
    ) {
        return false;
    }
    for (index = 0; index < bootstrap->entry_count; ++index) {
        if (
            bootstrap->transitions.entries[index].state
                != MICROS_BOOTSTRAP_SERVICE_READY
        ) {
            return false;
        }
    }
    return true;
}

#include "kernel/tests/shell/shell_test_internal.h"

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/platform.h"
#include "kernel/boot/bootstrap_control_internal.h"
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
#include "micros/user_execution.h"

bool init_shell_test_read_process(
    struct process_handle process,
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
        || address < USER_VIRTUAL_BASE
        || address >= USER_VIRTUAL_END
        || size > USER_VIRTUAL_END - address
    ) {
        return false;
    }
    while (offset < size) {
        uint64_t physical;
        uint32_t permissions;
        size_t contiguous;
        size_t chunk;

        if (
            user_address_space_translate(
                process,
                address + offset,
                &physical,
                &permissions,
                &contiguous
            ) != USER_ADDRESS_SPACE_OK
            || contiguous == 0
            || (permissions & required) != required
        ) {
            return false;
        }
        chunk = size - offset < contiguous
            ? size - offset : contiguous;
        elf_spawn_resource_copy(
            output + offset,
            phys_to_virt_const(physical),
            chunk
        );
        offset += chunk;
    }
    return true;
}

bool init_shell_test_current_process(
    struct process_handle *process,
    endpoint_t *endpoint
)
{
    const struct kernel_objects *objects =
        kernel_object_runtime_registry();
    const struct thread *thread;
    const struct process *resolved;
    struct thread_handle current;

    if (
        process == NULL
        || endpoint == NULL
        || objects == NULL
        || hart_current_thread(
            objects,
            kernel_object_runtime_current_hart_handle(),
            &current
        ) != KERNEL_OBJECT_OK
        || thread_resolve(
            objects,
            current,
            &thread
        ) != KERNEL_OBJECT_OK
        || process_resolve(
            objects,
            thread->owner,
            &resolved
        ) != KERNEL_OBJECT_OK
        || resolved->privilege_profile
            != PRIVILEGE_PROFILE_APPLICATION
    ) {
        return false;
    }
    *process = thread->owner;
    *endpoint = resolved->primary_endpoint;
    return true;
}

static bool init_shell_live_receive_buffers_valid(
    const struct kernel_objects *objects
)
{
    size_t index;

    for (index = 0; index < THREAD_CAPACITY; ++index) {
        const struct thread *thread =
            &objects->threads[index];
        struct ipc_message ignored;

        if (
            thread->slot_state == KERNEL_OBJECT_SLOT_LIVE
            && thread->ipc_receive_buffer != 0
            && !init_shell_test_read_process(
                thread->owner,
                thread->ipc_receive_buffer,
                &ignored,
                sizeof(ignored),
                SV39_PERMISSION_READ
                    | SV39_PERMISSION_WRITE
            )
        ) {
            return false;
        }
    }
    return true;
}

static bool init_shell_live_roots_valid(
    const struct kernel_objects *objects
)
{
    size_t index;

    for (index = 0; index < PROCESS_CAPACITY; ++index) {
        const struct process *process =
            &objects->processes[index];
        struct process_handle handle = {
            (uint16_t)index,
            process->generation,
        };

        if (
            process->slot_state == KERNEL_OBJECT_SLOT_LIVE
            && user_address_space_validate(handle)
                != USER_ADDRESS_SPACE_OK
        ) {
            return false;
        }
    }
#ifdef MICROS_BUILD_FORK_TEST
    /* Regression check: validating live process slot 0 succeeds while a live
     * VM_SHARED frame's refcount (owner.generation) collides with slot 0's generation. */
    {
        const struct frame_ownership *ledger = frame_ownership_runtime_ledger();
        const struct process *slot0 = &objects->processes[0];
        struct process_handle handle0 = {0, slot0->generation};
        uint64_t free_physical = 0;
        uint64_t shared_index = 0;
        bool promoted = false;
        size_t range_index;

        if (
            ledger == NULL
            || ledger->allocator == NULL
            || slot0->slot_state != KERNEL_OBJECT_SLOT_LIVE
            || slot0->generation == 0
        ) {
            return false;
        }
        for (
            range_index = 0;
            range_index < ledger->allocator->managed_range_count && free_physical == 0;
            ++range_index
        ) {
            const struct managed_frame_range *range =
                &ledger->allocator->managed_ranges[range_index];
            uint64_t offset;

            for (offset = 0; offset < range->frame_count; ++offset) {
                if (ledger->owners[range->bitmap_offset + offset].kind == FRAME_OWNER_FREE) {
                    free_physical = range->base + offset * FRAME_SIZE;
                    break;
                }
            }
        }
        if (
            free_physical == 0
            || frame_ownership_runtime_dynamic_page_preflight(
                handle0, free_physical, FRAME_OWNER_FREE,
                FRAME_OWNER_VM_WIRED, &shared_index
            ) != FRAME_OWNERSHIP_OK
        ) {
            return false;
        }
        frame_ownership_runtime_dynamic_page_commit(
            handle0, shared_index, FRAME_OWNER_FREE, FRAME_OWNER_VM_WIRED
        );
        if (
            frame_ownership_runtime_shared_share_preflight(
                handle0, free_physical, true, &shared_index, &promoted
            ) != FRAME_OWNERSHIP_OK
            || !promoted
        ) {
            return false;
        }
        frame_ownership_runtime_shared_share_commit(shared_index, true, true);
        if (handle0.generation == 1) {
            if (
                frame_ownership_runtime_shared_release_preflight(
                    free_physical, &shared_index
                ) != FRAME_OWNERSHIP_OK
            ) {
                return false;
            }
            frame_ownership_runtime_shared_release_commit(shared_index);
        } else {
            uint32_t extra;

            for (extra = 2; extra < handle0.generation; ++extra) {
                if (
                    frame_ownership_runtime_shared_share_preflight(
                        handle0, free_physical, true, &shared_index, &promoted
                    ) != FRAME_OWNERSHIP_OK
                    || promoted
                ) {
                    return false;
                }
                frame_ownership_runtime_shared_share_commit(shared_index, false, true);
            }
        }
        if (
            ledger->owners[shared_index].kind != FRAME_OWNER_VM_SHARED
            || ledger->owners[shared_index].slot != handle0.slot
            || ledger->owners[shared_index].generation != handle0.generation
            || frame_ownership_runtime_validate(objects) != FRAME_OWNERSHIP_OK
            || user_address_space_validate(handle0) != USER_ADDRESS_SPACE_OK
        ) {
            return false;
        }
        {
            uint32_t release_count;

            for (release_count = 0; release_count < handle0.generation; ++release_count) {
                if (
                    frame_ownership_runtime_shared_release_preflight(
                        free_physical, &shared_index
                    ) != FRAME_OWNERSHIP_OK
                ) {
                    return false;
                }
                frame_ownership_runtime_shared_release_commit(shared_index);
            }
        }
        if (
            ledger->owners[shared_index].kind != FRAME_OWNER_FREE
            || frame_ownership_runtime_validate(objects) != FRAME_OWNERSHIP_OK
        ) {
            return false;
        }
    }
#endif
    return true;
}

bool init_shell_test_runtime_state_valid(void)
{
    const struct bootstrap_control_state *bootstrap =
        bootstrap_runtime_state();
    const struct kernel_objects *objects =
        kernel_object_runtime_registry();
    const struct endpoint_registry *endpoints =
        ipc_runtime_registry();
    const struct tty_handoff_runtime_state *tty =
        tty_handoff_runtime_state();
    size_t index;

    if (
        bootstrap == NULL
        || objects == NULL
        || endpoints == NULL
        || tty == NULL
        || bootstrap->phase != BOOTSTRAP_PHASE_SEALED
        || bootstrap->entry_count
            != INIT_SHELL_SERVICE_COUNT
        || bootstrap_control_validate(
            bootstrap,
            endpoints,
            objects
        ) != BOOTSTRAP_OK
        || kernel_object_runtime_validate()
            != KERNEL_OBJECT_OK
        || ipc_runtime_validate() != ENDPOINT_OK
        || grant_runtime_validate() != GRANT_OK
        || frame_ownership_runtime_validate(objects)
            != FRAME_OWNERSHIP_OK
        || vm_handoff_runtime_validate(
            bootstrap,
            endpoints,
            objects
        ) != VM_HANDOFF_OK
        || pm_control_runtime_validate(
            bootstrap,
            endpoints,
            objects
        ) != PM_CONTROL_OK
        || tty_handoff_runtime_validate(
            bootstrap,
            endpoints,
            objects
        ) != TTY_HANDOFF_OK
        || tty->handoff.console_phase != TTY_CONSOLE_OWNED
        || tty->handoff.route_phase != TTY_ROUTE_IDLE
        || tty->handoff.claimed_source != 0
        || tty->handoff.deadline_armed
        || !uart_console_handoff_is_active()
        || !riscv_external_interrupt_is_enabled()
        || !plic_validate(PLIC_ENABLED)
        || !init_shell_live_receive_buffers_valid(objects)
    ) {
        return false;
    }
    for (index = 0; index < bootstrap->entry_count; ++index) {
        if (
            bootstrap->transitions.entries[index].state
                != BOOTSTRAP_SERVICE_READY
        ) {
            return false;
        }
    }
    return true;
}

bool init_shell_test_live_roots_valid(void)
{
    const struct bootstrap_control_state *bootstrap =
        bootstrap_runtime_state();
    const struct kernel_objects *objects =
        kernel_object_runtime_registry();

    if (bootstrap == NULL || objects == NULL) {
        return false;
    }
    /* Validate per-service roots and contexts under OBJECTS while MM is free
     * to be acquired by user_address_space_validate(); grant/IPC/endpoint
     * invariants were already validated inside init_shell_test_runtime_state_valid()
     * under all 5 lock domains. */
    for (size_t index = 0U; index < bootstrap->entry_count; ++index) {
        struct user_context context;

        if (
            user_address_space_validate(
                bootstrap->bindings[index].process
            ) != USER_ADDRESS_SPACE_OK
            || user_execution_inspect(
                bootstrap->bindings[index].thread, &context
            ) != USER_EXECUTION_OK
            || user_execution_validate_context(
                bootstrap->bindings[index].thread, &context
            ) != USER_EXECUTION_OK
        ) {
            return false;
        }
    }
    return init_shell_live_roots_valid(objects);
}

bool init_shell_test_runtime_valid(void)
{
    return init_shell_test_runtime_state_valid()
        && init_shell_test_live_roots_valid();
}

#include "kernel/tests/shell/shell_test_internal.h"

#include "micros/sv39.h"
#include "servers/pm/pm_service_internal.h"
#include "tests/qemu/vm_server_internal.h"

static bool init_shell_read_object(
    enum micros_init_shell_service_object_index index,
    size_t offset,
    void *destination,
    size_t size
)
{
    const struct micros_init_shell_service_object *object =
        &micros_init_shell_test_objects[index];
    const struct micros_bootstrap_control_state *bootstrap =
        micros_bootstrap_runtime_state();
    const struct micros_bootstrap_binding *binding =
        micros_bootstrap_control_find_binding(
            bootstrap,
            object->service_id
        );

    return binding != NULL
        && object->reserved == 0
        && offset <= object->size
        && size <= object->size - offset
        && init_shell_test_read_process(
            binding->process,
            object->address + offset,
            destination,
            size,
            MICROS_SV39_PERMISSION_READ
                | MICROS_SV39_PERMISSION_WRITE
        );
}

static bool init_shell_read_vm_boot_info(
    struct micros_vm_boot_info *info
)
{
    const struct micros_bootstrap_control_state *bootstrap =
        micros_bootstrap_runtime_state();
    const struct micros_bootstrap_binding *binding =
        micros_bootstrap_control_find_binding(bootstrap, 2);

    return binding != NULL
        && init_shell_test_read_process(
            binding->process,
            micros_init_shell_test_images[1].vm_boot_info_address,
            info,
            sizeof(*info),
            MICROS_SV39_PERMISSION_READ
                | MICROS_SV39_PERMISSION_WRITE
        );
}

bool init_shell_test_capture_services(
    struct micros_elf_spawn_service_resources *snapshot
)
{
    return snapshot != NULL
        && init_shell_read_object(
            MICROS_INIT_SHELL_OBJECT_PM_CONTEXT,
            offsetof(struct pm_service_context, process_table),
            &snapshot->pm,
            sizeof(snapshot->pm)
        )
        && init_shell_read_object(
            MICROS_INIT_SHELL_OBJECT_PM_CONTEXT,
            offsetof(struct pm_service_context, coordinator),
            &snapshot->coordinator,
            sizeof(snapshot->coordinator)
        )
        && init_shell_read_object(
            MICROS_INIT_SHELL_OBJECT_VM_CONTEXT,
            offsetof(struct vm_server_context, vm_state),
            &snapshot->vm,
            sizeof(snapshot->vm)
        )
        && init_shell_read_vm_boot_info(&snapshot->boot_info)
        && init_shell_read_object(
            MICROS_INIT_SHELL_OBJECT_VFS_STATE,
            0,
            &snapshot->vfs,
            sizeof(snapshot->vfs)
        )
        && init_shell_read_object(
            MICROS_INIT_SHELL_OBJECT_RAMFS_STATE,
            0,
            &snapshot->ramfs,
            sizeof(snapshot->ramfs)
        )
        && init_shell_read_object(
            MICROS_INIT_SHELL_OBJECT_TTY_STATE,
            0,
            &snapshot->tty,
            sizeof(snapshot->tty)
        )
        && init_shell_read_object(
            MICROS_INIT_SHELL_OBJECT_TTY_UART,
            0,
            &snapshot->uart,
            sizeof(snapshot->uart)
        );
}

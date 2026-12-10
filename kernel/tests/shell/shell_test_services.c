#include "kernel/tests/shell/shell_test_internal.h"

#include "micros/sv39.h"
#include "micros/user_address_space.h"
#include "servers/pm/pm_service_internal.h"
#include "tests/qemu/vm_server_internal.h"
#ifdef MICROS_BUILD_MFS_ROOT
#include "kernel/vm/vm_handoff_runtime.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/vm_file.h"
#include "servers/mfs/mfs_core.h"
#endif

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
            micros_init_shell_boot_images[1].vm_boot_info_address,
            info,
            sizeof(*info),
            MICROS_SV39_PERMISSION_READ
                | MICROS_SV39_PERMISSION_WRITE
        );
}

#ifdef MICROS_BUILD_MFS_ROOT
#ifndef MICROS_BUILD_FULL_OS
static bool test_private_file_leaf(struct micros_process_handle process, uint64_t *physical)
{
    const struct micros_vm_handoff_state *vm = micros_vm_handoff_runtime_state();
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    struct micros_frame_owner owner;
    uint32_t permissions;

    return vm != NULL && ownership != NULL
        && micros_user_address_space_lookup(process, MICROS_VM_FILE_ADDRESS, physical, &permissions)
            == MICROS_USER_ADDRESS_SPACE_OK
        /* Successful user lookup already requires the U bit. */
        && permissions == MICROS_SV39_PERMISSION_READ
        && vm->mappings[process.slot].file_page == *physical
        && micros_frame_ownership_lookup(ownership, *physical, &owner) == MICROS_FRAME_OWNERSHIP_OK
        && owner.kind == MICROS_FRAME_OWNER_VM_WIRED && owner.slot == process.slot
        && owner.generation == process.generation;
}

static bool test_file_child_parent(
    micros_endpoint_t child, uint64_t pid, micros_endpoint_t *parent
)
{
    const size_t table = offsetof(struct pm_service_context, process_table);
    const size_t slot = child & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1);
    struct micros_pm_process_record child_record;
    struct micros_pm_process_record parent_record;
    uint16_t child_ref;

    if (slot >= MICROS_PROCESS_CAPACITY
        || !init_shell_read_object(MICROS_INIT_SHELL_OBJECT_PM_CONTEXT,
            table + offsetof(struct micros_pm_table, endpoint_owners) + slot * sizeof(child_ref),
            &child_ref, sizeof(child_ref))
        || child_ref == 0 || child_ref > MICROS_PM_PROCESS_CAPACITY
        || !init_shell_read_object(MICROS_INIT_SHELL_OBJECT_PM_CONTEXT,
            table + offsetof(struct micros_pm_table, records) + (child_ref - 1) * sizeof(child_record),
            &child_record, sizeof(child_record))
        || child_record.state != MICROS_PM_PROCESS_RUNNING || child_record.endpoint != child
        || child_record.pid != pid || child_record.parent.slot >= MICROS_PM_PROCESS_CAPACITY
        || !init_shell_read_object(MICROS_INIT_SHELL_OBJECT_PM_CONTEXT,
            table + offsetof(struct micros_pm_table, records) + child_record.parent.slot * sizeof(parent_record),
            &parent_record, sizeof(parent_record))
        || parent_record.state != MICROS_PM_PROCESS_RUNNING
        || parent_record.generation != child_record.parent.generation || parent_record.endpoint == child) {
        return false;
    }
    *parent = parent_record.endpoint;
    return true;
}

bool init_shell_test_file_child_report(struct micros_hart *hart, struct micros_trap_frame *frame)
{
    const struct micros_kernel_objects *objects = micros_kernel_object_runtime_registry();
    const struct micros_endpoint_registry *registry = micros_ipc_runtime_registry();
    const struct micros_endpoint_record *parent;
    struct micros_process_handle child;
    micros_endpoint_t child_endpoint;
    micros_endpoint_t parent_endpoint;
    uint64_t child_page;
    uint64_t parent_page;

    if (init_shell_test_context_get()->file_leaves_checked
        || objects == NULL || registry == NULL || !init_shell_test_current_process(&child, &child_endpoint)
        || !test_file_child_parent(child_endpoint, frame->a1, &parent_endpoint)
        || micros_endpoint_resolve_active(registry, objects, parent_endpoint, &parent)
            != MICROS_ENDPOINT_OK
        || !test_private_file_leaf(child, &child_page) || !test_private_file_leaf(parent->owner, &parent_page)
        || child_page == parent_page) {
        MICROS_TRAP_PANIC(hart->hardware_id, "mfs-root-file-leaves", frame);
    }
    init_shell_test_context_get()->file_leaves_checked = true;
    frame->sepc += 4;
    return true;
}
#endif

static bool init_shell_mfs_refs_idle(void)
{
    uint32_t references[MICROS_MFS_INODE_CAPACITY];

    if (!init_shell_read_object(
        MICROS_INIT_SHELL_OBJECT_MFS_STATE,
        offsetof(struct micros_mfs_state, open_refs),
        references,
        sizeof(references)
    )) {
        return false;
    }
    for (size_t inode = 0; inode < MICROS_MFS_INODE_CAPACITY; ++inode) {
        if (references[inode] != (inode == MICROS_MFS_ROOT_INODE ? 1U : 0U)) {
            return false;
        }
    }
    return true;
}
#endif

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
#ifdef MICROS_BUILD_MFS_ROOT
        && snapshot->vfs.mfs_root
        && init_shell_mfs_refs_idle()
#else
        && init_shell_read_object(
             MICROS_INIT_SHELL_OBJECT_RAMFS_STATE,
            0,
            &snapshot->ramfs,
            sizeof(snapshot->ramfs)
         )
#endif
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

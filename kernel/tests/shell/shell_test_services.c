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
    enum init_shell_service_object_index index,
    size_t offset,
    void *destination,
    size_t size
)
{
    const struct init_shell_service_object *object =
        &init_shell_test_objects[index];
    const struct bootstrap_control_state *bootstrap =
        bootstrap_runtime_state();
    const struct bootstrap_binding *binding =
        bootstrap_control_find_binding(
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
            SV39_PERMISSION_READ
                | SV39_PERMISSION_WRITE
        );
}

static bool init_shell_read_vm_boot_info(
    struct micros_vm_boot_info *info
)
{
    const struct bootstrap_control_state *bootstrap =
        bootstrap_runtime_state();
    const struct bootstrap_binding *binding =
        bootstrap_control_find_binding(bootstrap, 2);

    return binding != NULL
        && init_shell_test_read_process(
            binding->process,
            init_shell_boot_images[1].vm_boot_info_address,
            info,
            sizeof(*info),
            SV39_PERMISSION_READ
                | SV39_PERMISSION_WRITE
        );
}

#ifdef MICROS_BUILD_MFS_ROOT
#ifndef MICROS_BUILD_FULL_OS
static bool test_private_file_leaf(struct process_handle process, uint64_t *physical)
{
    const struct vm_handoff_state *vm = vm_handoff_runtime_state();
    const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
    struct frame_owner owner;
    uint32_t permissions;

    return vm != NULL && ownership != NULL
        && user_address_space_lookup(process, VM_FILE_ADDRESS, physical, &permissions)
            == USER_ADDRESS_SPACE_OK
        /* Successful user lookup already requires the U bit. */
        && permissions == SV39_PERMISSION_READ
        && vm->mappings[process.slot].file_page == *physical
        && frame_ownership_lookup(ownership, *physical, &owner) == FRAME_OWNERSHIP_OK
        && owner.kind == FRAME_OWNER_VM_WIRED && owner.slot == process.slot
        && owner.generation == process.generation;
}

static bool test_file_child_parent(
    endpoint_t child, uint64_t pid, endpoint_t *parent
)
{
    const size_t table = offsetof(struct pm_service_context, process_table);
    const size_t slot = child & ((UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1);
    struct pm_process_record child_record;
    struct pm_process_record parent_record;
    uint16_t child_ref;

    if (slot >= PROCESS_CAPACITY
        || !init_shell_read_object(INIT_SHELL_OBJECT_PM_CONTEXT,
            table + offsetof(struct pm_table, endpoint_owners) + slot * sizeof(child_ref),
            &child_ref, sizeof(child_ref))
        || child_ref == 0 || child_ref > PM_PROCESS_CAPACITY
        || !init_shell_read_object(INIT_SHELL_OBJECT_PM_CONTEXT,
            table + offsetof(struct pm_table, records) + (child_ref - 1) * sizeof(child_record),
            &child_record, sizeof(child_record))
        || child_record.state != PM_PROCESS_RUNNING || child_record.endpoint != child
        || child_record.pid != pid || child_record.parent.slot >= PM_PROCESS_CAPACITY
        || !init_shell_read_object(INIT_SHELL_OBJECT_PM_CONTEXT,
            table + offsetof(struct pm_table, records) + child_record.parent.slot * sizeof(parent_record),
            &parent_record, sizeof(parent_record))
        || parent_record.state != PM_PROCESS_RUNNING
        || parent_record.generation != child_record.parent.generation || parent_record.endpoint == child) {
        return false;
    }
    *parent = parent_record.endpoint;
    return true;
}

bool init_shell_test_file_child_report(struct hart *hart, struct trap_frame *frame)
{
    const struct kernel_objects *objects = kernel_object_runtime_registry();
    const struct endpoint_registry *registry = ipc_runtime_registry();
    const struct endpoint_record *parent;
    struct process_handle child;
    endpoint_t child_endpoint;
    endpoint_t parent_endpoint;
    uint64_t child_page;
    uint64_t parent_page;

    if (init_shell_test_context_get()->file_leaves_checked
        || objects == NULL || registry == NULL || !init_shell_test_current_process(&child, &child_endpoint)
        || !test_file_child_parent(child_endpoint, frame->a1, &parent_endpoint)
        || endpoint_resolve_active(registry, objects, parent_endpoint, &parent)
            != ENDPOINT_OK
        || !test_private_file_leaf(child, &child_page) || !test_private_file_leaf(parent->owner, &parent_page)
        || child_page == parent_page) {
        TRAP_PANIC(hart->hardware_id, "mfs-root-file-leaves", frame);
    }
    init_shell_test_context_get()->file_leaves_checked = true;
    frame->sepc += 4;
    return true;
}
#endif

static bool init_shell_mfs_refs_idle(void)
{
    bool is_ext2 = false;

    if (!init_shell_read_object(
        INIT_SHELL_OBJECT_MFS_STATE,
        offsetof(struct mfs_state, is_ext2),
        &is_ext2,
        sizeof(is_ext2)
    )) {
        return false;
    }
    if (is_ext2) {
        struct ext2_root_open chunk[64];
        uint32_t open_count = 0U;
        uint32_t seen_root = 0U;

        if (!init_shell_read_object(
                INIT_SHELL_OBJECT_MFS_STATE,
                offsetof(struct mfs_state, ext2.open_count),
                &open_count,
                sizeof(open_count)
            )
            || open_count != 1U) {
            return false;
        }
        for (size_t base = 0U; base < EXT2_ROOT_OPEN_CAP; base += 64U) {
            if (!init_shell_read_object(
                    INIT_SHELL_OBJECT_MFS_STATE,
                    offsetof(struct mfs_state, ext2.open_table)
                        + base * sizeof(struct ext2_root_open),
                    chunk,
                    sizeof(chunk)
                )) {
                return false;
            }
            for (size_t i = 0U; i < 64U; ++i) {
                if (chunk[i].ino == 0U) {
                    continue;
                }
                if (chunk[i].ino != EXT2_ROOT_INO || chunk[i].refs != 1U) {
                    return false;
                }
                ++seen_root;
            }
        }
        return seen_root == 1U;
    }
    {
        uint32_t references[MFS_INODE_CAPACITY];

        if (!init_shell_read_object(
            INIT_SHELL_OBJECT_MFS_STATE,
            offsetof(struct mfs_state, open_refs),
            references,
            sizeof(references)
        )) {
            return false;
        }
        for (size_t inode = 0; inode < MFS_INODE_CAPACITY; ++inode) {
            if (references[inode] != (inode == MFS_ROOT_INODE ? 1U : 0U)) {
                return false;
            }
        }
        return true;
    }
}
#endif

bool init_shell_test_capture_services(
    struct elf_spawn_service_resources *snapshot
)
{
    return snapshot != NULL
        && init_shell_read_object(
            INIT_SHELL_OBJECT_PM_CONTEXT,
            offsetof(struct pm_service_context, process_table),
            &snapshot->pm,
            sizeof(snapshot->pm)
        )
        && init_shell_read_object(
            INIT_SHELL_OBJECT_PM_CONTEXT,
            offsetof(struct pm_service_context, coordinator),
            &snapshot->coordinator,
            sizeof(snapshot->coordinator)
        )
        && init_shell_read_object(
            INIT_SHELL_OBJECT_VM_CONTEXT,
            offsetof(struct vm_server_context, vm_state),
            &snapshot->vm,
            sizeof(snapshot->vm)
        )
        && init_shell_read_vm_boot_info(&snapshot->boot_info)
        && init_shell_read_object(
            INIT_SHELL_OBJECT_VFS_STATE,
            0,
            &snapshot->vfs,
            sizeof(snapshot->vfs)
        )
#ifdef MICROS_BUILD_MFS_ROOT
        && snapshot->vfs.mfs_root
        && init_shell_mfs_refs_idle()
#else
        && init_shell_read_object(
             INIT_SHELL_OBJECT_RAMFS_STATE,
            0,
            &snapshot->ramfs,
            sizeof(snapshot->ramfs)
         )
#endif
        && init_shell_read_object(
            INIT_SHELL_OBJECT_TTY_STATE,
            0,
            &snapshot->tty,
            sizeof(snapshot->tty)
        )
        && init_shell_read_object(
            INIT_SHELL_OBJECT_TTY_UART,
            0,
            &snapshot->uart,
            sizeof(snapshot->uart)
        );
}

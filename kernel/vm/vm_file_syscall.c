#include "kernel/vm/vm_file_syscall.h"

#include "micros/kernel_memory_map.h"

#include "arch/riscv64/mmu.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/thread/thread_control_core.h"
#include "kernel/vm/vm_handoff_internal.h"
#include "kernel/vm/vm_handoff_syscall_internal.h"
#include "micros/pm.h"
#include "micros/vfs.h"
#include "micros/vm_file.h"

_Static_assert(VM_FILE_PAGE_SIZE == SV39_PAGE_SIZE, "file page size");
_Static_assert(VM_FILE_ADDRESS % SV39_PAGE_SIZE == 0, "file page alignment");
_Static_assert(VM_FILE_ADDRESS >= MICROS_APPLICATION_ENTRY
        + MICROS_APPLICATION_IMAGE_PAGE_MAX * (uint64_t)SV39_PAGE_SIZE,
    "file page must not overlap the ELF image");
_Static_assert((VM_FILE_ADDRESS >> 21) == (MICROS_APPLICATION_ENTRY >> 21),
    "file page must use the ELF level-zero table");

static bool file_page_target_is_stopped(
    const struct micros_thread *thread,
    endpoint_t callee,
    endpoint_t vm_endpoint,
    bool exiting,
    bool allow_any_non_vm_callee
)
{
    uint32_t flags = thread->runtime_flags & ~THREAD_RTS_NO_QUANTUM;

    if (exiting && flags == THREAD_RTS_INACTIVE && thread->ipc_reply_token == 0) {
        return true;
    }
    uint32_t expected = THREAD_RTS_IPC_REPLY | (exiting ? THREAD_RTS_INACTIVE : 0);

    return flags == expected
        && (allow_any_non_vm_callee
            ? thread->ipc_reply_callee != vm_endpoint
            : thread->ipc_reply_callee == callee)
        && thread->ipc_reply_token != 0
        && thread->ipc_reply_phase == IPC_REPLY_PHASE_RETURNED;
}

static enum syscall_abi_result file_page_transition(
    const struct micros_syscall_context *context, const struct syscall_arguments *args,
    struct vm_handoff_state *vm, const struct micros_endpoint_registry *registry,
    endpoint_t vfs, endpoint_t pm
)
{
    const bool install = args->a0 == VM_FILE_INSTALL_PAGE;
    const bool exiting = args->a0 == VM_FILE_RELEASE_EXIT_PAGE;
    const uint32_t permissions = SV39_PERMISSION_USER | SV39_PERMISSION_READ;
    const struct endpoint_record *endpoint;
    const struct micros_process *process;
    const struct micros_thread *thread;
    struct vm_kernel_mapping_record *mapping;
    struct user_address_space_runtime_view runtime;
    struct sv39_decoded_pte current;
    struct vm_fixed_object_plan source;
    uint64_t *leaf;
    uint64_t leaf_table;
    uint64_t frame;
    uint64_t pte = 0;
    uint64_t physical;

    smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    const struct pm_control_state *pm_control =
        exiting ? pm_control_runtime_state() : NULL;
    const bool exec_teardown = exiting
        && pm_control != NULL
        && pm_control->exec.phase == PM_CONTROL_EXEC_ACTIVE
        && pm_control->exec.caller_endpoint == (endpoint_t)args->a1;

    struct micros_thread_handle target_thread = {0, 0};
    enum syscall_abi_result result = SYSCALL_ABI_OK;

    if (endpoint_resolve_internal(registry, context->objects, (endpoint_t)args->a1, &endpoint)
            != ENDPOINT_OK
        || endpoint->state
            != ((exiting && !exec_teardown)
                ? ENDPOINT_STATE_SOURCE_ONLY : ENDPOINT_STATE_ACTIVE)
        || process_resolve(context->objects, endpoint->owner, &process) != KERNEL_OBJECT_OK
        || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION) {
        result = SYSCALL_ABI_STATE;
        goto out;
    }
    if (exiting) {
        target_thread = process->sole_thread;
        if (thread_resolve(context->objects, target_thread, &thread) != KERNEL_OBJECT_OK
            || !vm_handoff_syscall_process_handles_equal(thread->owner, endpoint->owner)
            || !file_page_target_is_stopped(thread, pm, vm->endpoint, true, !exec_teardown)) {
            result = SYSCALL_ABI_STATE;
            goto out;
        }
    } else {
        if (!process_find_ipc_reply_thread(
                context->objects, endpoint->owner, vfs, &target_thread
            )
            || thread_resolve(context->objects, target_thread, &thread) != KERNEL_OBJECT_OK
            || !vm_handoff_syscall_process_handles_equal(thread->owner, endpoint->owner)
            || !file_page_target_is_stopped(thread, vfs, vm->endpoint, false, false)) {
            result = SYSCALL_ABI_STATE;
            goto out;
        }
    }
    if (exec_teardown) {
        if (!vm_handoff_syscall_process_handles_equal(pm_control->exec.caller, endpoint->owner)
            || pm_control->exec.caller_thread.slot != process->sole_thread.slot
            || pm_control->exec.caller_thread.generation != process->sole_thread.generation) {
            result = SYSCALL_ABI_STATE;
            goto out;
        }
    } else if (exiting) {
        if (pm_control == NULL || pm_control->exit.phase != PM_CONTROL_EXIT_STOPPED
            || pm_control->exit.endpoint != (endpoint_t)args->a1
            || !vm_handoff_syscall_process_handles_equal(pm_control->exit.process, endpoint->owner)
            || pm_control->exit.thread.slot != process->sole_thread.slot
            || pm_control->exit.thread.generation != process->sole_thread.generation) {
            result = SYSCALL_ABI_STATE;
            goto out;
        }
    }
    mapping = &vm->mappings[endpoint->owner.slot];
    if (mapping->phase != VM_KERNEL_MAPPING_ACTIVE
        || !vm_handoff_syscall_process_handles_equal(mapping->process, endpoint->owner)
        || process->address_space_root != mapping->root_physical_address
        || user_address_space_active_root() != vm->root_physical_address
        || process->address_space_root == vm->root_physical_address
        || (install ? mapping->file_page != 0 : mapping->file_page != args->a2)) {
        result = SYSCALL_ABI_STATE;
        goto out;
    }
    if (install && mapping->entry_count == MICROS_APPLICATION_RESIDENT_PAGE_MAX) {
        result = SYSCALL_ABI_CAPACITY;
        goto out;
    }
    if (user_address_space_runtime_require_read(&runtime) != USER_ADDRESS_SPACE_OK
        || user_address_space_locate_leaf_slot_locked(&runtime, endpoint->owner, VM_FILE_ADDRESS,
               &current, &leaf, &leaf_table) != USER_ADDRESS_SPACE_OK
        || leaf_table != mapping->table_frames[USER_ADDRESS_SPACE_VM_TABLE_IMAGE]) {
        result = SYSCALL_ABI_STATE;
        goto out;
    }
    physical = install ? args->a2 : mapping->file_page;
    if (install) {
        if (*leaf != 0 || sv39_make_leaf_pte(physical, permissions, &pte) != SV39_OK) {
            result = SYSCALL_ABI_STATE;
            goto out;
        }
        if (vm_handoff_syscall_prepare_fixed_object(vm->process, args->a3,
                VM_FILE_PAGE_SIZE, SV39_PERMISSION_READ, &source) != VM_FIXED_OBJECT_OK) {
            result = SYSCALL_ABI_MEMORY_FAULT;
            goto out;
        }
    } else if (physical == 0) {
        result = exiting && *leaf == 0 ? SYSCALL_ABI_OK : SYSCALL_ABI_STATE;
        goto out;
    } else if (current.kind != SV39_PTE_LEAF || current.physical_address != physical
        || current.permissions != permissions) {
        result = SYSCALL_ABI_STATE;
        goto out;
    }
    if (frame_ownership_runtime_file_page_preflight(endpoint->owner, physical, install, &frame)
        != FRAME_OWNERSHIP_OK) {
        result = SYSCALL_ABI_STATE;
        goto out;
    }
    if (install) {
        vm_handoff_syscall_read_fixed_object_prevalidated(&source, micros_phys_to_virt(physical));
        frame_ownership_runtime_file_page_commit(endpoint->owner, frame, true);
        mapping->file_page = physical;
        *leaf = pte;
        riscv_publish_page_table_mm_locked();
    } else {
        *leaf = 0;
        mapping->file_page = 0;
        riscv_publish_page_table_mm_locked();
        frame_ownership_runtime_file_page_commit(endpoint->owner, frame, false);
    }

out:
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
    return result;
}

enum micros_syscall_return vm_file_syscall_handle(
    struct micros_hart *hart, struct micros_trap_frame *frame,
    const struct syscall_arguments *args, const struct micros_syscall_context *context
)
{
    const struct bootstrap_control_state *bootstrap = micros_bootstrap_runtime_state();
    const struct micros_endpoint_registry *registry = ipc_runtime_registry();
    struct vm_handoff_state *vm = vm_handoff_runtime_authoritative_state();
    const struct bootstrap_binding *vfs;
    const struct bootstrap_binding *pm;
    const struct micros_privilege_profile *profile;

    (void)hart;
    if (args->a1 > UINT32_MAX || args->a4 != 0 || args->a5 != 0 || args->a6 != 0
        || args->a0 < VM_FILE_INSTALL_PAGE || args->a0 > VM_FILE_RELEASE_EXIT_PAGE
        || args->a2 % VM_FILE_PAGE_SIZE != 0
        || (args->a0 == VM_FILE_INSTALL_PAGE ? args->a2 == 0 || args->a3 == 0 : args->a3 != 0)
        || (args->a0 == VM_FILE_REMOVE_PAGE && args->a2 == 0)) {
        return vm_handoff_syscall_return_result(frame, SYSCALL_ABI_ARGUMENT);
    }
    if (!vm_handoff_syscall_vm_is_authorized(vm, registry, context->objects, context)
        || privilege_profile_resolve(registry, MICROS_PRIVILEGE_PROFILE_VM, &profile) != ENDPOINT_OK
        || (profile->kernel_operations & KERNEL_OPERATION_VM_FILE) == 0) {
        return vm_handoff_syscall_return_result(frame, SYSCALL_ABI_UNAUTHORIZED);
    }
    if (!vm_handoff_syscall_post_handoff_phase_is_ready(
            bootstrap, vm, frame_ownership_runtime_ledger()
        )) {
        return vm_handoff_syscall_return_result(frame, SYSCALL_ABI_STATE);
    }
    vfs = bootstrap_control_find_binding(bootstrap, VFS_SERVICE_ID);
    pm = bootstrap_control_find_binding(bootstrap, bootstrap->plan.pm_service_id);
    if (vfs == NULL || pm == NULL) {
        return vm_handoff_syscall_return_result(frame, SYSCALL_ABI_STATE);
    }
    return vm_handoff_syscall_return_result(frame,
        file_page_transition(context, args, vm, registry, vfs->endpoint, pm->endpoint));
}

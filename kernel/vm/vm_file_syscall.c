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

_Static_assert(MICROS_VM_FILE_PAGE_SIZE == MICROS_SV39_PAGE_SIZE, "file page size");
_Static_assert(MICROS_VM_FILE_ADDRESS % MICROS_SV39_PAGE_SIZE == 0, "file page alignment");
_Static_assert(MICROS_VM_FILE_ADDRESS >= MICROS_APPLICATION_ENTRY
        + MICROS_APPLICATION_IMAGE_PAGE_MAX * (uint64_t)MICROS_SV39_PAGE_SIZE,
    "file page must not overlap the ELF image");
_Static_assert((MICROS_VM_FILE_ADDRESS >> 21) == (MICROS_APPLICATION_ENTRY >> 21),
    "file page must use the ELF level-zero table");

static bool file_page_target_is_stopped(
    const struct micros_thread *thread,
    micros_endpoint_t callee,
    micros_endpoint_t vm_endpoint,
    bool exiting,
    bool allow_any_non_vm_callee
)
{
    uint32_t flags = thread->runtime_flags & ~MICROS_THREAD_RTS_NO_QUANTUM;

    if (exiting && flags == MICROS_THREAD_RTS_INACTIVE && thread->ipc_reply_token == 0) {
        return true;
    }
    uint32_t expected = MICROS_THREAD_RTS_IPC_REPLY | (exiting ? MICROS_THREAD_RTS_INACTIVE : 0);

    return flags == expected
        && (allow_any_non_vm_callee
            ? thread->ipc_reply_callee != vm_endpoint
            : thread->ipc_reply_callee == callee)
        && thread->ipc_reply_token != 0
        && thread->ipc_reply_phase == MICROS_IPC_REPLY_PHASE_RETURNED;
}

static enum micros_syscall_abi_result file_page_transition(
    const struct micros_syscall_context *context, const struct micros_syscall_arguments *args,
    struct micros_vm_handoff_state *vm, const struct micros_endpoint_registry *registry,
    micros_endpoint_t vfs, micros_endpoint_t pm
)
{
    const bool install = args->a0 == MICROS_VM_FILE_INSTALL_PAGE;
    const bool exiting = args->a0 == MICROS_VM_FILE_RELEASE_EXIT_PAGE;
    const uint32_t permissions = MICROS_SV39_PERMISSION_USER | MICROS_SV39_PERMISSION_READ;
    const struct micros_endpoint_record *endpoint;
    const struct micros_process *process;
    const struct micros_thread *thread;
    struct micros_vm_kernel_mapping_record *mapping;
    struct micros_user_address_space_runtime_view runtime;
    struct micros_sv39_decoded_pte current;
    struct vm_fixed_object_plan source;
    uint64_t *leaf;
    uint64_t leaf_table;
    uint64_t frame;
    uint64_t pte = 0;
    uint64_t physical;

    const struct micros_pm_control_state *pm_control =
        exiting ? micros_pm_control_runtime_state() : NULL;
    const bool exec_teardown = exiting
        && pm_control != NULL
        && pm_control->exec.phase == MICROS_PM_CONTROL_EXEC_ACTIVE
        && pm_control->exec.caller_endpoint == (micros_endpoint_t)args->a1;

    struct micros_thread_handle target_thread = {0, 0};

    if (micros_endpoint_resolve_internal(registry, context->objects, (micros_endpoint_t)args->a1, &endpoint)
            != MICROS_ENDPOINT_OK
        || endpoint->state
            != ((exiting && !exec_teardown)
                ? MICROS_ENDPOINT_STATE_SOURCE_ONLY : MICROS_ENDPOINT_STATE_ACTIVE)
        || micros_process_resolve(context->objects, endpoint->owner, &process) != MICROS_KERNEL_OBJECT_OK
        || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (exiting) {
        target_thread = process->sole_thread;
        if (micros_thread_resolve(context->objects, target_thread, &thread) != MICROS_KERNEL_OBJECT_OK
            || !micros_vm_handoff_syscall_process_handles_equal(thread->owner, endpoint->owner)
            || !file_page_target_is_stopped(thread, pm, vm->endpoint, true, !exec_teardown)) {
            return MICROS_SYSCALL_ABI_STATE;
        }
    } else {
        if (!micros_process_find_ipc_reply_thread(
                context->objects, endpoint->owner, vfs, &target_thread
            )
            || micros_thread_resolve(context->objects, target_thread, &thread) != MICROS_KERNEL_OBJECT_OK
            || !micros_vm_handoff_syscall_process_handles_equal(thread->owner, endpoint->owner)
            || !file_page_target_is_stopped(thread, vfs, vm->endpoint, false, false)) {
            return MICROS_SYSCALL_ABI_STATE;
        }
    }
    if (exec_teardown) {
        if (!micros_vm_handoff_syscall_process_handles_equal(pm_control->exec.caller, endpoint->owner)
            || pm_control->exec.caller_thread.slot != process->sole_thread.slot
            || pm_control->exec.caller_thread.generation != process->sole_thread.generation) {
            return MICROS_SYSCALL_ABI_STATE;
        }
    } else if (exiting) {
        if (pm_control == NULL || pm_control->exit.phase != MICROS_PM_CONTROL_EXIT_STOPPED
            || pm_control->exit.endpoint != (micros_endpoint_t)args->a1
            || !micros_vm_handoff_syscall_process_handles_equal(pm_control->exit.process, endpoint->owner)
            || pm_control->exit.thread.slot != process->sole_thread.slot
            || pm_control->exit.thread.generation != process->sole_thread.generation) {
            return MICROS_SYSCALL_ABI_STATE;
        }
    }
    mapping = &vm->mappings[endpoint->owner.slot];
    if (mapping->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_vm_handoff_syscall_process_handles_equal(mapping->process, endpoint->owner)
        || !micros_vm_handoff_selected_record_is_valid(vm, endpoint->owner.slot)
        || process->address_space_root != mapping->root_physical_address
        || micros_user_address_space_active_root() != vm->root_physical_address
        || process->address_space_root == vm->root_physical_address
        || (install ? mapping->file_page != 0 : mapping->file_page != args->a2)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (install && mapping->entry_count == MICROS_APPLICATION_RESIDENT_PAGE_MAX) {
        return MICROS_SYSCALL_ABI_CAPACITY;
    }
    if (micros_user_address_space_runtime_require_read(&runtime) != MICROS_USER_ADDRESS_SPACE_OK
        || micros_user_address_space_locate_leaf_slot_locked(&runtime, endpoint->owner, MICROS_VM_FILE_ADDRESS,
               &current, &leaf, &leaf_table) != MICROS_USER_ADDRESS_SPACE_OK
        || leaf_table != mapping->table_frames[MICROS_USER_ADDRESS_SPACE_VM_TABLE_IMAGE]) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    physical = install ? args->a2 : mapping->file_page;
    if (install) {
        if (*leaf != 0 || micros_sv39_make_leaf_pte(physical, permissions, &pte) != MICROS_SV39_OK) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        if (micros_vm_handoff_syscall_prepare_fixed_object(vm->process, args->a3,
                MICROS_VM_FILE_PAGE_SIZE, MICROS_SV39_PERMISSION_READ, &source) != VM_FIXED_OBJECT_OK) {
            return MICROS_SYSCALL_ABI_MEMORY_FAULT;
        }
    } else if (physical == 0) {
        return exiting && *leaf == 0 ? MICROS_SYSCALL_ABI_OK : MICROS_SYSCALL_ABI_STATE;
    } else if (current.kind != MICROS_SV39_PTE_LEAF || current.physical_address != physical
        || current.permissions != permissions) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (micros_frame_ownership_runtime_file_page_preflight(endpoint->owner, physical, install, &frame)
        != MICROS_FRAME_OWNERSHIP_OK) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (install) {
        micros_vm_handoff_syscall_read_fixed_object_prevalidated(&source, micros_phys_to_virt(physical));
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        micros_frame_ownership_runtime_file_page_commit(endpoint->owner, frame, true);
        mapping->file_page = physical;
        *leaf = pte;
        micros_riscv_publish_page_table_mm_locked();
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    } else {
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        *leaf = 0;
        mapping->file_page = 0;
        micros_riscv_publish_page_table_mm_locked();
        micros_frame_ownership_runtime_file_page_commit(endpoint->owner, frame, false);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    }
    return MICROS_SYSCALL_ABI_OK;
}

enum micros_syscall_return micros_vm_file_syscall_handle(
    struct micros_hart *hart, struct micros_trap_frame *frame,
    const struct micros_syscall_arguments *args, const struct micros_syscall_context *context
)
{
    const struct micros_bootstrap_control_state *bootstrap = micros_bootstrap_runtime_state();
    const struct micros_endpoint_registry *registry = micros_ipc_runtime_registry();
    struct micros_vm_handoff_state *vm = micros_vm_handoff_runtime_authoritative_state();
    const struct micros_bootstrap_binding *vfs;
    const struct micros_bootstrap_binding *pm;
    const struct micros_privilege_profile *profile;

    (void)hart;
    if (args->a1 > UINT32_MAX || args->a4 != 0 || args->a5 != 0 || args->a6 != 0
        || args->a0 < MICROS_VM_FILE_INSTALL_PAGE || args->a0 > MICROS_VM_FILE_RELEASE_EXIT_PAGE
        || args->a2 % MICROS_VM_FILE_PAGE_SIZE != 0
        || (args->a0 == MICROS_VM_FILE_INSTALL_PAGE ? args->a2 == 0 || args->a3 == 0 : args->a3 != 0)
        || (args->a0 == MICROS_VM_FILE_REMOVE_PAGE && args->a2 == 0)) {
        return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_ARGUMENT);
    }
    if (!micros_vm_handoff_syscall_vm_is_authorized(vm, registry, context->objects, context)
        || micros_privilege_profile_resolve(registry, MICROS_PRIVILEGE_PROFILE_VM, &profile) != MICROS_ENDPOINT_OK
        || (profile->kernel_operations & MICROS_KERNEL_OPERATION_VM_FILE) == 0) {
        return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_UNAUTHORIZED);
    }
    if (micros_vm_handoff_runtime_validate_command(bootstrap, registry, context->objects) != MICROS_VM_HANDOFF_OK) {
        return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }
    vfs = micros_bootstrap_control_find_binding(bootstrap, MICROS_VFS_SERVICE_ID);
    pm = micros_bootstrap_control_find_binding(bootstrap, bootstrap->plan.pm_service_id);
    if (vfs == NULL || pm == NULL) {
        return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }
    return micros_vm_handoff_syscall_return_result(frame,
        file_page_transition(context, args, vm, registry, vfs->endpoint, pm->endpoint));
}

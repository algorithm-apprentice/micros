#include "kernel/vm/vm_dynamic_syscall.h"

#include "arch/riscv64/mmu.h"
#include "arch/riscv64/platform.h"
#include "kernel/boot/bootstrap_runtime.h"
#include "kernel/device/device_runtime.h"
#include "kernel/grant/grant_ext.h"
#include "kernel/grant/grant_ext_runtime.h"
#include "kernel/grant/grant_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/perf/perf_runtime.h"
#include "kernel/smp/smp_runtime.h"
#include "kernel/thread/thread_control_core.h"
#include "kernel/trap/trap_internal.h"
#include "kernel/vm/vm_handoff_internal.h"
#include "kernel/vm/vm_handoff_syscall_internal.h"
#include "lib/vm/vm_load_token.h"
#include "micros/grant_runtime.h"
#include "micros/ipc_core.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/scheduler.h"
#include "micros/scheduler_core.h"
#include "micros/signal.h"
#include "micros/sv39.h"
#include "micros/trap.h"
#include "micros/vfs.h"
#include "micros/vm_dynamic.h"

static bool prot_to_sv39(uint32_t prot, uint32_t *permissions_out)
{
    uint32_t perms = SV39_PERMISSION_USER;

    if (!vm_prot_is_valid(prot) || prot == VM_PROT_NONE) {
        return false;
    }
    if ((prot & VM_PROT_READ) != 0) {
        perms |= SV39_PERMISSION_READ;
    }
    if ((prot & VM_PROT_WRITE) != 0) {
        perms |= SV39_PERMISSION_WRITE;
    }
    if ((prot & VM_PROT_EXEC) != 0) {
        perms |= SV39_PERMISSION_EXECUTE;
    }
    *permissions_out = perms;
    return true;
}

static bool dynamic_va_is_valid(uint64_t va)
{
    return vm_dynamic_address_is_valid(va)
        && (va & (SV39_PAGE_SIZE - 1U)) == 0;
}

static bool dynamic_table_key_is_valid(uint64_t table_key)
{
    return table_key <= UINT32_MAX
        && vm_table_key_is_valid((uint32_t)table_key);
}

static bool target_thread_allows_vm_mutation(
    const struct vm_handoff_state *vm,
    const struct thread *thread,
    struct thread_handle thread_handle,
    uint16_t slot,
    endpoint_t endpoint,
    bool allow_exec_teardown,
    bool allow_stopped_target
)
{
    uint32_t flags = thread->runtime_flags
        & ~(THREAD_RTS_NO_QUANTUM | THREAD_RTS_SIGNAL_STOP);

    if (allow_stopped_target) {
        if ((thread->runtime_flags & THREAD_RTS_SIGNAL_STOP) != 0U) {
            return true;
        }
        if (
            flags == (THREAD_RTS_PAGEFAULT | THREAD_RTS_INACTIVE)
            && vm->faults[slot].state == VM_FAULT_STATE_PM_CLAIMED
            && vm->faults[slot].endpoint == endpoint
        ) {
            return true;
        }
    }

    if (
        flags == THREAD_RTS_IPC_REPLY
        && thread->ipc_reply_token != 0
        && thread->ipc_reply_phase == IPC_REPLY_PHASE_RETURNED
    ) {
        if (thread->ipc_reply_callee == vm->endpoint) {
            return true;
        }
        const struct bootstrap_control_state *bootstrap = bootstrap_runtime_state();
        const struct bootstrap_binding *vfs = bootstrap != NULL
            ? bootstrap_control_find_binding(bootstrap, VFS_SERVICE_ID)
            : NULL;
        if (vfs != NULL && thread->ipc_reply_callee == vfs->endpoint) {
            return true;
        }
    }
    if (
        flags == THREAD_RTS_PAGEFAULT
        && vm->faults[slot].state == VM_FAULT_STATE_CLAIMED
        && vm->faults[slot].endpoint == endpoint
    ) {
        return true;
    }
    if (allow_exec_teardown) {
        const struct pm_control_state *pm_control = pm_control_runtime_state();

        if (
            pm_control != NULL
            && pm_control->exec.phase == PM_CONTROL_EXEC_ACTIVE
            && pm_control->exec.caller_endpoint == endpoint
            && vm_handoff_syscall_process_handles_equal(pm_control->exec.caller, thread->owner)
            && pm_control->exec.caller_thread.slot == thread_handle.slot
            && pm_control->exec.caller_thread.generation == thread_handle.generation
            && flags == THREAD_RTS_INACTIVE
            && thread->ipc_reply_token == 0
        ) {
            return true;
        }
    }
    return false;
}

static bool resolve_active_target_ex(
    const struct vm_handoff_state *vm,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t endpoint_value,
    bool allow_exec_teardown,
    bool allow_stopped_target,
    struct process_handle *process_out,
    struct vm_kernel_mapping_record **mapping_out
)
{
    const struct endpoint_record *endpoint;
    const struct process *process;
    struct thread_handle threads[PROCESS_MAX_THREADS];
    size_t thread_count = 0U;
    bool allowed = false;
    struct vm_kernel_mapping_record *mapping;

    if (
        endpoint_resolve_active(registry, objects, endpoint_value, &endpoint) != ENDPOINT_OK
        || process_resolve(objects, endpoint->owner, &process) != KERNEL_OBJECT_OK
        || process->privilege_profile != PRIVILEGE_PROFILE_APPLICATION
        || !process_collect_live_threads(
               objects, endpoint->owner, threads, PROCESS_MAX_THREADS, &thread_count
           )
        || thread_count == 0U
    ) {
        return false;
    }
    for (size_t i = 0; i < thread_count; ++i) {
        const struct thread *thread;

        if (
            thread_resolve(objects, threads[i], &thread) == KERNEL_OBJECT_OK
            && vm_handoff_syscall_process_handles_equal(thread->owner, endpoint->owner)
            && target_thread_allows_vm_mutation(
                   vm, thread, threads[i], endpoint->owner.slot, endpoint_value,
                   allow_exec_teardown, allow_stopped_target
               )
        ) {
            allowed = true;
            break;
        }
    }
    if (!allowed) {
        return false;
    }
    mapping = (struct vm_kernel_mapping_record *)&vm->mappings[endpoint->owner.slot];
    if (
        mapping->phase != VM_KERNEL_MAPPING_ACTIVE
        || !vm_handoff_syscall_process_handles_equal(mapping->process, endpoint->owner)
        || process->address_space_root != mapping->root_physical_address
        || user_address_space_active_root() != vm->root_physical_address
        || process->address_space_root == vm->root_physical_address
    ) {
        return false;
    }
    *process_out = endpoint->owner;
    *mapping_out = mapping;
    return true;
}

static bool resolve_active_target(
    const struct vm_handoff_state *vm,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t endpoint_value,
    bool allow_exec_teardown,
    struct process_handle *process_out,
    struct vm_kernel_mapping_record **mapping_out
)
{
    return resolve_active_target_ex(
        vm, registry, objects, endpoint_value, allow_exec_teardown, false,
        process_out, mapping_out
    );
}

/* Caller MUST hold LOCK_DOMAIN_GRANT (rank 3) and LOCK_DOMAIN_IPC (rank 4). */
static bool target_page_is_reclaim_pinned_locked(
    const struct kernel_objects *objects,
    struct process_handle target_process,
    endpoint_t target_endpoint,
    uint64_t va
)
{
    const struct grant_registry *grants = grant_runtime_registry();
    const struct grant_ext_registry *ext_grants = grant_ext_runtime_registry();
    uint64_t page_end = va + SV39_PAGE_SIZE;

    if (device_runtime_page_is_dma_pinned(target_process, va)) {
        return true;
    }

    if (
        grants != NULL
        && grants->active_count != 0U
        && target_process.slot < PROCESS_CAPACITY
    ) {
        const struct grant_endpoint_index *root =
            &grants->participants[target_process.slot];
        grant_t cursor =
            (root->endpoint == target_endpoint) ? root->head : GRANT_NONE;
        const uint32_t slot_mask = (UINT32_C(1) << GRANT_SLOT_BITS) - 1U;
        size_t steps = 0U;

        while (cursor != GRANT_NONE && steps < GRANT_CAPACITY) {
            size_t slot = (size_t)(cursor & slot_mask);
            const struct grant_record *g = &grants->grants[slot];

            if (g->state != GRANT_SLOT_ACTIVE) {
                break;
            }
            if (g->grantor_endpoint == target_endpoint) {
                uint64_t g_base = (uint64_t)g->base;
                uint64_t g_end = (g->length > UINT64_MAX - g_base)
                    ? UINT64_MAX : (g_base + (uint64_t)g->length);

                if (g_base < page_end && g_end > va) {
                    return true;
                }
                cursor = g->grantor_link.next;
            } else if (g->grantee_endpoint == target_endpoint) {
                cursor = g->grantee_link.next;
            } else {
                break;
            }
            ++steps;
        }
    }
    if (ext_grants != NULL && ext_grants->active_count != 0U) {
        uint64_t mask = ext_grants->active_mask;

        while (mask != 0U) {
            unsigned bit = (unsigned)__builtin_ctzll(mask);
            const struct grant_ext_slot *s = &ext_grants->slots[bit];

            mask &= mask - UINT64_C(1);
            endpoint_t mem_owner = (s->kind == GRANT_EXT_KIND_MAGIC)
                ? s->target_endpoint : s->grantor_endpoint;

            if (
                s->state != GRANT_SLOT_ACTIVE
                || (s->kind != GRANT_EXT_KIND_DIRECT
                    && s->kind != GRANT_EXT_KIND_MAGIC)
                || mem_owner != target_endpoint
            ) {
                continue;
            }
            uint64_t g_base = s->base_or_offset;
            uint64_t g_end = (s->length > UINT64_MAX - g_base)
                ? UINT64_MAX : (g_base + s->length);

            if (g_base < page_end && g_end > va) {
                return true;
            }
        }
    }
    if (objects != NULL) {
        struct thread_handle threads[PROCESS_MAX_THREADS];
        size_t thread_count = 0U;

        if (process_collect_live_threads(
                objects, target_process, threads, PROCESS_MAX_THREADS, &thread_count
            )) {
            for (size_t i = 0U; i < thread_count; ++i) {
                const struct thread *t = &objects->threads[threads[i].slot];

                if (t->ipc_receive_buffer != 0U) {
                    uint64_t r_base = (uint64_t)t->ipc_receive_buffer;
                    uint64_t r_end = (sizeof(struct ipc_message) > UINT64_MAX - r_base)
                        ? UINT64_MAX : (r_base + sizeof(struct ipc_message));

                    if (r_base < page_end && r_end > va) {
                        return true;
                    }
                    /* Also pin the active stack window above user_context.sp while blocked in IPC
                     * so PM's SIGRETURN frame read (and adjacent syscall stack state) cannot fault. */
                    if (t->user_context.sp != 0U) {
                        uint64_t sp_base = t->user_context.sp;
                        uint64_t sp_span = (uint64_t)sizeof(struct signal_frame) + UINT64_C(256);
                        uint64_t sp_end = (sp_span > UINT64_MAX - sp_base)
                            ? UINT64_MAX : (sp_base + sp_span);

                        if (sp_base < page_end && sp_end > va) {
                            return true;
                        }
                    }
                }
                /* Keep the faulting thread's active stack page pinned while servicing its
                 * own VM fault to prevent single-instruction stack/data ping-pong thrashing. */
                if (
                    (t->runtime_flags & THREAD_RTS_PAGEFAULT) != 0U
                    && t->user_context.sp >= va
                    && t->user_context.sp < page_end
                ) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool target_page_is_reclaim_pinned(
    const struct kernel_objects *objects,
    struct process_handle target_process,
    endpoint_t target_endpoint,
    uint64_t va
)
{
    bool pinned;

    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    pinned = target_page_is_reclaim_pinned_locked(
        objects, target_process, target_endpoint, va
    );
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    return pinned;
}

static bool resolve_reclaim_target(
    const struct vm_handoff_state *vm,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t endpoint_value,
    struct process_handle *process_out,
    struct vm_kernel_mapping_record **mapping_out
)
{
    const struct endpoint_record *endpoint;
    const struct process *process;
    const struct pm_control_state *pm_control = pm_control_runtime_state();
    struct vm_kernel_mapping_record *mapping;

    if (
        endpoint_resolve_active(registry, objects, endpoint_value, &endpoint) != ENDPOINT_OK
        || process_resolve(objects, endpoint->owner, &process) != KERNEL_OBJECT_OK
        || process->privilege_profile != PRIVILEGE_PROFILE_APPLICATION
        || process->live_thread_count == 0U
    ) {
        return false;
    }
    if (
        pm_control != NULL
        && ((pm_control->exec.phase == PM_CONTROL_EXEC_ACTIVE
                && vm_handoff_syscall_process_handles_equal(pm_control->exec.caller, endpoint->owner))
            || (pm_control->exit.phase != PM_CONTROL_EXIT_NONE
                && vm_handoff_syscall_process_handles_equal(pm_control->exit.process, endpoint->owner)))
    ) {
        return false;
    }
    mapping = (struct vm_kernel_mapping_record *)&vm->mappings[endpoint->owner.slot];
    if (
        mapping->phase != VM_KERNEL_MAPPING_ACTIVE
        || !vm_handoff_syscall_process_handles_equal(mapping->process, endpoint->owner)
        || process->address_space_root != mapping->root_physical_address
        || user_address_space_active_root() != vm->root_physical_address
        || process->address_space_root == vm->root_physical_address
    ) {
        return false;
    }
    *process_out = endpoint->owner;
    *mapping_out = mapping;
    return true;
}

static bool resolve_exit_target(
    struct vm_handoff_state *vm,
    uint64_t exit_token,
    uint64_t load_token,
    uint64_t mapping_generation,
    struct process_handle *process_out,
    struct vm_kernel_mapping_record **mapping_out
)
{
    const struct pm_control_state *pm_control = pm_control_runtime_state();
    size_t slot;
    struct vm_kernel_mapping_record *mapping;

    if (
        pm_control == NULL
        || exit_token == 0
        || load_token == 0
        || mapping_generation == 0
        || pm_control->exit.phase != PM_CONTROL_EXIT_DETACHED
        || pm_control->exit.token != exit_token
        || pm_control->exit.load_token != load_token
        || pm_control->exit.mapping_generation != mapping_generation
        || user_address_space_active_root() != vm->root_physical_address
    ) {
        return false;
    }
    slot = vm_load_token_slot(load_token);
    if (slot >= PROCESS_CAPACITY || slot != pm_control->exit.process.slot) {
        return false;
    }
    mapping = &vm->mappings[slot];
    if (
        mapping->phase != VM_KERNEL_MAPPING_EXIT_DETACHED
        || !vm_handoff_syscall_process_handles_equal(mapping->process, pm_control->exit.process)
        || mapping->exit_token != exit_token
        || mapping->load_token != load_token
        || mapping->mapping_generation != mapping_generation
    ) {
        return false;
    }
    *process_out = mapping->process;
    *mapping_out = mapping;
    return true;
}

static bool verify_dynamic_l1_table(
    const struct vm_kernel_mapping_record *mapping,
    struct process_handle process,
    uint16_t root_index,
    uint64_t **l1_entries_out
)
{
    const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
    const uint64_t *root_entries;
    struct sv39_decoded_pte decoded;
    struct frame_owner owner;

    if (root_index >= SV39_USER_ROOT_SLOT_COUNT) {
        return false;
    }
    if (root_index == VM_STATIC_ROOT_INDEX) {
        *l1_entries_out = (uint64_t *)phys_to_virt(
            mapping->table_frames[USER_ADDRESS_SPACE_VM_TABLE_LEVEL_ONE]
        );
        return true;
    }
    if (ownership == NULL) {
        return false;
    }
    root_entries = (const uint64_t *)phys_to_virt_const(mapping->root_physical_address);
    if (
        sv39_decode_pte(root_entries[root_index], &decoded) != SV39_OK
        || decoded.kind != SV39_PTE_TABLE
        || frame_ownership_lookup(ownership, decoded.physical_address, &owner)
            != FRAME_OWNERSHIP_OK
        || owner.kind != FRAME_OWNER_PROCESS_PAGE_TABLE
        || owner.slot != process.slot
        || owner.generation != process.generation
    ) {
        return false;
    }
    *l1_entries_out = (uint64_t *)phys_to_virt(decoded.physical_address);
    return true;
}

static bool verify_dynamic_l0_table(
    const struct vm_kernel_mapping_record *mapping,
    struct process_handle process,
    uint16_t root_index,
    uint16_t middle_index,
    uint64_t **l0_entries_out
)
{
    const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
    uint64_t *middle_entries = NULL;
    struct sv39_decoded_pte decoded;
    struct frame_owner owner;

    if (
        ownership == NULL
        || !vm_table_key_is_valid(vm_table_key_for_l0(root_index, middle_index))
        || !verify_dynamic_l1_table(mapping, process, root_index, &middle_entries)
        || sv39_decode_pte(middle_entries[middle_index], &decoded) != SV39_OK
        || decoded.kind != SV39_PTE_TABLE
        || frame_ownership_lookup(ownership, decoded.physical_address, &owner)
            != FRAME_OWNERSHIP_OK
        || owner.kind != FRAME_OWNER_PROCESS_PAGE_TABLE
        || owner.slot != process.slot
        || owner.generation != process.generation
    ) {
        return false;
    }
    *l0_entries_out = (uint64_t *)phys_to_virt(decoded.physical_address);
    return true;
}

static bool verify_dynamic_leaf_absent(
    const struct vm_kernel_mapping_record *mapping,
    struct process_handle process,
    uint16_t root_index,
    uint16_t middle_index,
    uint16_t leaf_index
)
{
    const uint64_t *root_entries =
        (const uint64_t *)phys_to_virt_const(mapping->root_physical_address);
    uint64_t *l1_entries = NULL;
    uint64_t *l0_entries = NULL;

    if (root_index >= SV39_USER_ROOT_SLOT_COUNT) {
        return false;
    }
    if (root_index != VM_STATIC_ROOT_INDEX && root_entries[root_index] == 0) {
        return true;
    }
    if (!verify_dynamic_l1_table(mapping, process, root_index, &l1_entries)) {
        return false;
    }
    if (l1_entries[middle_index] == 0) {
        return true;
    }
    return verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
        && l0_entries[leaf_index] == 0;
}

static enum syscall_abi_result do_install_table(
    struct vm_kernel_mapping_record *mapping,
    struct process_handle process,
    uint32_t table_key,
    uint64_t table_pa
)
{
    uint64_t *parent_entries = NULL;
    uint16_t parent_slot = 0;
    uint64_t table_pte = 0;
    uint64_t frame_index = 0;

    if (!vm_table_key_is_valid(table_key)) {
        return SYSCALL_ABI_STATE;
    }
    if (vm_table_key_is_l1(table_key)) {
        parent_entries = (uint64_t *)phys_to_virt(mapping->root_physical_address);
        parent_slot = vm_table_key_l1_root(table_key);
    } else {
        uint16_t root_index = vm_table_key_l0_root(table_key);

        if (!verify_dynamic_l1_table(mapping, process, root_index, &parent_entries)) {
            return SYSCALL_ABI_STATE;
        }
        parent_slot = vm_table_key_l0_middle(table_key);
    }
    if (
        parent_entries[parent_slot] != 0
        || sv39_make_table_pte(table_pa, &table_pte) != SV39_OK
        || frame_ownership_runtime_dynamic_table_preflight(process, table_pa, true, &frame_index)
            != FRAME_OWNERSHIP_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    vm_handoff_syscall_clear_bytes(phys_to_virt(table_pa), SV39_PAGE_SIZE);
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    frame_ownership_runtime_dynamic_table_commit(process, frame_index, true);
    parent_entries[parent_slot] = table_pte;
    ++mapping->dynamic_table_count;
    riscv_publish_page_table_mm_locked();
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static enum syscall_abi_result do_remove_table(
    struct vm_kernel_mapping_record *mapping,
    struct process_handle process,
    uint32_t table_key,
    uint64_t expected_table_pa
)
{
    uint64_t *parent_entries = NULL;
    uint16_t parent_slot = 0;
    struct sv39_decoded_pte decoded;
    const uint64_t *child_entries;
    uint64_t frame_index = 0;

    if (!vm_table_key_is_valid(table_key) || mapping->dynamic_table_count == 0) {
        return SYSCALL_ABI_STATE;
    }
    if (vm_table_key_is_l1(table_key)) {
        parent_entries = (uint64_t *)phys_to_virt(mapping->root_physical_address);
        parent_slot = vm_table_key_l1_root(table_key);
    } else {
        uint16_t root_index = vm_table_key_l0_root(table_key);

        if (!verify_dynamic_l1_table(mapping, process, root_index, &parent_entries)) {
            return SYSCALL_ABI_STATE;
        }
        parent_slot = vm_table_key_l0_middle(table_key);
    }
    if (
        sv39_decode_pte(parent_entries[parent_slot], &decoded) != SV39_OK
        || decoded.kind != SV39_PTE_TABLE
        || decoded.physical_address != expected_table_pa
    ) {
        return SYSCALL_ABI_STATE;
    }
    child_entries = (const uint64_t *)phys_to_virt_const(expected_table_pa);
    for (size_t i = 0; i < SV39_TABLE_ENTRY_COUNT; ++i) {
        if (child_entries[i] != 0) {
            return SYSCALL_ABI_STATE;
        }
    }
    if (
        frame_ownership_runtime_dynamic_table_preflight(process, expected_table_pa, false, &frame_index)
            != FRAME_OWNERSHIP_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    parent_entries[parent_slot] = 0;
    riscv_publish_page_table_mm_locked();
    frame_ownership_runtime_dynamic_table_commit(process, frame_index, false);
    --mapping->dynamic_table_count;
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static enum syscall_abi_result do_map_page(
    const struct vm_handoff_state *vm,
    struct vm_kernel_mapping_record *mapping,
    struct process_handle process,
    uint64_t va,
    uint64_t pa,
    uint32_t prot,
    uint32_t flags,
    uint64_t source_va
)
{
    uint16_t root_index = (uint16_t)((va >> 30) & UINT64_C(0x1ff));
    uint16_t middle_index = (uint16_t)((va >> 21) & UINT64_C(0x1ff));
    uint16_t leaf_index = (uint16_t)((va >> 12) & UINT64_C(0x1ff));
    uint64_t *l0_entries = NULL;
    uint32_t sv39_perms = 0;
    uint64_t leaf_pte = 0;
    uint64_t frame_index = 0;
    const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
    struct frame_owner owner;
    struct vm_fixed_object_plan source_plan;
    bool is_load = flags == VM_DYNAMIC_MAP_LOAD_PRIVATE
        || flags == VM_DYNAMIC_MAP_LOAD_SHARED
        || flags == VM_DYNAMIC_MAP_OVERWRITE_SHARED;

    if (
        !dynamic_va_is_valid(va)
        || !vm_prot_is_valid(prot)
        || ownership == NULL
        || flags > VM_DYNAMIC_MAP_OVERWRITE_SHARED
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (is_load) {
        enum vm_fixed_object_error obj_err;

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        obj_err = vm_handoff_syscall_prepare_fixed_object(
            vm->process, source_va, SV39_PAGE_SIZE,
            SV39_PERMISSION_READ, &source_plan
        );
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (obj_err != VM_FIXED_OBJECT_OK) {
            return SYSCALL_ABI_MEMORY_FAULT;
        }
    } else if (source_va != 0) {
        return SYSCALL_ABI_ARGUMENT;
    }

    if (flags == VM_DYNAMIC_MAP_OVERWRITE_SHARED) {
        if (
            frame_ownership_lookup(ownership, pa, &owner) != FRAME_OWNERSHIP_OK
            || owner.kind != FRAME_OWNER_VM_SHARED_RW
            || owner.slot != 0
            || owner.generation == 0
            || owner.reserved != 0
        ) {
            return SYSCALL_ABI_STATE;
        }
        if (prot != VM_PROT_NONE) {
            struct sv39_decoded_pte current;

            if (
                mapping->shared_mapped_count == 0
                || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
                || sv39_decode_pte(l0_entries[leaf_index], &current) != SV39_OK
                || current.kind != SV39_PTE_LEAF
                || current.physical_address != pa
            ) {
                return SYSCALL_ABI_STATE;
            }
        } else {
            if (
                mapping->shared_hidden_count == 0
                || !verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)
            ) {
                return SYSCALL_ABI_STATE;
            }
        }
        vm_handoff_syscall_read_fixed_object_prevalidated(
            &source_plan, phys_to_virt(pa)
        );
        riscv_publish_instructions();
        return SYSCALL_ABI_OK;
    }

    if (
        flags == VM_DYNAMIC_MAP_SHARED_NEW
        || flags == VM_DYNAMIC_MAP_SHARED_ATTACH
        || flags == VM_DYNAMIC_MAP_LOAD_SHARED
    ) {
        if (prot != VM_PROT_NONE) {
            if (
                !prot_to_sv39(prot, &sv39_perms)
                || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
                || l0_entries[leaf_index] != 0
                || sv39_make_leaf_pte(pa, sv39_perms, &leaf_pte) != SV39_OK
            ) {
                return SYSCALL_ABI_STATE;
            }
        } else {
            if (!verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)) {
                return SYSCALL_ABI_STATE;
            }
        }
        if (flags == VM_DYNAMIC_MAP_SHARED_ATTACH) {
            if (frame_ownership_runtime_shared_rw_attach_preflight(pa, &frame_index)
                != FRAME_OWNERSHIP_OK) {
                return SYSCALL_ABI_STATE;
            }
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            frame_ownership_runtime_shared_rw_attach_commit(frame_index);
        } else {
            if (frame_ownership_runtime_shared_rw_create_preflight(pa, &frame_index)
                != FRAME_OWNERSHIP_OK) {
                return SYSCALL_ABI_STATE;
            }
            if (flags == VM_DYNAMIC_MAP_SHARED_NEW) {
                vm_handoff_syscall_clear_bytes(phys_to_virt(pa), SV39_PAGE_SIZE);
            } else {
                vm_handoff_syscall_read_fixed_object_prevalidated(
                    &source_plan, phys_to_virt(pa)
                );
            }
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            frame_ownership_runtime_shared_rw_create_commit(frame_index);
        }
        if (prot != VM_PROT_NONE) {
            l0_entries[leaf_index] = leaf_pte;
            ++mapping->shared_mapped_count;
            riscv_publish_page_table_mm_locked();
            if ((prot & VM_PROT_EXEC) != 0) {
                riscv_publish_instructions_mm_locked();
            }
        } else {
            ++mapping->shared_hidden_count;
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_OK;
    }

    if (flags == VM_DYNAMIC_MAP_LOAD_PRIVATE) {
        enum frame_owner_kind to_kind =
            prot == VM_PROT_NONE ? FRAME_OWNER_VM_HIDDEN : FRAME_OWNER_VM_WIRED;

        if (prot != VM_PROT_NONE) {
            if (
                !prot_to_sv39(prot, &sv39_perms)
                || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
                || l0_entries[leaf_index] != 0
                || sv39_make_leaf_pte(pa, sv39_perms, &leaf_pte) != SV39_OK
            ) {
                return SYSCALL_ABI_STATE;
            }
        } else {
            if (!verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)) {
                return SYSCALL_ABI_STATE;
            }
        }
        if (frame_ownership_runtime_dynamic_page_preflight(
                process, pa, FRAME_OWNER_FREE, to_kind, &frame_index)
            != FRAME_OWNERSHIP_OK) {
            return SYSCALL_ABI_STATE;
        }
        vm_handoff_syscall_read_fixed_object_prevalidated(
            &source_plan, phys_to_virt(pa)
        );
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        frame_ownership_runtime_dynamic_page_commit(
            process, frame_index, FRAME_OWNER_FREE, to_kind
        );
        if (prot != VM_PROT_NONE) {
            l0_entries[leaf_index] = leaf_pte;
            ++mapping->dynamic_page_count;
            riscv_publish_page_table_mm_locked();
            if ((prot & VM_PROT_EXEC) != 0) {
                riscv_publish_instructions_mm_locked();
            }
        } else {
            ++mapping->hidden_page_count;
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_OK;
    }

    bool restore = flags == VM_DYNAMIC_MAP_RESTORE_HIDDEN;
    if (
        !prot_to_sv39(prot, &sv39_perms)
        || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
        || l0_entries[leaf_index] != 0
        || sv39_make_leaf_pte(pa, sv39_perms, &leaf_pte) != SV39_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (
        restore
        && frame_ownership_lookup(ownership, pa, &owner) == FRAME_OWNERSHIP_OK
        && (owner.kind == FRAME_OWNER_VM_SHARED
            || owner.kind == FRAME_OWNER_VM_SHARED_RW)
        && owner.slot == 0
        && owner.generation != 0
        && owner.reserved == 0
    ) {
        if (
            mapping->shared_hidden_count == 0
            || (owner.kind == FRAME_OWNER_VM_SHARED && (prot & VM_PROT_WRITE) != 0)
        ) {
            return SYSCALL_ABI_STATE;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        l0_entries[leaf_index] = leaf_pte;
        --mapping->shared_hidden_count;
        ++mapping->shared_mapped_count;
        riscv_publish_page_table_mm_locked();
        if ((prot & VM_PROT_EXEC) != 0) {
            riscv_publish_instructions_mm_locked();
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_OK;
    }

    enum frame_owner_kind from_kind =
        restore ? FRAME_OWNER_VM_HIDDEN : FRAME_OWNER_FREE;
    if (
        (restore && mapping->hidden_page_count == 0)
        || frame_ownership_runtime_dynamic_page_preflight(
               process, pa, from_kind, FRAME_OWNER_VM_WIRED, &frame_index
           ) != FRAME_OWNERSHIP_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (!restore) {
        vm_handoff_syscall_clear_bytes(phys_to_virt(pa), SV39_PAGE_SIZE);
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    frame_ownership_runtime_dynamic_page_commit(
        process, frame_index, from_kind, FRAME_OWNER_VM_WIRED
    );
    l0_entries[leaf_index] = leaf_pte;
    if (restore) {
        --mapping->hidden_page_count;
    }
    ++mapping->dynamic_page_count;
    riscv_publish_page_table_mm_locked();
    if ((prot & VM_PROT_EXEC) != 0) {
        riscv_publish_instructions_mm_locked();
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static enum syscall_abi_result do_protect_page(
    const struct kernel_objects *objects,
    struct vm_kernel_mapping_record *mapping,
    struct process_handle process,
    endpoint_t target_endpoint,
    bool reclaim_age,
    uint64_t va,
    uint64_t expected_pa,
    uint32_t new_prot
)
{
    uint16_t root_index = (uint16_t)((va >> 30) & UINT64_C(0x1ff));
    uint16_t middle_index = (uint16_t)((va >> 21) & UINT64_C(0x1ff));
    uint16_t leaf_index = (uint16_t)((va >> 12) & UINT64_C(0x1ff));
    uint64_t *l0_entries = NULL;
    struct sv39_decoded_pte current;
    const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
    struct frame_owner owner;

    if (
        !dynamic_va_is_valid(va)
        || !vm_prot_is_valid(new_prot)
        || ownership == NULL
        || device_runtime_page_is_dma_pinned(process, va)
        || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
        || sv39_decode_pte(l0_entries[leaf_index], &current) != SV39_OK
        || current.kind != SV39_PTE_LEAF
        || current.physical_address != expected_pa
        || frame_ownership_lookup(ownership, expected_pa, &owner) != FRAME_OWNERSHIP_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (
        (owner.kind == FRAME_OWNER_VM_SHARED
         || owner.kind == FRAME_OWNER_VM_SHARED_RW)
        && owner.slot == 0
        && owner.generation != 0
        && owner.reserved == 0
    ) {
        bool is_cow = owner.kind == FRAME_OWNER_VM_SHARED;

        if (mapping->shared_mapped_count == 0
            || (is_cow && (current.permissions & SV39_PERMISSION_WRITE) != 0)) {
            return SYSCALL_ABI_STATE;
        }
        if (new_prot == VM_PROT_NONE) {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            if (reclaim_age) {
                smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
                smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
                if (target_page_is_reclaim_pinned_locked(objects, process, target_endpoint, va)) {
                    smp_domain_lock_release(LOCK_DOMAIN_IPC);
                    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
                    smp_domain_lock_release(LOCK_DOMAIN_MM);
                    return SYSCALL_ABI_WOULD_BLOCK;
                }
                l0_entries[leaf_index] = 0;
                smp_domain_lock_release(LOCK_DOMAIN_IPC);
                smp_domain_lock_release(LOCK_DOMAIN_GRANT);
            } else {
                l0_entries[leaf_index] = 0;
            }
            riscv_publish_page_table_mm_locked();
            --mapping->shared_mapped_count;
            ++mapping->shared_hidden_count;
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return SYSCALL_ABI_OK;
        }
        uint32_t sv39_perms = 0;
        uint64_t leaf_pte = 0;
        if (
            (is_cow && (new_prot & VM_PROT_WRITE) != 0)
            || !prot_to_sv39(new_prot, &sv39_perms)
            || sv39_make_leaf_pte(expected_pa, sv39_perms, &leaf_pte) != SV39_OK
        ) {
            return SYSCALL_ABI_STATE;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        l0_entries[leaf_index] = leaf_pte;
        riscv_publish_page_table_mm_locked();
        if ((new_prot & VM_PROT_EXEC) != 0) {
            riscv_publish_instructions_mm_locked();
        }
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_OK;
    }

    if (mapping->dynamic_page_count == 0) {
        return SYSCALL_ABI_STATE;
    }
    if (new_prot == VM_PROT_NONE) {
        uint64_t frame_index = 0;

        if (
            frame_ownership_runtime_dynamic_page_preflight(
                process, expected_pa, FRAME_OWNER_VM_WIRED,
                FRAME_OWNER_VM_HIDDEN, &frame_index
            ) != FRAME_OWNERSHIP_OK
        ) {
            return SYSCALL_ABI_STATE;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        if (reclaim_age) {
            smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
            smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
            if (target_page_is_reclaim_pinned_locked(objects, process, target_endpoint, va)) {
                smp_domain_lock_release(LOCK_DOMAIN_IPC);
                smp_domain_lock_release(LOCK_DOMAIN_GRANT);
                smp_domain_lock_release(LOCK_DOMAIN_MM);
                return SYSCALL_ABI_WOULD_BLOCK;
            }
            l0_entries[leaf_index] = 0;
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        } else {
            l0_entries[leaf_index] = 0;
        }
        riscv_publish_page_table_mm_locked();
        frame_ownership_runtime_dynamic_page_commit(
            process, frame_index, FRAME_OWNER_VM_WIRED, FRAME_OWNER_VM_HIDDEN
        );
        --mapping->dynamic_page_count;
        ++mapping->hidden_page_count;
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_OK;
    }

    uint32_t sv39_perms = 0;
    uint64_t leaf_pte = 0;

    if (
        !prot_to_sv39(new_prot, &sv39_perms)
        || owner.kind != FRAME_OWNER_VM_WIRED
        || owner.slot != process.slot
        || owner.generation != process.generation
        || sv39_make_leaf_pte(expected_pa, sv39_perms, &leaf_pte) != SV39_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    l0_entries[leaf_index] = leaf_pte;
    riscv_publish_page_table_mm_locked();
    if ((new_prot & VM_PROT_EXEC) != 0) {
        riscv_publish_instructions_mm_locked();
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static enum syscall_abi_result do_unmap_page(
    struct vm_kernel_mapping_record *mapping,
    struct process_handle process,
    uint64_t va,
    uint64_t expected_pa,
    uint32_t flags
)
{
    uint16_t root_index = (uint16_t)((va >> 30) & UINT64_C(0x1ff));
    uint16_t middle_index = (uint16_t)((va >> 21) & UINT64_C(0x1ff));
    uint16_t leaf_index = (uint16_t)((va >> 12) & UINT64_C(0x1ff));
    uint64_t frame_index = 0;
    const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
    struct frame_owner owner;

    if (
        !dynamic_va_is_valid(va)
        || ownership == NULL
        || device_runtime_page_is_dma_pinned(process, va)
        || frame_ownership_lookup(ownership, expected_pa, &owner) != FRAME_OWNERSHIP_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (
        (owner.kind == FRAME_OWNER_VM_SHARED
         || owner.kind == FRAME_OWNER_VM_SHARED_RW)
        && owner.slot == 0
        && owner.generation != 0
        && owner.reserved == 0
    ) {
        bool is_cow = owner.kind == FRAME_OWNER_VM_SHARED;

        if (flags == VM_DYNAMIC_UNMAP_HIDDEN) {
            if (
                mapping->shared_hidden_count == 0
                || !verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)
            ) {
                return SYSCALL_ABI_STATE;
            }
            if (frame_ownership_runtime_shared_release_preflight(expected_pa, &frame_index)
                != FRAME_OWNERSHIP_OK) {
                return SYSCALL_ABI_STATE;
            }
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            frame_ownership_runtime_shared_release_commit(frame_index);
            --mapping->shared_hidden_count;
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return SYSCALL_ABI_OK;
        }
        if (flags != VM_DYNAMIC_UNMAP_MAPPED || mapping->shared_mapped_count == 0) {
            return SYSCALL_ABI_STATE;
        }
        uint64_t *l0_entries = NULL;
        struct sv39_decoded_pte current;
        if (
            !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
            || sv39_decode_pte(l0_entries[leaf_index], &current) != SV39_OK
            || current.kind != SV39_PTE_LEAF
            || current.physical_address != expected_pa
            || (is_cow && (current.permissions & SV39_PERMISSION_WRITE) != 0)
            || frame_ownership_runtime_shared_release_preflight(expected_pa, &frame_index)
                != FRAME_OWNERSHIP_OK
        ) {
            return SYSCALL_ABI_STATE;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        l0_entries[leaf_index] = 0;
        riscv_publish_page_table_mm_locked();
        frame_ownership_runtime_shared_release_commit(frame_index);
        --mapping->shared_mapped_count;
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_OK;
    }

    if (flags == VM_DYNAMIC_UNMAP_HIDDEN) {
        if (
            mapping->hidden_page_count == 0
            || !verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)
        ) {
            return SYSCALL_ABI_STATE;
        }
        if (
            frame_ownership_runtime_dynamic_page_preflight(
                process, expected_pa, FRAME_OWNER_VM_HIDDEN,
                FRAME_OWNER_FREE, &frame_index
            ) != FRAME_OWNERSHIP_OK
        ) {
            return SYSCALL_ABI_STATE;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        frame_ownership_runtime_dynamic_page_commit(
            process, frame_index, FRAME_OWNER_VM_HIDDEN, FRAME_OWNER_FREE
        );
        --mapping->hidden_page_count;
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_OK;
    }
    if (flags != VM_DYNAMIC_UNMAP_MAPPED || mapping->dynamic_page_count == 0) {
        return SYSCALL_ABI_STATE;
    }
    uint64_t *l0_entries = NULL;
    struct sv39_decoded_pte current;
    if (
        !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
        || sv39_decode_pte(l0_entries[leaf_index], &current) != SV39_OK
        || current.kind != SV39_PTE_LEAF
        || current.physical_address != expected_pa
        || frame_ownership_runtime_dynamic_page_preflight(
               process, expected_pa, FRAME_OWNER_VM_WIRED,
               FRAME_OWNER_FREE, &frame_index
           ) != FRAME_OWNERSHIP_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    l0_entries[leaf_index] = 0;
    riscv_publish_page_table_mm_locked();
    frame_ownership_runtime_dynamic_page_commit(
        process, frame_index, FRAME_OWNER_VM_WIRED, FRAME_OWNER_FREE
    );
    --mapping->dynamic_page_count;
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static enum syscall_abi_result do_evict_page(
    const struct vm_handoff_state *vm,
    const struct kernel_objects *objects,
    struct vm_kernel_mapping_record *mapping,
    struct process_handle process,
    endpoint_t target_endpoint,
    uint64_t va,
    uint64_t expected_pa,
    uint32_t flags,
    uint64_t dst_va
)
{
    uint16_t root_index = (uint16_t)((va >> 30) & UINT64_C(0x1ff));
    uint16_t middle_index = (uint16_t)((va >> 21) & UINT64_C(0x1ff));
    uint16_t leaf_index = (uint16_t)((va >> 12) & UINT64_C(0x1ff));
    uint64_t frame_index = 0;
    const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
    struct frame_owner owner;
    struct vm_fixed_object_plan dst_plan;

    if (
        !dynamic_va_is_valid(va)
        || ownership == NULL
        || (flags != VM_DYNAMIC_EVICT_MAPPED && flags != VM_DYNAMIC_EVICT_HIDDEN)
        || dst_va == 0
    ) {
        return SYSCALL_ABI_ARGUMENT;
    }
    {
        enum vm_fixed_object_error obj_err;

        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        obj_err = vm_handoff_syscall_prepare_fixed_object(
            vm->process, dst_va, SV39_PAGE_SIZE,
            SV39_PERMISSION_WRITE, &dst_plan
        );
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        if (obj_err != VM_FIXED_OBJECT_OK) {
            return SYSCALL_ABI_MEMORY_FAULT;
        }
    }
    if (target_page_is_reclaim_pinned(objects, process, target_endpoint, va)) {
        return SYSCALL_ABI_WOULD_BLOCK;
    }
    if (frame_ownership_lookup(ownership, expected_pa, &owner) != FRAME_OWNERSHIP_OK) {
        return SYSCALL_ABI_STATE;
    }
    if (flags == VM_DYNAMIC_EVICT_HIDDEN) {
        if (
            mapping->hidden_page_count == 0
            || owner.kind != FRAME_OWNER_VM_HIDDEN
            || owner.slot != process.slot
            || owner.generation != process.generation
            || !verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)
        ) {
            return SYSCALL_ABI_STATE;
        }
        if (
            frame_ownership_runtime_dynamic_page_preflight(
                process, expected_pa, FRAME_OWNER_VM_HIDDEN,
                FRAME_OWNER_FREE, &frame_index
            ) != FRAME_OWNERSHIP_OK
        ) {
            return SYSCALL_ABI_STATE;
        }
        /* Frame is already unmapped & TLB-quiescent: copy out to VM, zero frame, release. */
        vm_handoff_syscall_write_fixed_object_prevalidated(
            &dst_plan, phys_to_virt_const(expected_pa)
        );
        vm_handoff_syscall_clear_bytes(phys_to_virt(expected_pa), SV39_PAGE_SIZE);
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        frame_ownership_runtime_dynamic_page_commit(
            process, frame_index, FRAME_OWNER_VM_HIDDEN, FRAME_OWNER_FREE
        );
        --mapping->hidden_page_count;
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_OK;
    }

    uint64_t *l0_entries = NULL;
    struct sv39_decoded_pte current;

    if (
        mapping->dynamic_page_count == 0
        || owner.kind != FRAME_OWNER_VM_WIRED
        || owner.slot != process.slot
        || owner.generation != process.generation
        || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
        || sv39_decode_pte(l0_entries[leaf_index], &current) != SV39_OK
        || current.kind != SV39_PTE_LEAF
        || current.physical_address != expected_pa
        || frame_ownership_runtime_dynamic_page_preflight(
               process, expected_pa, FRAME_OWNER_VM_WIRED,
               FRAME_OWNER_FREE, &frame_index
           ) != FRAME_OWNERSHIP_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    /* Strict SMP order: atomically verify reclaim pins + clear leaf PTE under MM->GRANT->IPC,
     * then 4-hart remote TLB shootdown -> copy quiescent page -> zero -> free under MM. */
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    smp_domain_lock_acquire(LOCK_DOMAIN_GRANT);
    smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
    if (target_page_is_reclaim_pinned_locked(objects, process, target_endpoint, va)) {
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
        smp_domain_lock_release(LOCK_DOMAIN_GRANT);
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_WOULD_BLOCK;
    }
    l0_entries[leaf_index] = 0;
    smp_domain_lock_release(LOCK_DOMAIN_IPC);
    smp_domain_lock_release(LOCK_DOMAIN_GRANT);
    riscv_publish_page_table_mm_locked();
    vm_handoff_syscall_write_fixed_object_prevalidated(
        &dst_plan, phys_to_virt_const(expected_pa)
    );
    vm_handoff_syscall_clear_bytes(phys_to_virt(expected_pa), SV39_PAGE_SIZE);
    frame_ownership_runtime_dynamic_page_commit(
        process, frame_index, FRAME_OWNER_VM_WIRED, FRAME_OWNER_FREE
    );
    --mapping->dynamic_page_count;
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static bool resolve_fork_prepared_child(
    struct vm_handoff_state *vm,
    const struct endpoint_registry *registry,
    const struct kernel_objects *objects,
    endpoint_t parent_endpoint,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    struct process_handle *parent_process_out,
    struct vm_kernel_mapping_record **parent_mapping_out,
    struct process_handle *child_process_out,
    struct vm_kernel_mapping_record **child_mapping_out
)
{
    const struct pm_control_state *pm_control = pm_control_runtime_state();
    struct process_handle child_proc;
    struct vm_kernel_mapping_record *child_map;

    if (
        pm_control == NULL
        || child_load_token == 0
        || child_mapping_generation == 0
        || pm_control->prepared.token == 0
        || pm_control->prepared.fork_parent_endpoint == 0
        || pm_control->prepared.load_token != child_load_token
        || pm_control->prepared.mapping_generation != child_mapping_generation
        || vm->load.phase != VM_LOAD_PHASE_FROZEN
        || vm->load.load_token != child_load_token
        || user_address_space_active_root() != vm->root_physical_address
    ) {
        return false;
    }
    child_proc = pm_control->prepared.process;
    if (child_proc.slot >= PROCESS_CAPACITY) {
        return false;
    }
    child_map = &vm->mappings[child_proc.slot];
    if (
        child_map->phase != VM_KERNEL_MAPPING_PREPARED
        || !vm_handoff_syscall_process_handles_equal(child_map->process, child_proc)
        || child_map->load_token != child_load_token
        || child_map->mapping_generation != child_mapping_generation
    ) {
        return false;
    }
    if (parent_endpoint != ENDPOINT_NONE) {
        const struct endpoint_record *endpoint;
        const struct process *parent_proc;
        struct thread_handle parent_thread_handle = {0, 0};
        const struct thread *parent_thread;
        struct vm_kernel_mapping_record *parent_map;
        uint32_t flags;

        if (
            pm_control->prepared.fork_parent_endpoint != parent_endpoint
            || endpoint_resolve_active(registry, objects, parent_endpoint, &endpoint)
                != ENDPOINT_OK
            || endpoint->owner.slot == child_proc.slot
            || process_resolve(objects, endpoint->owner, &parent_proc)
                != KERNEL_OBJECT_OK
            || parent_proc->privilege_profile != PRIVILEGE_PROFILE_APPLICATION
            || !process_find_ipc_reply_thread(
                   objects, endpoint->owner, pm_control->endpoint, &parent_thread_handle
               )
            || thread_resolve(objects, parent_thread_handle, &parent_thread)
                != KERNEL_OBJECT_OK
            || !vm_handoff_syscall_process_handles_equal(parent_thread->owner, endpoint->owner)
        ) {
            return false;
        }
        flags = parent_thread->runtime_flags
            & ~(THREAD_RTS_NO_QUANTUM | THREAD_RTS_SIGNAL_STOP);
        if (
            flags != THREAD_RTS_IPC_REPLY
            || parent_thread->ipc_reply_callee != pm_control->endpoint
            || parent_thread->ipc_reply_token == 0
            || parent_thread->ipc_reply_phase != IPC_REPLY_PHASE_RETURNED
            || parent_thread->ipc_delivery_pending
        ) {
            return false;
        }
        parent_map = &vm->mappings[endpoint->owner.slot];
        if (
            parent_map->phase != VM_KERNEL_MAPPING_ACTIVE
            || !vm_handoff_syscall_process_handles_equal(parent_map->process, endpoint->owner)
            || parent_proc->address_space_root != parent_map->root_physical_address
        ) {
            return false;
        }
        *parent_process_out = endpoint->owner;
        *parent_mapping_out = parent_map;
    }
    *child_process_out = child_proc;
    *child_mapping_out = child_map;
    return true;
}

static enum syscall_abi_result do_fork_share_page(
    struct vm_kernel_mapping_record *parent_mapping,
    struct process_handle parent_process,
    struct vm_kernel_mapping_record *child_mapping,
    struct process_handle child_process,
    uint64_t va,
    uint64_t pa,
    uint32_t flags
)
{
    uint16_t root_index = (uint16_t)((va >> 30) & UINT64_C(0x1ff));
    uint16_t middle_index = (uint16_t)((va >> 21) & UINT64_C(0x1ff));
    uint16_t leaf_index = (uint16_t)((va >> 12) & UINT64_C(0x1ff));
    uint64_t frame_index = 0;
    bool promoted = false;
    bool mapped;

    const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
    struct frame_owner owner;

    if (
        !dynamic_va_is_valid(va)
        || ownership == NULL
        || device_runtime_page_is_dma_pinned(parent_process, va)
        || (flags != VM_DYNAMIC_FORK_SHARE_MAPPED
            && flags != VM_DYNAMIC_FORK_SHARE_HIDDEN)
    ) {
        return SYSCALL_ABI_STATE;
    }
    mapped = flags == VM_DYNAMIC_FORK_SHARE_MAPPED;
    if (
        frame_ownership_lookup(ownership, pa, &owner) == FRAME_OWNERSHIP_OK
        && owner.kind == FRAME_OWNER_VM_SHARED_RW
        && owner.slot == 0
        && owner.generation != 0
        && owner.reserved == 0
    ) {
        if (frame_ownership_runtime_shared_rw_attach_preflight(pa, &frame_index)
            != FRAME_OWNERSHIP_OK) {
            return SYSCALL_ABI_STATE;
        }
        if (mapped) {
            uint64_t *parent_l0 = NULL;
            uint64_t *child_l0 = NULL;
            struct sv39_decoded_pte parent_leaf;

            if (
                parent_mapping->shared_mapped_count == 0
                || !verify_dynamic_l0_table(parent_mapping, parent_process, root_index, middle_index, &parent_l0)
                || !verify_dynamic_l0_table(child_mapping, child_process, root_index, middle_index, &child_l0)
                || sv39_decode_pte(parent_l0[leaf_index], &parent_leaf) != SV39_OK
                || parent_leaf.kind != SV39_PTE_LEAF
                || parent_leaf.physical_address != pa
                || child_l0[leaf_index] != 0
            ) {
                return SYSCALL_ABI_STATE;
            }
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            frame_ownership_runtime_shared_rw_attach_commit(frame_index);
            child_l0[leaf_index] = parent_l0[leaf_index];
            ++child_mapping->shared_mapped_count;
            riscv_publish_page_table_mm_locked();
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return SYSCALL_ABI_OK;
        }
        if (
            parent_mapping->shared_hidden_count == 0
            || !verify_dynamic_leaf_absent(parent_mapping, parent_process, root_index, middle_index, leaf_index)
            || !verify_dynamic_leaf_absent(child_mapping, child_process, root_index, middle_index, leaf_index)
        ) {
            return SYSCALL_ABI_STATE;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        frame_ownership_runtime_shared_rw_attach_commit(frame_index);
        ++child_mapping->shared_hidden_count;
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_OK;
    }
    if (
        frame_ownership_runtime_shared_share_preflight(
            parent_process, pa, mapped, &frame_index, &promoted
        ) != FRAME_OWNERSHIP_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (mapped) {
        uint64_t *parent_l0 = NULL;
        uint64_t *child_l0 = NULL;
        struct sv39_decoded_pte parent_leaf;
        uint32_t ro_perms;
        uint64_t ro_pte = 0;

        if (
            !verify_dynamic_l0_table(parent_mapping, parent_process, root_index, middle_index, &parent_l0)
            || !verify_dynamic_l0_table(child_mapping, child_process, root_index, middle_index, &child_l0)
            || sv39_decode_pte(parent_l0[leaf_index], &parent_leaf) != SV39_OK
            || parent_leaf.kind != SV39_PTE_LEAF
            || parent_leaf.physical_address != pa
            || child_l0[leaf_index] != 0
            || (promoted
                ? parent_mapping->dynamic_page_count == 0
                : (parent_mapping->shared_mapped_count == 0
                    || (parent_leaf.permissions & SV39_PERMISSION_WRITE) != 0))
        ) {
            return SYSCALL_ABI_STATE;
        }
        ro_perms = parent_leaf.permissions & ~SV39_PERMISSION_WRITE;
        if (sv39_make_leaf_pte(pa, ro_perms, &ro_pte) != SV39_OK) {
            return SYSCALL_ABI_STATE;
        }
        smp_domain_lock_acquire(LOCK_DOMAIN_MM);
        frame_ownership_runtime_shared_share_commit(frame_index, promoted, true);
        parent_l0[leaf_index] = ro_pte;
        child_l0[leaf_index] = ro_pte;
        if (promoted) {
            --parent_mapping->dynamic_page_count;
            ++parent_mapping->shared_mapped_count;
        }
        ++child_mapping->shared_mapped_count;
        riscv_publish_page_table_mm_locked();
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_OK;
    }

    if (
        (promoted ? parent_mapping->hidden_page_count == 0 : parent_mapping->shared_hidden_count == 0)
        || !verify_dynamic_leaf_absent(parent_mapping, parent_process, root_index, middle_index, leaf_index)
        || !verify_dynamic_leaf_absent(child_mapping, child_process, root_index, middle_index, leaf_index)
    ) {
        return SYSCALL_ABI_STATE;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    frame_ownership_runtime_shared_share_commit(frame_index, promoted, false);
    if (promoted) {
        --parent_mapping->hidden_page_count;
        ++parent_mapping->shared_hidden_count;
    }
    ++child_mapping->shared_hidden_count;
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static enum syscall_abi_result do_cow_split(
    struct vm_kernel_mapping_record *mapping,
    struct process_handle process,
    uint64_t va,
    uint64_t old_pa,
    uint64_t new_pa,
    uint32_t new_prot,
    uint32_t flags
)
{
    uint16_t root_index = (uint16_t)((va >> 30) & UINT64_C(0x1ff));
    uint16_t middle_index = (uint16_t)((va >> 21) & UINT64_C(0x1ff));
    uint16_t leaf_index = (uint16_t)((va >> 12) & UINT64_C(0x1ff));
    uint64_t *l0_entries = NULL;
    uint32_t sv39_perms = 0;
    uint64_t leaf_pte = 0;
    uint64_t old_index = 0;
    uint64_t new_index = 0;
    bool from_mapped;

    if (
        !dynamic_va_is_valid(va)
        || !prot_to_sv39(new_prot, &sv39_perms)
        || (flags != VM_DYNAMIC_COW_PTRACE_MAPPED && (new_prot & VM_PROT_WRITE) == 0)
        || (flags != VM_DYNAMIC_COW_FROM_MAPPED
            && flags != VM_DYNAMIC_COW_FROM_HIDDEN
            && flags != VM_DYNAMIC_COW_PTRACE_MAPPED)
        || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
        || sv39_make_leaf_pte(new_pa, sv39_perms, &leaf_pte) != SV39_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    from_mapped = (flags == VM_DYNAMIC_COW_FROM_MAPPED || flags == VM_DYNAMIC_COW_PTRACE_MAPPED);
    if (from_mapped) {
        struct sv39_decoded_pte current;
        if (
            mapping->shared_mapped_count == 0
            || sv39_decode_pte(l0_entries[leaf_index], &current) != SV39_OK
            || current.kind != SV39_PTE_LEAF
            || current.physical_address != old_pa
            || (current.permissions & SV39_PERMISSION_WRITE) != 0
        ) {
            return SYSCALL_ABI_STATE;
        }
    } else {
        if (mapping->shared_hidden_count == 0 || l0_entries[leaf_index] != 0) {
            return SYSCALL_ABI_STATE;
        }
    }
    if (
        frame_ownership_runtime_shared_split_preflight(
            process, old_pa, new_pa, &old_index, &new_index
        ) != FRAME_OWNERSHIP_OK
    ) {
        return SYSCALL_ABI_STATE;
    }
    if (new_pa != old_pa) {
        vm_handoff_syscall_copy_bytes(
            phys_to_virt(new_pa), phys_to_virt_const(old_pa), SV39_PAGE_SIZE
        );
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    frame_ownership_runtime_shared_split_commit(process, old_index, new_index);
    l0_entries[leaf_index] = leaf_pte;
    if (from_mapped) {
        --mapping->shared_mapped_count;
    } else {
        --mapping->shared_hidden_count;
    }
    ++mapping->dynamic_page_count;
    riscv_publish_page_table_mm_locked();
    if ((new_prot & VM_PROT_EXEC) != 0) {
        riscv_publish_instructions_mm_locked();
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static bool bootstrap_has_rs_service(const struct bootstrap_control_state *bootstrap)
{
    if (bootstrap == NULL || bootstrap->phase != BOOTSTRAP_PHASE_SEALED) {
        return false;
    }
    for (size_t i = 0U; i < bootstrap->entry_count; ++i) {
        if (bootstrap->manifest.entries[i].profile_id == PRIVILEGE_PROFILE_RS) {
            return true;
        }
    }
    return false;
}

static bool profile_is_recoverable_core_service(
    const struct bootstrap_control_state *bootstrap,
    uint32_t profile
)
{
    if (!bootstrap_has_rs_service(bootstrap)) {
        return false;
    }
    return profile == PRIVILEGE_PROFILE_BLK
        || profile == PRIVILEGE_PROFILE_TTY
        || profile == PRIVILEGE_PROFILE_MFS
        || profile == PRIVILEGE_PROFILE_NET
        || profile == PRIVILEGE_PROFILE_SCHED;
}

static void detach_thread_from_hart_locked(
    struct kernel_objects *objects,
    struct thread_handle thread_handle
)
{
    struct thread *thread;

    if (objects == NULL || thread_handle.slot >= THREAD_CAPACITY) {
        return;
    }
    thread = &objects->threads[thread_handle.slot];
    if (
        thread->scheduler_assigned
        && thread->scheduler_hart.slot < HART_CAPACITY
    ) {
        struct hart *owner_hart = &objects->harts[thread->scheduler_hart.slot];

        if (
            owner_hart->current_thread.slot == thread_handle.slot
            && owner_hart->current_thread.generation == thread_handle.generation
        ) {
            owner_hart->current_thread = (struct thread_handle){0U, 0U};
            owner_hart->trap.primary_stack_bottom = owner_hart->idle_primary_stack_bottom;
            owner_hart->trap.primary_stack_top = owner_hart->idle_primary_stack_top;
        }
    }
}

bool vm_dynamic_handle_user_page_fault(
    struct hart *hart,
    struct trap_frame *frame,
    uint64_t cause_code
)
{
    const struct bootstrap_control_state *bootstrap = bootstrap_runtime_state();
    struct vm_handoff_state *vm = vm_handoff_runtime_authoritative_state();
    struct kernel_objects *objects = kernel_object_runtime_authoritative_registry();
    struct endpoint_registry *registry = ipc_runtime_authoritative_registry();
    struct thread_handle current_thread;
    const struct thread *thread;
    const struct process *process;
    struct ipc_kernel_notification_plan notify_plan;
    uint16_t slot;
    uint16_t tail;

    if (
        bootstrap == NULL
        || bootstrap->phase != BOOTSTRAP_PHASE_SEALED
        || vm == NULL
        || vm->phase != VM_HANDOFF_PHASE_HANDED_OFF
        || objects == NULL
        || registry == NULL
        || hart_current_thread(
               objects, kernel_object_runtime_hart_handle(hart), &current_thread
           ) != KERNEL_OBJECT_OK
        || thread_resolve(objects, current_thread, &thread) != KERNEL_OBJECT_OK
        || process_resolve(objects, thread->owner, &process) != KERNEL_OBJECT_OK
    ) {
        return false;
    }
    if (profile_is_recoverable_core_service(bootstrap, process->privilege_profile)) {
        struct hart_handle hart_handle =
            kernel_object_runtime_hart_handle(hart);
        struct process_handle fault_owner = thread->owner;
        endpoint_t fault_endpoint = process->primary_endpoint;
        uint8_t fault_profile = (uint8_t)process->privilege_profile;
        struct grant_registry *grants = grant_runtime_authoritative_registry();

        if (
            (thread->runtime_flags & ~THREAD_RTS_NO_QUANTUM) != 0
            || !vm_dynamic_enqueue_pm_fault(
                fault_owner, current_thread, (uint32_t)cause_code
            )
        ) {
            return false;
        }
        if (
            cause_code == EXCEPTION_INSTRUCTION_PAGE_FAULT
            || cause_code == EXCEPTION_LOAD_PAGE_FAULT
            || cause_code == EXCEPTION_STORE_PAGE_FAULT
        ) {
            perf_runtime_record_page_fault(hart);
        }
        /* Detach the faulted core-service thread from this hart BEFORE tearing down its
         * endpoint so ipc_endpoint_close() sees !current_thread and runs even when no
         * other thread was runnable yet (preventing publish_idle_return() from skipping
         * teardown and immediately waking VFS/RS callers with DEAD_ENDPOINT). */
        smp_rq_lock(hart_handle.slot);
        hart->current_thread = (struct thread_handle){0U, 0U};
        hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
        hart->trap.primary_stack_top = hart->idle_primary_stack_top;
        smp_rq_unlock(hart_handle.slot);

        if (grants != NULL) {
            smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
            (void)bootstrap_runtime_teardown_faulted_core_service(
                objects, registry, grants, hart,
                fault_owner, current_thread, fault_endpoint, fault_profile
            );
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        }
        if (
            scheduler_select_captured_user_return(hart, frame)
                != SCHEDULER_OK
        ) {
            TRAP_PANIC(hart->hardware_id, "core-service-fault-return", frame);
        }
        return true;
    }
    if (
        cause_code != EXCEPTION_INSTRUCTION_PAGE_FAULT
        && cause_code != EXCEPTION_LOAD_PAGE_FAULT
        && cause_code != EXCEPTION_STORE_PAGE_FAULT
    ) {
        return false;
    }
    if (process->privilege_profile != PRIVILEGE_PROFILE_APPLICATION) {
        return false;
    }

    slot = thread->owner.slot;
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    if (
        slot >= PROCESS_CAPACITY
        || vm->mappings[slot].phase != VM_KERNEL_MAPPING_ACTIVE
        || !vm_handoff_syscall_process_handles_equal(vm->mappings[slot].process, thread->owner)
        || (thread->runtime_flags & ~THREAD_RTS_NO_QUANTUM) != 0
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return false;
    }
    if (vm->faults[slot].state != VM_FAULT_STATE_NONE) {
        /* Another sibling thread already has an in-flight fault for this process. */
        if (process->live_thread_count <= 1U) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return false;
        }
        uint32_t wait_flags =
            (vm->faults[slot].state == VM_FAULT_STATE_KILLED
                || vm->faults[slot].state == VM_FAULT_STATE_PM_CLAIMED)
                ? (THREAD_RTS_PAGEFAULT | THREAD_RTS_INACTIVE)
                : THREAD_RTS_PAGEFAULT;

        {
            uint64_t rq_mask = smp_online_slot_mask();
            enum kernel_object_error set_err;

            smp_rq_lock_mask(rq_mask);
            set_err = thread_runtime_flags_set(objects, current_thread, wait_flags);
            if (set_err == KERNEL_OBJECT_OK) {
                detach_thread_from_hart_locked(objects, current_thread);
            }
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (set_err != KERNEL_OBJECT_OK) {
                return false;
            }
        }
        perf_runtime_record_page_fault(hart);
        if (scheduler_select_captured_user_return(hart, frame) != SCHEDULER_OK) {
            TRAP_PANIC(hart->hardware_id, "vm-pagefault-return", frame);
        }
        return true;
    }
    if (
        vm->vm_fault_count >= PROCESS_CAPACITY
        || vm->last_fault_token == UINT64_MAX
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return false;
    }
    {
        uint64_t rq_mask = smp_online_slot_mask();

        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        smp_rq_lock_mask(rq_mask);
        if (
            ipc_prepare_kernel_notification(
                registry, objects, vm->endpoint, KERNEL_EVENT_VM_PAGEFAULT, &notify_plan
            ) != IPC_OK
        ) {
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return false;
        }
        if (
            thread_runtime_flags_set(objects, current_thread, THREAD_RTS_PAGEFAULT)
                != KERNEL_OBJECT_OK
        ) {
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return false;
        }
        detach_thread_from_hart_locked(objects, current_thread);

        if (objects->threads[current_thread.slot].page_faults < UINT32_MAX) {
            ++objects->threads[current_thread.slot].page_faults;
        }
        ++vm->last_fault_token;
        vm->faults[slot] = (struct vm_fault_record){
            .state = VM_FAULT_STATE_PENDING,
            .cause = (uint32_t)cause_code,
            .endpoint = process->primary_endpoint,
            .flags = 0,
            .fault_token = vm->last_fault_token,
            .fault_address = frame->stval,
            .fault_pc = frame->sepc,
            .fault_thread = current_thread,
        };
        tail = (uint16_t)((vm->vm_fault_head + vm->vm_fault_count) % PROCESS_CAPACITY);
        vm->vm_fault_queue[tail] = slot;
        ++vm->vm_fault_count;
        ipc_commit_kernel_notification_prevalidated(registry, objects, &notify_plan);
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    perf_runtime_record_page_fault(hart);

    if (scheduler_select_captured_user_return(hart, frame) != SCHEDULER_OK) {
        TRAP_PANIC(hart->hardware_id, "vm-pagefault-return", frame);
    }
    return true;
}

bool vm_dynamic_enqueue_vm_fault(
    struct process_handle owner,
    struct thread_handle thread_handle,
    uint64_t fault_address,
    uint64_t fault_pc,
    uint32_t cause_code
)
{
    const struct bootstrap_control_state *bootstrap = bootstrap_runtime_state();
    struct vm_handoff_state *vm = vm_handoff_runtime_authoritative_state();
    struct kernel_objects *objects = kernel_object_runtime_authoritative_registry();
    struct endpoint_registry *registry = ipc_runtime_authoritative_registry();
    const struct process *process;
    const struct thread *thread;
    struct ipc_kernel_notification_plan notify_plan;
    uint16_t slot = owner.slot;
    uint16_t tail;

    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    if (
        bootstrap == NULL
        || bootstrap->phase != BOOTSTRAP_PHASE_SEALED
        || vm == NULL
        || vm->phase != VM_HANDOFF_PHASE_HANDED_OFF
        || objects == NULL
        || registry == NULL
        || slot >= PROCESS_CAPACITY
        || !vm_dynamic_address_is_valid(fault_address)
        || vm->mappings[slot].phase != VM_KERNEL_MAPPING_ACTIVE
        || !vm_handoff_syscall_process_handles_equal(vm->mappings[slot].process, owner)
        || process_resolve(objects, owner, &process) != KERNEL_OBJECT_OK
        || process->privilege_profile != PRIVILEGE_PROFILE_APPLICATION
        || thread_resolve(objects, thread_handle, &thread) != KERNEL_OBJECT_OK
        || !vm_handoff_syscall_process_handles_equal(thread->owner, owner)
        || (thread->runtime_flags & ~THREAD_RTS_NO_QUANTUM) != 0
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return false;
    }
    if (vm->faults[slot].state != VM_FAULT_STATE_NONE) {
        if (process->live_thread_count <= 1U) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return false;
        }
        uint32_t wait_flags =
            (vm->faults[slot].state == VM_FAULT_STATE_KILLED
                || vm->faults[slot].state == VM_FAULT_STATE_PM_CLAIMED)
                ? (THREAD_RTS_PAGEFAULT | THREAD_RTS_INACTIVE)
                : THREAD_RTS_PAGEFAULT;

        {
            uint64_t rq_mask = smp_online_slot_mask();
            enum kernel_object_error set_err;

            smp_rq_lock_mask(rq_mask);
            set_err = thread_runtime_flags_set(objects, thread_handle, wait_flags);
            if (set_err == KERNEL_OBJECT_OK) {
                detach_thread_from_hart_locked(objects, thread_handle);
            }
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return set_err == KERNEL_OBJECT_OK;
        }
    }
    if (
        vm->vm_fault_count >= PROCESS_CAPACITY
        || vm->last_fault_token == UINT64_MAX
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return false;
    }
    {
        uint64_t rq_mask = smp_online_slot_mask();

        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        smp_rq_lock_mask(rq_mask);
        if (
            ipc_prepare_kernel_notification(
                registry, objects, vm->endpoint, KERNEL_EVENT_VM_PAGEFAULT, &notify_plan
            ) != IPC_OK
        ) {
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return false;
        }
        if (
            thread_runtime_flags_set(
                objects, thread_handle, THREAD_RTS_PAGEFAULT
            ) != KERNEL_OBJECT_OK
        ) {
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return false;
        }
        detach_thread_from_hart_locked(objects, thread_handle);
        if (objects->threads[thread_handle.slot].page_faults < UINT32_MAX) {
            ++objects->threads[thread_handle.slot].page_faults;
        }
        ++vm->last_fault_token;
        vm->faults[slot] = (struct vm_fault_record){
            .state = VM_FAULT_STATE_PENDING,
            .cause = cause_code,
            .endpoint = process->primary_endpoint,
            .flags = 0,
            .fault_token = vm->last_fault_token,
            .fault_address = fault_address,
            .fault_pc = fault_pc,
            .fault_thread = thread_handle,
        };
        tail = (uint16_t)((vm->vm_fault_head + vm->vm_fault_count) % PROCESS_CAPACITY);
        vm->vm_fault_queue[tail] = slot;
        ++vm->vm_fault_count;
        ipc_commit_kernel_notification_prevalidated(registry, objects, &notify_plan);
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return true;
}

bool vm_dynamic_enqueue_pm_fault(
    struct process_handle owner,
    struct thread_handle thread_handle,
    uint32_t cause_code
)
{
    const struct bootstrap_control_state *bootstrap = bootstrap_runtime_state();
    const struct pm_control_state *pm_control = pm_control_runtime_state();
    struct vm_handoff_state *vm = vm_handoff_runtime_authoritative_state();
    struct kernel_objects *objects = kernel_object_runtime_authoritative_registry();
    struct endpoint_registry *registry = ipc_runtime_authoritative_registry();
    const struct process *process;
    const struct thread *thread;
    struct ipc_kernel_notification_plan notify_plan;
    uint16_t slot = owner.slot;
    uint16_t tail;

    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    if (
        bootstrap == NULL
        || bootstrap->phase != BOOTSTRAP_PHASE_SEALED
        || pm_control == NULL
        || vm == NULL
        || vm->phase != VM_HANDOFF_PHASE_HANDED_OFF
        || objects == NULL
        || registry == NULL
        || slot >= PROCESS_CAPACITY
        || process_resolve(objects, owner, &process) != KERNEL_OBJECT_OK
        || thread_resolve(objects, thread_handle, &thread) != KERNEL_OBJECT_OK
        || !vm_handoff_syscall_process_handles_equal(thread->owner, owner)
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return false;
    }
    if (process->privilege_profile == PRIVILEGE_PROFILE_APPLICATION) {
        if (
            vm->mappings[slot].phase != VM_KERNEL_MAPPING_ACTIVE
            || !vm_handoff_syscall_process_handles_equal(vm->mappings[slot].process, owner)
        ) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return false;
        }
    } else if (!profile_is_recoverable_core_service(bootstrap, process->privilege_profile)) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return false;
    }
    if (vm->faults[slot].state != VM_FAULT_STATE_NONE) {
        if (
            cause_code == SIG_FAULT_CAUSE_SYSCALL_ENTRY
            || cause_code == SIG_FAULT_CAUSE_SYSCALL_EXIT
            || process->live_thread_count <= 1U
        ) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return false;
        }
        if (
            vm->faults[slot].state == VM_FAULT_STATE_PENDING
            || vm->faults[slot].state == VM_FAULT_STATE_CLAIMED
        ) {
            vm->faults[slot].flags |= VM_FAULT_FLAG_KILL_PENDING;
        }
        {
            uint64_t rq_mask = smp_online_slot_mask();
            enum kernel_object_error set_err;

            smp_rq_lock_mask(rq_mask);
            set_err = thread_runtime_flags_set(
                objects, thread_handle, THREAD_RTS_PAGEFAULT | THREAD_RTS_INACTIVE
            );
            if (set_err == KERNEL_OBJECT_OK) {
                detach_thread_from_hart_locked(objects, thread_handle);
            }
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return set_err == KERNEL_OBJECT_OK;
        }
    }
    if (vm->pm_fault_count >= PROCESS_CAPACITY) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return false;
    }
    {
        uint64_t rq_mask = smp_online_slot_mask();

        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        smp_rq_lock_mask(rq_mask);
        if (
            ipc_prepare_kernel_notification(
                registry, objects, pm_control->endpoint, KERNEL_EVENT_PM_FAULT_EXIT, &notify_plan
            ) != IPC_OK
        ) {
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return false;
        }
        if (
            thread_runtime_flags_set(
                objects, thread_handle, THREAD_RTS_PAGEFAULT | THREAD_RTS_INACTIVE
            ) != KERNEL_OBJECT_OK
        ) {
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return false;
        }
        detach_thread_from_hart_locked(objects, thread_handle);
        vm->faults[slot] = (struct vm_fault_record){
            .state = VM_FAULT_STATE_KILLED,
            .cause = cause_code,
            .endpoint = process->primary_endpoint,
            .fault_pc = thread->user_context.sepc,
            .fault_thread = thread_handle,
        };
        tail = (uint16_t)((vm->pm_fault_head + vm->pm_fault_count) % PROCESS_CAPACITY);
        vm->pm_fault_queue[tail] = slot;
        ++vm->pm_fault_count;
        ipc_commit_kernel_notification_prevalidated(registry, objects, &notify_plan);
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
    }
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return true;
}

bool vm_dynamic_handle_user_exception(
    struct hart *hart,
    struct trap_frame *frame,
    uint64_t cause_code
)
{
    const struct bootstrap_control_state *bootstrap = bootstrap_runtime_state();
    struct kernel_objects *objects = kernel_object_runtime_authoritative_registry();
    struct endpoint_registry *registry = ipc_runtime_authoritative_registry();
    struct thread_handle current_thread;
    const struct thread *thread;
    const struct process *process;

    if (
        cause_code != EXCEPTION_INSTRUCTION_MISALIGNED
        && cause_code != EXCEPTION_INSTRUCTION_ACCESS_FAULT
        && cause_code != EXCEPTION_ILLEGAL_INSTRUCTION
        && cause_code != EXCEPTION_BREAKPOINT
        && cause_code != EXCEPTION_LOAD_ADDRESS_MISALIGNED
        && cause_code != EXCEPTION_LOAD_ACCESS_FAULT
        && cause_code != EXCEPTION_STORE_ADDRESS_MISALIGNED
        && cause_code != EXCEPTION_STORE_ACCESS_FAULT
    ) {
        return false;
    }
    if (
        objects == NULL
        || registry == NULL
        || hart_current_thread(
               objects, kernel_object_runtime_hart_handle(hart), &current_thread
           ) != KERNEL_OBJECT_OK
        || thread_resolve(objects, current_thread, &thread) != KERNEL_OBJECT_OK
        || process_resolve(objects, thread->owner, &process) != KERNEL_OBJECT_OK
        || (thread->runtime_flags & ~THREAD_RTS_NO_QUANTUM) != 0
        || !vm_dynamic_enqueue_pm_fault(thread->owner, current_thread, (uint32_t)cause_code)
    ) {
        return false;
    }
    if (
        bootstrap != NULL
        && bootstrap->phase == BOOTSTRAP_PHASE_SEALED
        && profile_is_recoverable_core_service(bootstrap, process->privilege_profile)
    ) {
        struct hart_handle hart_handle = kernel_object_runtime_hart_handle(hart);
        struct process_handle fault_owner = thread->owner;
        endpoint_t fault_endpoint = process->primary_endpoint;
        uint8_t fault_profile = (uint8_t)process->privilege_profile;
        struct grant_registry *grants = grant_runtime_authoritative_registry();

        smp_rq_lock(hart_handle.slot);
        hart->current_thread = (struct thread_handle){0U, 0U};
        hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
        hart->trap.primary_stack_top = hart->idle_primary_stack_top;
        smp_rq_unlock(hart_handle.slot);

        if (grants != NULL) {
            smp_domain_lock_acquire(LOCK_DOMAIN_OBJECTS);
            (void)bootstrap_runtime_teardown_faulted_core_service(
                objects, registry, grants, hart,
                fault_owner, current_thread, fault_endpoint, fault_profile
            );
            smp_domain_lock_release(LOCK_DOMAIN_OBJECTS);
        }
        if (
            scheduler_select_captured_user_return(hart, frame)
                != SCHEDULER_OK
        ) {
            TRAP_PANIC(hart->hardware_id, "core-service-exception-return", frame);
        }
        return true;
    }
    if (scheduler_select_captured_user_return(hart, frame) != SCHEDULER_OK) {
        TRAP_PANIC(hart->hardware_id, "user-exception-return", frame);
    }
    return true;
}

static enum syscall_abi_result handle_fault_dequeue(
    struct vm_handoff_state *vm,
    uint64_t output_address
)
{
    struct vm_fixed_object_plan output_plan;
    struct vm_page_fault_info info;
    uint16_t slot;
    struct vm_fault_record *fault;

    if (output_address == 0 || (output_address % 8) != 0) {
        return SYSCALL_ABI_ARGUMENT;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    if (
        vm_handoff_syscall_prepare_fixed_object(
            vm->process, output_address, VM_PAGE_FAULT_INFO_SIZE,
            SV39_PERMISSION_WRITE, &output_plan
        ) != VM_FIXED_OBJECT_OK
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_MEMORY_FAULT;
    }
    if (vm->vm_fault_count == 0) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_STATE;
    }
    slot = vm->vm_fault_queue[vm->vm_fault_head];
    if (slot >= PROCESS_CAPACITY || vm->faults[slot].state != VM_FAULT_STATE_PENDING) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_STATE;
    }
    vm->vm_fault_head = (uint16_t)((vm->vm_fault_head + 1U) % PROCESS_CAPACITY);
    --vm->vm_fault_count;
    fault = &vm->faults[slot];
    fault->state = VM_FAULT_STATE_CLAIMED;
    info = (struct vm_page_fault_info){
        .version = VM_PAGE_FAULT_INFO_VERSION,
        .size = VM_PAGE_FAULT_INFO_SIZE,
        .endpoint = fault->endpoint,
        .cause = fault->cause,
        .fault_token = fault->fault_token,
        .fault_address = fault->fault_address,
        .fault_pc = fault->fault_pc,
    };
    vm_handoff_syscall_write_fixed_object_prevalidated(&output_plan, &info);
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static enum syscall_abi_result handle_fault_kill_locked(
    struct vm_handoff_state *vm,
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    endpoint_t endpoint_value,
    uint64_t fault_token,
    uint32_t cause
);

static enum syscall_abi_result handle_fault_kill(
    struct vm_handoff_state *vm,
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    endpoint_t endpoint_value,
    uint64_t fault_token,
    uint32_t cause
);

static enum syscall_abi_result handle_fault_resume(
    struct vm_handoff_state *vm,
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    endpoint_t endpoint_value,
    uint64_t fault_token
)
{
    const struct endpoint_record *endpoint;
    const struct process *process;
    struct thread_handle fault_thread;
    struct thread_handle threads[PROCESS_MAX_THREADS];
    size_t thread_count = 0U;
    const struct hart *current_hart = kernel_object_runtime_current_hart();
    uint16_t slot;

    if (fault_token == 0) {
        return SYSCALL_ABI_ARGUMENT;
    }
    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    if (
        endpoint_resolve_active(registry, objects, endpoint_value, &endpoint) != ENDPOINT_OK
        || process_resolve(objects, endpoint->owner, &process) != KERNEL_OBJECT_OK
        || process->privilege_profile != PRIVILEGE_PROFILE_APPLICATION
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_STATE;
    }
    slot = endpoint->owner.slot;
    if (
        vm->faults[slot].state != VM_FAULT_STATE_CLAIMED
        || vm->faults[slot].endpoint != endpoint_value
        || vm->faults[slot].fault_token != fault_token
    ) {
        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return SYSCALL_ABI_STATE;
    }
    fault_thread = vm->faults[slot].fault_thread;
    if (fault_thread.generation == 0U && process->live_thread_count == 1U) {
        fault_thread = process->sole_thread;
    }
    if (fault_thread.generation != 0U) {
        const struct thread *thread;

        if (
            thread_resolve(objects, fault_thread, &thread) != KERNEL_OBJECT_OK
            || (thread->runtime_flags
                & ~(THREAD_RTS_NO_QUANTUM | THREAD_RTS_SIGNAL_STOP))
                != THREAD_RTS_PAGEFAULT
        ) {
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            return SYSCALL_ABI_STATE;
        }
    }
    if ((vm->faults[slot].flags & VM_FAULT_FLAG_KILL_PENDING) != 0) {
        enum syscall_abi_result kres = handle_fault_kill_locked(
            vm, registry, objects, endpoint_value, fault_token, 0
        );

        smp_domain_lock_release(LOCK_DOMAIN_MM);
        return kres;
    }
    if (
        process_collect_live_threads(
            objects, endpoint->owner, threads, PROCESS_MAX_THREADS, &thread_count
        )
    ) {
        for (size_t i = 0; i < thread_count; ++i) {
            for (;;) {
                const struct thread *t;
                size_t rq_slot;
                enum kernel_object_error unset_err;

                if (
                    thread_resolve(objects, threads[i], &t) != KERNEL_OBJECT_OK
                    || !t->scheduler_assigned
                    || (t->runtime_flags & THREAD_RTS_PAGEFAULT) == 0U
                    || (t->runtime_flags & THREAD_RTS_INACTIVE) != 0U
                ) {
                    break;
                }
                rq_slot = t->scheduler_hart.slot;
                if (rq_slot >= HART_CAPACITY) {
                    break;
                }
                smp_rq_lock(rq_slot);
                if (
                    thread_resolve(objects, threads[i], &t) != KERNEL_OBJECT_OK
                    || !t->scheduler_assigned
                    || (t->runtime_flags & THREAD_RTS_PAGEFAULT) == 0U
                    || (t->runtime_flags & THREAD_RTS_INACTIVE) != 0U
                ) {
                    smp_rq_unlock(rq_slot);
                    break;
                }
                if (t->scheduler_hart.slot != rq_slot) {
                    smp_rq_unlock(rq_slot);
                    continue;
                }
                unset_err = thread_runtime_flags_unset(
                    objects, threads[i], THREAD_RTS_PAGEFAULT
                );
                smp_rq_unlock(rq_slot);
                if (unset_err != KERNEL_OBJECT_OK) {
                    smp_domain_lock_release(LOCK_DOMAIN_MM);
                    return SYSCALL_ABI_STATE;
                }
                smp_notify_runnable_thread(objects, threads[i], current_hart);
                break;
            }
        }
    }
    vm_handoff_syscall_clear_bytes(&vm->faults[slot], sizeof(vm->faults[slot]));
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return SYSCALL_ABI_OK;
}

static enum syscall_abi_result handle_fault_kill_locked(
    struct vm_handoff_state *vm,
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    endpoint_t endpoint_value,
    uint64_t fault_token,
    uint32_t cause
)
{
    const struct pm_control_state *pm_control = pm_control_runtime_state();
    const struct endpoint_record *endpoint;
    const struct process *process;
    struct thread_handle fault_thread;
    const struct thread *thread;
    struct ipc_kernel_notification_plan notify_plan;
    uint16_t slot;
    uint16_t tail;

    if (fault_token == 0 || pm_control == NULL || vm->pm_fault_count >= PROCESS_CAPACITY) {
        return SYSCALL_ABI_STATE;
    }
    if (
        endpoint_resolve_active(registry, objects, endpoint_value, &endpoint) != ENDPOINT_OK
        || process_resolve(objects, endpoint->owner, &process) != KERNEL_OBJECT_OK
        || process->privilege_profile != PRIVILEGE_PROFILE_APPLICATION
    ) {
        return SYSCALL_ABI_STATE;
    }
    slot = endpoint->owner.slot;
    fault_thread = vm->faults[slot].fault_thread;
    if (fault_thread.generation == 0U && process->live_thread_count == 1U) {
        fault_thread = process->sole_thread;
    }
    if (
        vm->faults[slot].state != VM_FAULT_STATE_CLAIMED
        || vm->faults[slot].endpoint != endpoint_value
        || vm->faults[slot].fault_token != fault_token
        || thread_resolve(objects, fault_thread, &thread) != KERNEL_OBJECT_OK
        || (thread->runtime_flags
            & ~(THREAD_RTS_NO_QUANTUM | THREAD_RTS_SIGNAL_STOP))
            != THREAD_RTS_PAGEFAULT
    ) {
        return SYSCALL_ABI_STATE;
    }
    {
        uint64_t rq_mask = smp_online_slot_mask();

        smp_domain_lock_acquire(LOCK_DOMAIN_IPC);
        smp_rq_lock_mask(rq_mask);
        if (
            ipc_prepare_kernel_notification(
                registry, objects, pm_control->endpoint, KERNEL_EVENT_PM_FAULT_EXIT, &notify_plan
            ) != IPC_OK
        ) {
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            return SYSCALL_ABI_STATE;
        }
        if (
            thread_runtime_flags_set(objects, fault_thread, THREAD_RTS_INACTIVE)
                != KERNEL_OBJECT_OK
        ) {
            smp_rq_unlock_mask(rq_mask);
            smp_domain_lock_release(LOCK_DOMAIN_IPC);
            return SYSCALL_ABI_STATE;
        }
        if (
            objects->threads[fault_thread.slot].ipc_delivery_pending
            && objects->threads[fault_thread.slot].ipc_inbound_message.reply_token == 0U
        ) {
            objects->threads[fault_thread.slot].ipc_receive_buffer = 0U;
            objects->threads[fault_thread.slot].ipc_delivery_pending = false;
            vm_handoff_syscall_clear_bytes(
                &objects->threads[fault_thread.slot].ipc_inbound_message,
                sizeof(objects->threads[fault_thread.slot].ipc_inbound_message)
            );
            objects->threads[fault_thread.slot].ipc_staged_result = IPC_OK;
        }
        vm->faults[slot].fault_thread = fault_thread;
        vm->faults[slot].state = VM_FAULT_STATE_KILLED;
        vm->faults[slot].cause = cause != 0 ? cause : vm->faults[slot].cause;
        tail = (uint16_t)((vm->pm_fault_head + vm->pm_fault_count) % PROCESS_CAPACITY);
        vm->pm_fault_queue[tail] = slot;
        ++vm->pm_fault_count;
        ipc_commit_kernel_notification_prevalidated(registry, objects, &notify_plan);
        smp_rq_unlock_mask(rq_mask);
        smp_domain_lock_release(LOCK_DOMAIN_IPC);
    }
    return SYSCALL_ABI_OK;
}

static enum syscall_abi_result handle_fault_kill(
    struct vm_handoff_state *vm,
    struct endpoint_registry *registry,
    struct kernel_objects *objects,
    endpoint_t endpoint_value,
    uint64_t fault_token,
    uint32_t cause
)
{
    enum syscall_abi_result res;

    smp_domain_lock_acquire(LOCK_DOMAIN_MM);
    res = handle_fault_kill_locked(
        vm, registry, objects, endpoint_value, fault_token, cause
    );
    smp_domain_lock_release(LOCK_DOMAIN_MM);
    return res;
}

static void vm_dynamic_refresh_maxrss(
    struct kernel_objects *objects,
    const struct vm_kernel_mapping_record *mapping,
    struct process_handle process
)
{
    const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
    struct thread_handle first_thread = {0, 0};
    struct thread *thread;
    uint64_t pages;
    uint32_t kib;

    if (
        objects == NULL || mapping == NULL || ownership == NULL
        || process.slot >= PROCESS_CAPACITY
        || !process_find_first_live_thread(objects, process, &first_thread)
    ) {
        return;
    }
    thread = &objects->threads[first_thread.slot];
    pages = ownership->process_frames[process.slot].count + mapping->shared_mapped_count;
    kib = pages > (UINT32_MAX / 4U) ? UINT32_MAX : (uint32_t)(pages * 4U);
    if (kib > thread->maxrss_kib) {
        thread->maxrss_kib = kib;
    }
}

enum syscall_return vm_dynamic_syscall_handle(
    struct hart *hart,
    struct trap_frame *frame,
    const struct syscall_arguments *args,
    const struct syscall_context *context
)
{
    const struct bootstrap_control_state *bootstrap = bootstrap_runtime_state();
    struct endpoint_registry *registry = ipc_runtime_authoritative_registry();
    struct vm_handoff_state *vm = vm_handoff_runtime_authoritative_state();
    struct process_handle target_process;
    struct vm_kernel_mapping_record *mapping = NULL;
    enum syscall_abi_result result = SYSCALL_ABI_ARGUMENT;

    (void)hart;
    if (
        !vm_handoff_syscall_vm_is_authorized(vm, registry, context->objects, context)
    ) {
        return vm_handoff_syscall_return_result(frame, SYSCALL_ABI_UNAUTHORIZED);
    }
    if (
        bootstrap == NULL
        || bootstrap->phase != BOOTSTRAP_PHASE_SEALED
        || vm->phase != VM_HANDOFF_PHASE_HANDED_OFF
        || vm->load.phase == VM_LOAD_PHASE_LOADING
    ) {
        return vm_handoff_syscall_return_result(frame, SYSCALL_ABI_STATE);
    }

    switch (args->a0) {
    case VM_DYNAMIC_FAULT_DEQUEUE:
        if (args->a2 != 0 || args->a3 != 0 || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else {
            result = handle_fault_dequeue(vm, args->a1);
        }
        break;
    case VM_DYNAMIC_FAULT_RESUME:
        if (args->a1 > UINT32_MAX || args->a3 != 0 || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else {
            result = handle_fault_resume(vm, registry, context->objects, (endpoint_t)args->a1, args->a2);
        }
        break;
    case VM_DYNAMIC_FAULT_KILL:
        if (args->a1 > UINT32_MAX || args->a3 > UINT32_MAX || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else {
            result = handle_fault_kill(
                vm, registry, context->objects, (endpoint_t)args->a1, args->a2, (uint32_t)args->a3
            );
        }
        break;
    case VM_DYNAMIC_INSTALL_TABLE:
        if (args->a1 > UINT32_MAX || !dynamic_table_key_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_active_target(vm, registry, context->objects, (endpoint_t)args->a1,
                                          false, &target_process, &mapping)) {
            result = SYSCALL_ABI_STATE;
        } else {
            result = do_install_table(mapping, target_process, (uint32_t)args->a2, args->a3);
        }
        break;
    case VM_DYNAMIC_REMOVE_TABLE:
        if (args->a1 > UINT32_MAX || !dynamic_table_key_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_active_target(vm, registry, context->objects, (endpoint_t)args->a1,
                                          true, &target_process, &mapping)) {
            result = SYSCALL_ABI_STATE;
        } else {
            result = do_remove_table(mapping, target_process, (uint32_t)args->a2, args->a3);
        }
        break;
    case VM_DYNAMIC_MAP_PAGE: {
        bool load_flag = args->a5 == VM_DYNAMIC_MAP_LOAD_PRIVATE
            || args->a5 == VM_DYNAMIC_MAP_LOAD_SHARED
            || args->a5 == VM_DYNAMIC_MAP_OVERWRITE_SHARED;
        bool swapoff_restore = args->a5 == VM_DYNAMIC_MAP_LOAD_PRIVATE
            && args->a4 == VM_PROT_NONE;

        if (args->a1 > UINT32_MAX || !dynamic_va_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 > UINT32_MAX || args->a5 > VM_DYNAMIC_MAP_OVERWRITE_SHARED
            || (!load_flag && args->a6 != 0)) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (
            !(swapoff_restore
                ? resolve_reclaim_target(vm, registry, context->objects, (endpoint_t)args->a1,
                                         &target_process, &mapping)
                : resolve_active_target(vm, registry, context->objects, (endpoint_t)args->a1,
                                        false, &target_process, &mapping))
        ) {
            result = SYSCALL_ABI_STATE;
        } else {
            result = do_map_page(
                vm, mapping, target_process, args->a2, args->a3,
                (uint32_t)args->a4, (uint32_t)args->a5, args->a6
            );
            if (result == SYSCALL_ABI_OK) {
                vm_dynamic_refresh_maxrss(context->objects, mapping, target_process);
            }
        }
        break;
    }
    case VM_DYNAMIC_PROTECT_PAGE: {
        bool reclaim_age = args->a5 == VM_DYNAMIC_PROTECT_RECLAIM
            && args->a4 == VM_PROT_NONE;

        if (args->a1 > UINT32_MAX || !dynamic_va_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 > UINT32_MAX
            || (args->a5 != VM_DYNAMIC_PROTECT_NORMAL && !reclaim_age)
            || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (
            !(reclaim_age
                ? resolve_reclaim_target(vm, registry, context->objects, (endpoint_t)args->a1,
                                         &target_process, &mapping)
                : resolve_active_target(vm, registry, context->objects, (endpoint_t)args->a1,
                                        false, &target_process, &mapping))
        ) {
            result = SYSCALL_ABI_STATE;
        } else {
            result = do_protect_page(
                context->objects, mapping, target_process, (endpoint_t)args->a1,
                reclaim_age, args->a2, args->a3, (uint32_t)args->a4
            );
        }
        break;
    }
    case VM_DYNAMIC_EVICT_PAGE:
        if (args->a1 > UINT32_MAX || !dynamic_va_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (SV39_PAGE_SIZE - 1U)) != 0
            || (args->a4 != VM_DYNAMIC_EVICT_MAPPED && args->a4 != VM_DYNAMIC_EVICT_HIDDEN)
            || args->a5 == 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_reclaim_target(vm, registry, context->objects, (endpoint_t)args->a1,
                                           &target_process, &mapping)) {
            result = SYSCALL_ABI_STATE;
        } else {
            result = do_evict_page(
                vm, context->objects, mapping, target_process, (endpoint_t)args->a1,
                args->a2, args->a3, (uint32_t)args->a4, args->a5
            );
        }
        break;
    case VM_DYNAMIC_UNMAP_PAGE:
        if (args->a1 > UINT32_MAX || !dynamic_va_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 > UINT32_MAX || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_active_target(vm, registry, context->objects, (endpoint_t)args->a1,
                                          true, &target_process, &mapping)) {
            result = SYSCALL_ABI_STATE;
        } else {
            result = do_unmap_page(mapping, target_process, args->a2, args->a3, (uint32_t)args->a4);
        }
        break;
    case VM_DYNAMIC_EXIT_UNMAP_PAGE:
        if (!dynamic_va_is_valid(args->a3) || args->a4 == 0
            || (args->a4 & (SV39_PAGE_SIZE - 1U)) != 0 || args->a5 > UINT32_MAX) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_exit_target(vm, args->a1, args->a2, args->a6, &target_process, &mapping)) {
            result = SYSCALL_ABI_STATE;
        } else {
            result = do_unmap_page(mapping, target_process, args->a3, args->a4, (uint32_t)args->a5);
        }
        break;
    case VM_DYNAMIC_EXIT_REMOVE_TABLE:
        if (!dynamic_table_key_is_valid(args->a3) || args->a4 == 0
            || (args->a4 & (SV39_PAGE_SIZE - 1U)) != 0 || args->a5 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_exit_target(vm, args->a1, args->a2, args->a6, &target_process, &mapping)) {
            result = SYSCALL_ABI_STATE;
        } else {
            result = do_remove_table(mapping, target_process, (uint32_t)args->a3, args->a4);
        }
        break;
    case VM_DYNAMIC_FORK_INSTALL_TABLE:
        if (args->a1 == 0 || args->a2 == 0 || !dynamic_table_key_is_valid(args->a3)
            || args->a4 == 0 || (args->a4 & (SV39_PAGE_SIZE - 1U)) != 0
            || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_fork_prepared_child(
                       vm, registry, context->objects, ENDPOINT_NONE,
                       args->a1, args->a2, NULL, NULL, &target_process, &mapping)) {
            result = SYSCALL_ABI_STATE;
        } else {
            result = do_install_table(mapping, target_process, (uint32_t)args->a3, args->a4);
        }
        break;
    case VM_DYNAMIC_FORK_SHARE_PAGE: {
        struct process_handle parent_process;
        struct vm_kernel_mapping_record *parent_mapping = NULL;

        if (args->a1 > UINT32_MAX || args->a1 == ENDPOINT_NONE
            || args->a1 == ENDPOINT_ANY || args->a2 == 0 || args->a3 == 0
            || !dynamic_va_is_valid(args->a4) || args->a5 == 0
            || (args->a5 & (SV39_PAGE_SIZE - 1U)) != 0 || args->a6 > UINT32_MAX) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_fork_prepared_child(
                       vm, registry, context->objects, (endpoint_t)args->a1,
                       args->a2, args->a3, &parent_process, &parent_mapping,
                       &target_process, &mapping)) {
            result = SYSCALL_ABI_STATE;
        } else {
            result = do_fork_share_page(
                parent_mapping, parent_process, mapping, target_process,
                args->a4, args->a5, (uint32_t)args->a6
            );
        }
        break;
    }
    case VM_DYNAMIC_COW_SPLIT:
        if (args->a1 > UINT32_MAX || !dynamic_va_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 == 0 || (args->a4 & (SV39_PAGE_SIZE - 1U)) != 0
            || args->a5 > UINT32_MAX || args->a6 > UINT32_MAX) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_active_target_ex(
                       vm, registry, context->objects, (endpoint_t)args->a1,
                       false, args->a6 == VM_DYNAMIC_COW_PTRACE_MAPPED,
                       &target_process, &mapping
                   )) {
            result = SYSCALL_ABI_STATE;
        } else {
            result = do_cow_split(
                mapping, target_process, args->a2, args->a3, args->a4,
                (uint32_t)args->a5, (uint32_t)args->a6
            );
            if (result == SYSCALL_ABI_OK) {
                vm_dynamic_refresh_maxrss(context->objects, mapping, target_process);
            }
        }
        break;
    case VM_DYNAMIC_RELEASE_SHARED_FRAME: {
        const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
        struct frame_owner owner;
        uint64_t frame_index = 0;

        if (args->a1 == 0 || (args->a1 & (SV39_PAGE_SIZE - 1U)) != 0
            || args->a2 != 0 || args->a3 != 0 || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (
            ownership == NULL
            || user_address_space_active_root() != vm->root_physical_address
            || frame_ownership_lookup(ownership, args->a1, &owner) != FRAME_OWNERSHIP_OK
            || owner.kind != FRAME_OWNER_VM_SHARED_RW
            || owner.slot != 0
            || owner.generation == 0
            || owner.reserved != 0
            || frame_ownership_runtime_shared_release_preflight(args->a1, &frame_index)
                != FRAME_OWNERSHIP_OK
        ) {
            result = SYSCALL_ABI_STATE;
        } else {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            frame_ownership_runtime_shared_release_commit(frame_index);
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            result = SYSCALL_ABI_OK;
        }
        break;
    }
    case VM_DYNAMIC_READ_ENTROPY: {
        struct vm_fixed_object_plan output_plan;
        uint64_t entropy_word;

        if (args->a1 == 0 || (args->a1 % 8U) != 0
            || args->a2 != 0 || args->a3 != 0 || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            if (
                vm_handoff_syscall_prepare_fixed_object(
                    vm->process, args->a1, sizeof(entropy_word),
                    SV39_PERMISSION_WRITE, &output_plan
                ) != VM_FIXED_OBJECT_OK
            ) {
                result = SYSCALL_ABI_MEMORY_FAULT;
            } else {
                static uint64_t vm_aslr_entropy_seq;
                const struct hart *cur_hart = kernel_object_runtime_current_hart();
                uint64_t hart_mix = cur_hart != NULL ? ((uint64_t)cur_hart->hardware_id << 56) : 0U;
                uint64_t seq = __atomic_add_fetch(&vm_aslr_entropy_seq, 1U, __ATOMIC_RELAXED);

                entropy_word = riscv_read_time() ^ hart_mix ^ (seq * UINT64_C(0x9e3779b97f4a7c15));
                vm_handoff_syscall_write_fixed_object_prevalidated(&output_plan, &entropy_word);
                result = SYSCALL_ABI_OK;
            }
            smp_domain_lock_release(LOCK_DOMAIN_MM);
        }
        break;
    }
    case VM_DYNAMIC_PCACHE_LOAD: {
        struct vm_fixed_object_plan source_plan;
        enum vm_fixed_object_error obj_err;
        uint64_t frame_index = 0U;

        if (args->a1 == 0 || (args->a1 & (SV39_PAGE_SIZE - 1U)) != 0 || args->a2 == 0
            || args->a3 != 0 || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (user_address_space_active_root() != vm->root_physical_address) {
            result = SYSCALL_ABI_STATE;
        } else {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            obj_err = vm_handoff_syscall_prepare_fixed_object(
                vm->process, args->a2, SV39_PAGE_SIZE, SV39_PERMISSION_READ, &source_plan
            );
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (obj_err != VM_FIXED_OBJECT_OK) {
                result = SYSCALL_ABI_MEMORY_FAULT;
            } else if (frame_ownership_runtime_shared_rw_create_preflight(args->a1, &frame_index)
                       != FRAME_OWNERSHIP_OK) {
                result = SYSCALL_ABI_STATE;
            } else {
                vm_handoff_syscall_read_fixed_object_prevalidated(
                    &source_plan, phys_to_virt(args->a1)
                );
                smp_domain_lock_acquire(LOCK_DOMAIN_MM);
                frame_ownership_runtime_pcache_create_commit(frame_index);
                smp_domain_lock_release(LOCK_DOMAIN_MM);
                result = SYSCALL_ABI_OK;
            }
        }
        break;
    }
    case VM_DYNAMIC_PCACHE_READ: {
        const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
        struct frame_owner owner;
        struct vm_fixed_object_plan dst_plan;
        enum vm_fixed_object_error obj_err;

        if (args->a1 == 0 || (args->a1 & (SV39_PAGE_SIZE - 1U)) != 0 || args->a2 == 0
            || args->a3 != 0 || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (
            ownership == NULL
            || user_address_space_active_root() != vm->root_physical_address
            || frame_ownership_lookup(ownership, args->a1, &owner) != FRAME_OWNERSHIP_OK
            || (owner.kind != FRAME_OWNER_VM_SHARED && owner.kind != FRAME_OWNER_VM_SHARED_RW)
            || owner.slot != 0
            || owner.generation == 0
            || owner.reserved != 0
        ) {
            result = SYSCALL_ABI_STATE;
        } else {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            obj_err = vm_handoff_syscall_prepare_fixed_object(
                vm->process, args->a2, SV39_PAGE_SIZE, SV39_PERMISSION_WRITE, &dst_plan
            );
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (obj_err != VM_FIXED_OBJECT_OK) {
                result = SYSCALL_ABI_MEMORY_FAULT;
            } else {
                vm_handoff_syscall_write_fixed_object_prevalidated(
                    &dst_plan, phys_to_virt_const(args->a1)
                );
                result = SYSCALL_ABI_OK;
            }
        }
        break;
    }
    case VM_DYNAMIC_PCACHE_OVERWRITE: {
        const struct frame_ownership *ownership = frame_ownership_runtime_ledger();
        struct frame_owner owner;
        struct vm_fixed_object_plan source_plan;
        enum vm_fixed_object_error obj_err;

        if (args->a1 == 0 || (args->a1 & (SV39_PAGE_SIZE - 1U)) != 0 || args->a2 == 0
            || args->a3 != 0 || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = SYSCALL_ABI_ARGUMENT;
        } else if (
            ownership == NULL
            || user_address_space_active_root() != vm->root_physical_address
            || frame_ownership_lookup(ownership, args->a1, &owner) != FRAME_OWNERSHIP_OK
            || owner.kind != FRAME_OWNER_VM_SHARED_RW
            || owner.slot != 0
            || owner.generation == 0
            || owner.reserved != 0
        ) {
            result = SYSCALL_ABI_STATE;
        } else {
            smp_domain_lock_acquire(LOCK_DOMAIN_MM);
            obj_err = vm_handoff_syscall_prepare_fixed_object(
                vm->process, args->a2, SV39_PAGE_SIZE, SV39_PERMISSION_READ, &source_plan
            );
            smp_domain_lock_release(LOCK_DOMAIN_MM);
            if (obj_err != VM_FIXED_OBJECT_OK) {
                result = SYSCALL_ABI_MEMORY_FAULT;
            } else {
                vm_handoff_syscall_read_fixed_object_prevalidated(
                    &source_plan, phys_to_virt(args->a1)
                );
                riscv_publish_instructions();
                result = SYSCALL_ABI_OK;
            }
        }
        break;
    }
    default:
        result = SYSCALL_ABI_ARGUMENT;
        break;
    }
    return vm_handoff_syscall_return_result(frame, result);
}

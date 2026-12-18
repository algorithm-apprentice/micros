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
    uint32_t perms = MICROS_SV39_PERMISSION_USER;

    if (!micros_vm_prot_is_valid(prot) || prot == MICROS_VM_PROT_NONE) {
        return false;
    }
    if ((prot & MICROS_VM_PROT_READ) != 0) {
        perms |= MICROS_SV39_PERMISSION_READ;
    }
    if ((prot & MICROS_VM_PROT_WRITE) != 0) {
        perms |= MICROS_SV39_PERMISSION_WRITE;
    }
    if ((prot & MICROS_VM_PROT_EXEC) != 0) {
        perms |= MICROS_SV39_PERMISSION_EXECUTE;
    }
    *permissions_out = perms;
    return true;
}

static bool dynamic_va_is_valid(uint64_t va)
{
    return micros_vm_dynamic_address_is_valid(va)
        && (va & (MICROS_SV39_PAGE_SIZE - 1U)) == 0;
}

static bool dynamic_table_key_is_valid(uint64_t table_key)
{
    return table_key <= UINT32_MAX
        && micros_vm_table_key_is_valid((uint32_t)table_key);
}

static bool target_thread_allows_vm_mutation(
    const struct micros_vm_handoff_state *vm,
    const struct micros_thread *thread,
    struct micros_thread_handle thread_handle,
    uint16_t slot,
    micros_endpoint_t endpoint,
    bool allow_exec_teardown
)
{
    uint32_t flags = thread->runtime_flags
        & ~(MICROS_THREAD_RTS_NO_QUANTUM | MICROS_THREAD_RTS_SIGNAL_STOP);

    if (
        flags == MICROS_THREAD_RTS_IPC_REPLY
        && thread->ipc_reply_token != 0
        && thread->ipc_reply_phase == MICROS_IPC_REPLY_PHASE_RETURNED
    ) {
        if (thread->ipc_reply_callee == vm->endpoint) {
            return true;
        }
        const struct micros_bootstrap_control_state *bootstrap = micros_bootstrap_runtime_state();
        const struct micros_bootstrap_binding *vfs = bootstrap != NULL
            ? micros_bootstrap_control_find_binding(bootstrap, MICROS_VFS_SERVICE_ID)
            : NULL;
        if (vfs != NULL && thread->ipc_reply_callee == vfs->endpoint) {
            return true;
        }
    }
    if (
        flags == MICROS_THREAD_RTS_PAGEFAULT
        && vm->faults[slot].state == MICROS_VM_FAULT_STATE_CLAIMED
        && vm->faults[slot].endpoint == endpoint
    ) {
        return true;
    }
    if (allow_exec_teardown) {
        const struct micros_pm_control_state *pm_control = micros_pm_control_runtime_state();

        if (
            pm_control != NULL
            && pm_control->exec.phase == MICROS_PM_CONTROL_EXEC_ACTIVE
            && pm_control->exec.caller_endpoint == endpoint
            && micros_vm_handoff_syscall_process_handles_equal(pm_control->exec.caller, thread->owner)
            && pm_control->exec.caller_thread.slot == thread_handle.slot
            && pm_control->exec.caller_thread.generation == thread_handle.generation
            && flags == MICROS_THREAD_RTS_INACTIVE
            && thread->ipc_reply_token == 0
        ) {
            return true;
        }
    }
    return false;
}

static bool resolve_active_target(
    const struct micros_vm_handoff_state *vm,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint_value,
    bool allow_exec_teardown,
    struct micros_process_handle *process_out,
    struct micros_vm_kernel_mapping_record **mapping_out
)
{
    const struct micros_endpoint_record *endpoint;
    const struct micros_process *process;
    struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
    size_t thread_count = 0U;
    bool allowed = false;
    struct micros_vm_kernel_mapping_record *mapping;

    if (
        micros_endpoint_resolve_active(registry, objects, endpoint_value, &endpoint) != MICROS_ENDPOINT_OK
        || micros_process_resolve(objects, endpoint->owner, &process) != MICROS_KERNEL_OBJECT_OK
        || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
        || !micros_process_collect_live_threads(
               objects, endpoint->owner, threads, MICROS_PROCESS_MAX_THREADS, &thread_count
           )
        || thread_count == 0U
    ) {
        return false;
    }
    for (size_t i = 0; i < thread_count; ++i) {
        const struct micros_thread *thread;

        if (
            micros_thread_resolve(objects, threads[i], &thread) == MICROS_KERNEL_OBJECT_OK
            && micros_vm_handoff_syscall_process_handles_equal(thread->owner, endpoint->owner)
            && target_thread_allows_vm_mutation(
                   vm, thread, threads[i], endpoint->owner.slot, endpoint_value, allow_exec_teardown
               )
        ) {
            allowed = true;
            break;
        }
    }
    if (!allowed) {
        return false;
    }
    mapping = (struct micros_vm_kernel_mapping_record *)&vm->mappings[endpoint->owner.slot];
    if (
        mapping->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_vm_handoff_syscall_process_handles_equal(mapping->process, endpoint->owner)
        || !micros_vm_handoff_selected_record_is_valid(vm, endpoint->owner.slot)
        || process->address_space_root != mapping->root_physical_address
        || micros_user_address_space_active_root() != vm->root_physical_address
        || process->address_space_root == vm->root_physical_address
    ) {
        return false;
    }
    *process_out = endpoint->owner;
    *mapping_out = mapping;
    return true;
}

/* Caller MUST hold MICROS_LOCK_DOMAIN_GRANT (rank 2) and MICROS_LOCK_DOMAIN_IPC (rank 3). */
static bool target_page_is_reclaim_pinned_locked(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle target_process,
    micros_endpoint_t target_endpoint,
    uint64_t va
)
{
    const struct micros_grant_registry *grants = micros_grant_runtime_registry();
    const struct micros_grant_ext_registry *ext_grants = micros_grant_ext_runtime_registry();
    uint64_t page_end = va + MICROS_SV39_PAGE_SIZE;

    if (micros_device_runtime_page_is_dma_pinned(target_process, va)) {
        return true;
    }

    if (
        grants != NULL
        && grants->active_count != 0U
        && target_process.slot < MICROS_PROCESS_CAPACITY
    ) {
        const struct micros_grant_endpoint_index *root =
            &grants->participants[target_process.slot];
        micros_grant_t cursor =
            (root->endpoint == target_endpoint) ? root->head : MICROS_GRANT_NONE;
        const uint32_t slot_mask = (UINT32_C(1) << MICROS_GRANT_SLOT_BITS) - 1U;
        size_t steps = 0U;

        while (cursor != MICROS_GRANT_NONE && steps < MICROS_GRANT_CAPACITY) {
            size_t slot = (size_t)(cursor & slot_mask);
            const struct micros_grant_record *g = &grants->grants[slot];

            if (g->state != MICROS_GRANT_SLOT_ACTIVE) {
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
            const struct micros_grant_ext_slot *s = &ext_grants->slots[bit];

            mask &= mask - UINT64_C(1);
            micros_endpoint_t mem_owner = (s->kind == MICROS_GRANT_EXT_KIND_MAGIC)
                ? s->target_endpoint : s->grantor_endpoint;

            if (
                s->state != MICROS_GRANT_SLOT_ACTIVE
                || (s->kind != MICROS_GRANT_EXT_KIND_DIRECT
                    && s->kind != MICROS_GRANT_EXT_KIND_MAGIC)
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
        for (size_t i = 0U; i < MICROS_THREAD_CAPACITY; ++i) {
            const struct micros_thread *t = &objects->threads[i];

            if (
                t->slot_state != MICROS_KERNEL_OBJECT_SLOT_LIVE
                || t->owner.slot != target_process.slot
                || t->owner.generation != target_process.generation
            ) {
                continue;
            }
            if (t->ipc_receive_buffer != 0U) {
                uint64_t r_base = (uint64_t)t->ipc_receive_buffer;
                uint64_t r_end = (sizeof(struct micros_ipc_message) > UINT64_MAX - r_base)
                    ? UINT64_MAX : (r_base + sizeof(struct micros_ipc_message));

                if (r_base < page_end && r_end > va) {
                    return true;
                }
                /* Also pin the active stack window above user_context.sp while blocked in IPC
                 * so PM's SIGRETURN frame read (and adjacent syscall stack state) cannot fault. */
                if (t->user_context.sp != 0U) {
                    uint64_t sp_base = t->user_context.sp;
                    uint64_t sp_span = (uint64_t)sizeof(struct micros_signal_frame) + UINT64_C(256);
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
                (t->runtime_flags & MICROS_THREAD_RTS_PAGEFAULT) != 0U
                && t->user_context.sp >= va
                && t->user_context.sp < page_end
            ) {
                return true;
            }
        }
    }
    return false;
}

static bool target_page_is_reclaim_pinned(
    const struct micros_kernel_objects *objects,
    struct micros_process_handle target_process,
    micros_endpoint_t target_endpoint,
    uint64_t va
)
{
    bool pinned;

    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    pinned = target_page_is_reclaim_pinned_locked(
        objects, target_process, target_endpoint, va
    );
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
    return pinned;
}

static bool resolve_reclaim_target(
    const struct micros_vm_handoff_state *vm,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint_value,
    struct micros_process_handle *process_out,
    struct micros_vm_kernel_mapping_record **mapping_out
)
{
    const struct micros_endpoint_record *endpoint;
    const struct micros_process *process;
    const struct micros_pm_control_state *pm_control = micros_pm_control_runtime_state();
    struct micros_vm_kernel_mapping_record *mapping;

    if (
        micros_endpoint_resolve_active(registry, objects, endpoint_value, &endpoint) != MICROS_ENDPOINT_OK
        || micros_process_resolve(objects, endpoint->owner, &process) != MICROS_KERNEL_OBJECT_OK
        || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
        || process->live_thread_count == 0U
    ) {
        return false;
    }
    if (
        pm_control != NULL
        && ((pm_control->exec.phase == MICROS_PM_CONTROL_EXEC_ACTIVE
                && micros_vm_handoff_syscall_process_handles_equal(pm_control->exec.caller, endpoint->owner))
            || (pm_control->exit.phase != MICROS_PM_CONTROL_EXIT_NONE
                && micros_vm_handoff_syscall_process_handles_equal(pm_control->exit.process, endpoint->owner)))
    ) {
        return false;
    }
    mapping = (struct micros_vm_kernel_mapping_record *)&vm->mappings[endpoint->owner.slot];
    if (
        mapping->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_vm_handoff_syscall_process_handles_equal(mapping->process, endpoint->owner)
        || !micros_vm_handoff_selected_record_is_valid(vm, endpoint->owner.slot)
        || process->address_space_root != mapping->root_physical_address
        || micros_user_address_space_active_root() != vm->root_physical_address
        || process->address_space_root == vm->root_physical_address
    ) {
        return false;
    }
    *process_out = endpoint->owner;
    *mapping_out = mapping;
    return true;
}

static bool resolve_exit_target(
    struct micros_vm_handoff_state *vm,
    uint64_t exit_token,
    uint64_t load_token,
    uint64_t mapping_generation,
    struct micros_process_handle *process_out,
    struct micros_vm_kernel_mapping_record **mapping_out
)
{
    const struct micros_pm_control_state *pm_control = micros_pm_control_runtime_state();
    size_t slot;
    struct micros_vm_kernel_mapping_record *mapping;

    if (
        pm_control == NULL
        || exit_token == 0
        || load_token == 0
        || mapping_generation == 0
        || pm_control->exit.phase != MICROS_PM_CONTROL_EXIT_DETACHED
        || pm_control->exit.token != exit_token
        || pm_control->exit.load_token != load_token
        || pm_control->exit.mapping_generation != mapping_generation
        || micros_user_address_space_active_root() != vm->root_physical_address
    ) {
        return false;
    }
    slot = micros_vm_load_token_slot(load_token);
    if (slot >= MICROS_PROCESS_CAPACITY || slot != pm_control->exit.process.slot) {
        return false;
    }
    mapping = &vm->mappings[slot];
    if (
        mapping->phase != MICROS_VM_KERNEL_MAPPING_EXIT_DETACHED
        || !micros_vm_handoff_syscall_process_handles_equal(mapping->process, pm_control->exit.process)
        || mapping->exit_token != exit_token
        || mapping->load_token != load_token
        || mapping->mapping_generation != mapping_generation
        || !micros_vm_handoff_selected_record_is_valid(vm, slot)
    ) {
        return false;
    }
    *process_out = mapping->process;
    *mapping_out = mapping;
    return true;
}

static bool verify_dynamic_l1_table(
    const struct micros_vm_kernel_mapping_record *mapping,
    struct micros_process_handle process,
    uint16_t root_index,
    uint64_t **l1_entries_out
)
{
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    const uint64_t *root_entries;
    struct micros_sv39_decoded_pte decoded;
    struct micros_frame_owner owner;

    if (root_index >= MICROS_SV39_USER_ROOT_SLOT_COUNT) {
        return false;
    }
    if (root_index == MICROS_VM_STATIC_ROOT_INDEX) {
        *l1_entries_out = (uint64_t *)micros_phys_to_virt(
            mapping->table_frames[MICROS_USER_ADDRESS_SPACE_VM_TABLE_LEVEL_ONE]
        );
        return true;
    }
    if (ownership == NULL) {
        return false;
    }
    root_entries = (const uint64_t *)micros_phys_to_virt_const(mapping->root_physical_address);
    if (
        micros_sv39_decode_pte(root_entries[root_index], &decoded) != MICROS_SV39_OK
        || decoded.kind != MICROS_SV39_PTE_TABLE
        || micros_frame_ownership_lookup(ownership, decoded.physical_address, &owner)
            != MICROS_FRAME_OWNERSHIP_OK
        || owner.kind != MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE
        || owner.slot != process.slot
        || owner.generation != process.generation
    ) {
        return false;
    }
    *l1_entries_out = (uint64_t *)micros_phys_to_virt(decoded.physical_address);
    return true;
}

static bool verify_dynamic_l0_table(
    const struct micros_vm_kernel_mapping_record *mapping,
    struct micros_process_handle process,
    uint16_t root_index,
    uint16_t middle_index,
    uint64_t **l0_entries_out
)
{
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    uint64_t *middle_entries = NULL;
    struct micros_sv39_decoded_pte decoded;
    struct micros_frame_owner owner;

    if (
        ownership == NULL
        || !micros_vm_table_key_is_valid(micros_vm_table_key_for_l0(root_index, middle_index))
        || !verify_dynamic_l1_table(mapping, process, root_index, &middle_entries)
        || micros_sv39_decode_pte(middle_entries[middle_index], &decoded) != MICROS_SV39_OK
        || decoded.kind != MICROS_SV39_PTE_TABLE
        || micros_frame_ownership_lookup(ownership, decoded.physical_address, &owner)
            != MICROS_FRAME_OWNERSHIP_OK
        || owner.kind != MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE
        || owner.slot != process.slot
        || owner.generation != process.generation
    ) {
        return false;
    }
    *l0_entries_out = (uint64_t *)micros_phys_to_virt(decoded.physical_address);
    return true;
}

static bool verify_dynamic_leaf_absent(
    const struct micros_vm_kernel_mapping_record *mapping,
    struct micros_process_handle process,
    uint16_t root_index,
    uint16_t middle_index,
    uint16_t leaf_index
)
{
    const uint64_t *root_entries =
        (const uint64_t *)micros_phys_to_virt_const(mapping->root_physical_address);
    uint64_t *l1_entries = NULL;
    uint64_t *l0_entries = NULL;

    if (root_index >= MICROS_SV39_USER_ROOT_SLOT_COUNT) {
        return false;
    }
    if (root_index != MICROS_VM_STATIC_ROOT_INDEX && root_entries[root_index] == 0) {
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

static enum micros_syscall_abi_result do_install_table(
    struct micros_vm_kernel_mapping_record *mapping,
    struct micros_process_handle process,
    uint32_t table_key,
    uint64_t table_pa
)
{
    uint64_t *parent_entries = NULL;
    uint16_t parent_slot = 0;
    uint64_t table_pte = 0;
    uint64_t frame_index = 0;

    if (!micros_vm_table_key_is_valid(table_key)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (micros_vm_table_key_is_l1(table_key)) {
        parent_entries = (uint64_t *)micros_phys_to_virt(mapping->root_physical_address);
        parent_slot = micros_vm_table_key_l1_root(table_key);
    } else {
        uint16_t root_index = micros_vm_table_key_l0_root(table_key);

        if (!verify_dynamic_l1_table(mapping, process, root_index, &parent_entries)) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        parent_slot = micros_vm_table_key_l0_middle(table_key);
    }
    if (
        parent_entries[parent_slot] != 0
        || micros_sv39_make_table_pte(table_pa, &table_pte) != MICROS_SV39_OK
        || micros_frame_ownership_runtime_dynamic_table_preflight(process, table_pa, true, &frame_index)
            != MICROS_FRAME_OWNERSHIP_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    micros_vm_handoff_syscall_clear_bytes(micros_phys_to_virt(table_pa), MICROS_SV39_PAGE_SIZE);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_frame_ownership_runtime_dynamic_table_commit(process, frame_index, true);
    parent_entries[parent_slot] = table_pte;
    ++mapping->dynamic_table_count;
    micros_riscv_publish_page_table_mm_locked();
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result do_remove_table(
    struct micros_vm_kernel_mapping_record *mapping,
    struct micros_process_handle process,
    uint32_t table_key,
    uint64_t expected_table_pa
)
{
    uint64_t *parent_entries = NULL;
    uint16_t parent_slot = 0;
    struct micros_sv39_decoded_pte decoded;
    const uint64_t *child_entries;
    uint64_t frame_index = 0;

    if (!micros_vm_table_key_is_valid(table_key) || mapping->dynamic_table_count == 0) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (micros_vm_table_key_is_l1(table_key)) {
        parent_entries = (uint64_t *)micros_phys_to_virt(mapping->root_physical_address);
        parent_slot = micros_vm_table_key_l1_root(table_key);
    } else {
        uint16_t root_index = micros_vm_table_key_l0_root(table_key);

        if (!verify_dynamic_l1_table(mapping, process, root_index, &parent_entries)) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        parent_slot = micros_vm_table_key_l0_middle(table_key);
    }
    if (
        micros_sv39_decode_pte(parent_entries[parent_slot], &decoded) != MICROS_SV39_OK
        || decoded.kind != MICROS_SV39_PTE_TABLE
        || decoded.physical_address != expected_table_pa
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    child_entries = (const uint64_t *)micros_phys_to_virt_const(expected_table_pa);
    for (size_t i = 0; i < MICROS_SV39_TABLE_ENTRY_COUNT; ++i) {
        if (child_entries[i] != 0) {
            return MICROS_SYSCALL_ABI_STATE;
        }
    }
    if (
        micros_frame_ownership_runtime_dynamic_table_preflight(process, expected_table_pa, false, &frame_index)
            != MICROS_FRAME_OWNERSHIP_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    parent_entries[parent_slot] = 0;
    micros_riscv_publish_page_table_mm_locked();
    micros_frame_ownership_runtime_dynamic_table_commit(process, frame_index, false);
    --mapping->dynamic_table_count;
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result do_map_page(
    const struct micros_vm_handoff_state *vm,
    struct micros_vm_kernel_mapping_record *mapping,
    struct micros_process_handle process,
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
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    struct micros_frame_owner owner;
    struct vm_fixed_object_plan source_plan;
    bool is_load = flags == MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE
        || flags == MICROS_VM_DYNAMIC_MAP_LOAD_SHARED
        || flags == MICROS_VM_DYNAMIC_MAP_OVERWRITE_SHARED;

    if (
        !dynamic_va_is_valid(va)
        || !micros_vm_prot_is_valid(prot)
        || ownership == NULL
        || flags > MICROS_VM_DYNAMIC_MAP_OVERWRITE_SHARED
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (is_load) {
        if (micros_vm_handoff_syscall_prepare_fixed_object(
                vm->process, source_va, MICROS_SV39_PAGE_SIZE,
                MICROS_SV39_PERMISSION_READ, &source_plan) != VM_FIXED_OBJECT_OK) {
            return MICROS_SYSCALL_ABI_MEMORY_FAULT;
        }
    } else if (source_va != 0) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }

    if (flags == MICROS_VM_DYNAMIC_MAP_OVERWRITE_SHARED) {
        if (
            micros_frame_ownership_lookup(ownership, pa, &owner) != MICROS_FRAME_OWNERSHIP_OK
            || owner.kind != MICROS_FRAME_OWNER_VM_SHARED_RW
            || owner.slot != 0
            || owner.generation == 0
            || owner.reserved != 0
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        if (prot != MICROS_VM_PROT_NONE) {
            struct micros_sv39_decoded_pte current;

            if (
                mapping->shared_mapped_count == 0
                || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
                || micros_sv39_decode_pte(l0_entries[leaf_index], &current) != MICROS_SV39_OK
                || current.kind != MICROS_SV39_PTE_LEAF
                || current.physical_address != pa
            ) {
                return MICROS_SYSCALL_ABI_STATE;
            }
        } else {
            if (
                mapping->shared_hidden_count == 0
                || !verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)
            ) {
                return MICROS_SYSCALL_ABI_STATE;
            }
        }
        micros_vm_handoff_syscall_read_fixed_object_prevalidated(
            &source_plan, micros_phys_to_virt(pa)
        );
        micros_riscv_publish_instructions();
        return MICROS_SYSCALL_ABI_OK;
    }

    if (
        flags == MICROS_VM_DYNAMIC_MAP_SHARED_NEW
        || flags == MICROS_VM_DYNAMIC_MAP_SHARED_ATTACH
        || flags == MICROS_VM_DYNAMIC_MAP_LOAD_SHARED
    ) {
        if (prot != MICROS_VM_PROT_NONE) {
            if (
                !prot_to_sv39(prot, &sv39_perms)
                || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
                || l0_entries[leaf_index] != 0
                || micros_sv39_make_leaf_pte(pa, sv39_perms, &leaf_pte) != MICROS_SV39_OK
            ) {
                return MICROS_SYSCALL_ABI_STATE;
            }
        } else {
            if (!verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)) {
                return MICROS_SYSCALL_ABI_STATE;
            }
        }
        if (flags == MICROS_VM_DYNAMIC_MAP_SHARED_ATTACH) {
            if (micros_frame_ownership_runtime_shared_rw_attach_preflight(pa, &frame_index)
                != MICROS_FRAME_OWNERSHIP_OK) {
                return MICROS_SYSCALL_ABI_STATE;
            }
            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
            micros_frame_ownership_runtime_shared_rw_attach_commit(frame_index);
        } else {
            if (micros_frame_ownership_runtime_shared_rw_create_preflight(pa, &frame_index)
                != MICROS_FRAME_OWNERSHIP_OK) {
                return MICROS_SYSCALL_ABI_STATE;
            }
            if (flags == MICROS_VM_DYNAMIC_MAP_SHARED_NEW) {
                micros_vm_handoff_syscall_clear_bytes(micros_phys_to_virt(pa), MICROS_SV39_PAGE_SIZE);
            } else {
                micros_vm_handoff_syscall_read_fixed_object_prevalidated(
                    &source_plan, micros_phys_to_virt(pa)
                );
            }
            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
            micros_frame_ownership_runtime_shared_rw_create_commit(frame_index);
        }
        if (prot != MICROS_VM_PROT_NONE) {
            l0_entries[leaf_index] = leaf_pte;
            ++mapping->shared_mapped_count;
            micros_riscv_publish_page_table_mm_locked();
            if ((prot & MICROS_VM_PROT_EXEC) != 0) {
                micros_riscv_publish_instructions_mm_locked();
            }
        } else {
            ++mapping->shared_hidden_count;
        }
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return MICROS_SYSCALL_ABI_OK;
    }

    if (flags == MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE) {
        enum micros_frame_owner_kind to_kind =
            prot == MICROS_VM_PROT_NONE ? MICROS_FRAME_OWNER_VM_HIDDEN : MICROS_FRAME_OWNER_VM_WIRED;

        if (prot != MICROS_VM_PROT_NONE) {
            if (
                !prot_to_sv39(prot, &sv39_perms)
                || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
                || l0_entries[leaf_index] != 0
                || micros_sv39_make_leaf_pte(pa, sv39_perms, &leaf_pte) != MICROS_SV39_OK
            ) {
                return MICROS_SYSCALL_ABI_STATE;
            }
        } else {
            if (!verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)) {
                return MICROS_SYSCALL_ABI_STATE;
            }
        }
        if (micros_frame_ownership_runtime_dynamic_page_preflight(
                process, pa, MICROS_FRAME_OWNER_FREE, to_kind, &frame_index)
            != MICROS_FRAME_OWNERSHIP_OK) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        micros_vm_handoff_syscall_read_fixed_object_prevalidated(
            &source_plan, micros_phys_to_virt(pa)
        );
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        micros_frame_ownership_runtime_dynamic_page_commit(
            process, frame_index, MICROS_FRAME_OWNER_FREE, to_kind
        );
        if (prot != MICROS_VM_PROT_NONE) {
            l0_entries[leaf_index] = leaf_pte;
            ++mapping->dynamic_page_count;
            micros_riscv_publish_page_table_mm_locked();
            if ((prot & MICROS_VM_PROT_EXEC) != 0) {
                micros_riscv_publish_instructions_mm_locked();
            }
        } else {
            ++mapping->hidden_page_count;
        }
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return MICROS_SYSCALL_ABI_OK;
    }

    bool restore = flags == MICROS_VM_DYNAMIC_MAP_RESTORE_HIDDEN;
    if (
        !prot_to_sv39(prot, &sv39_perms)
        || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
        || l0_entries[leaf_index] != 0
        || micros_sv39_make_leaf_pte(pa, sv39_perms, &leaf_pte) != MICROS_SV39_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        restore
        && micros_frame_ownership_lookup(ownership, pa, &owner) == MICROS_FRAME_OWNERSHIP_OK
        && (owner.kind == MICROS_FRAME_OWNER_VM_SHARED
            || owner.kind == MICROS_FRAME_OWNER_VM_SHARED_RW)
        && owner.slot == 0
        && owner.generation != 0
        && owner.reserved == 0
    ) {
        if (
            mapping->shared_hidden_count == 0
            || (owner.kind == MICROS_FRAME_OWNER_VM_SHARED && (prot & MICROS_VM_PROT_WRITE) != 0)
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        l0_entries[leaf_index] = leaf_pte;
        --mapping->shared_hidden_count;
        ++mapping->shared_mapped_count;
        micros_riscv_publish_page_table_mm_locked();
        if ((prot & MICROS_VM_PROT_EXEC) != 0) {
            micros_riscv_publish_instructions_mm_locked();
        }
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return MICROS_SYSCALL_ABI_OK;
    }

    enum micros_frame_owner_kind from_kind =
        restore ? MICROS_FRAME_OWNER_VM_HIDDEN : MICROS_FRAME_OWNER_FREE;
    if (
        (restore && mapping->hidden_page_count == 0)
        || micros_frame_ownership_runtime_dynamic_page_preflight(
               process, pa, from_kind, MICROS_FRAME_OWNER_VM_WIRED, &frame_index
           ) != MICROS_FRAME_OWNERSHIP_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (!restore) {
        micros_vm_handoff_syscall_clear_bytes(micros_phys_to_virt(pa), MICROS_SV39_PAGE_SIZE);
    }
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_frame_ownership_runtime_dynamic_page_commit(
        process, frame_index, from_kind, MICROS_FRAME_OWNER_VM_WIRED
    );
    l0_entries[leaf_index] = leaf_pte;
    if (restore) {
        --mapping->hidden_page_count;
    }
    ++mapping->dynamic_page_count;
    micros_riscv_publish_page_table_mm_locked();
    if ((prot & MICROS_VM_PROT_EXEC) != 0) {
        micros_riscv_publish_instructions_mm_locked();
    }
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result do_protect_page(
    const struct micros_kernel_objects *objects,
    struct micros_vm_kernel_mapping_record *mapping,
    struct micros_process_handle process,
    micros_endpoint_t target_endpoint,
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
    struct micros_sv39_decoded_pte current;
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    struct micros_frame_owner owner;

    if (
        !dynamic_va_is_valid(va)
        || !micros_vm_prot_is_valid(new_prot)
        || ownership == NULL
        || micros_device_runtime_page_is_dma_pinned(process, va)
        || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
        || micros_sv39_decode_pte(l0_entries[leaf_index], &current) != MICROS_SV39_OK
        || current.kind != MICROS_SV39_PTE_LEAF
        || current.physical_address != expected_pa
        || micros_frame_ownership_lookup(ownership, expected_pa, &owner) != MICROS_FRAME_OWNERSHIP_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        (owner.kind == MICROS_FRAME_OWNER_VM_SHARED
         || owner.kind == MICROS_FRAME_OWNER_VM_SHARED_RW)
        && owner.slot == 0
        && owner.generation != 0
        && owner.reserved == 0
    ) {
        bool is_cow = owner.kind == MICROS_FRAME_OWNER_VM_SHARED;

        if (mapping->shared_mapped_count == 0
            || (is_cow && (current.permissions & MICROS_SV39_PERMISSION_WRITE) != 0)) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        if (new_prot == MICROS_VM_PROT_NONE) {
            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
            if (reclaim_age) {
                micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
                micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
                if (target_page_is_reclaim_pinned_locked(objects, process, target_endpoint, va)) {
                    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
                    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
                    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
                    return MICROS_SYSCALL_ABI_WOULD_BLOCK;
                }
                l0_entries[leaf_index] = 0;
                micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
                micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
            } else {
                l0_entries[leaf_index] = 0;
            }
            micros_riscv_publish_page_table_mm_locked();
            --mapping->shared_mapped_count;
            ++mapping->shared_hidden_count;
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
            return MICROS_SYSCALL_ABI_OK;
        }
        uint32_t sv39_perms = 0;
        uint64_t leaf_pte = 0;
        if (
            (is_cow && (new_prot & MICROS_VM_PROT_WRITE) != 0)
            || !prot_to_sv39(new_prot, &sv39_perms)
            || micros_sv39_make_leaf_pte(expected_pa, sv39_perms, &leaf_pte) != MICROS_SV39_OK
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        l0_entries[leaf_index] = leaf_pte;
        micros_riscv_publish_page_table_mm_locked();
        if ((new_prot & MICROS_VM_PROT_EXEC) != 0) {
            micros_riscv_publish_instructions_mm_locked();
        }
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return MICROS_SYSCALL_ABI_OK;
    }

    if (mapping->dynamic_page_count == 0) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (new_prot == MICROS_VM_PROT_NONE) {
        uint64_t frame_index = 0;

        if (
            micros_frame_ownership_runtime_dynamic_page_preflight(
                process, expected_pa, MICROS_FRAME_OWNER_VM_WIRED,
                MICROS_FRAME_OWNER_VM_HIDDEN, &frame_index
            ) != MICROS_FRAME_OWNERSHIP_OK
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        if (reclaim_age) {
            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
            if (target_page_is_reclaim_pinned_locked(objects, process, target_endpoint, va)) {
                micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
                micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
                micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
                return MICROS_SYSCALL_ABI_WOULD_BLOCK;
            }
            l0_entries[leaf_index] = 0;
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        } else {
            l0_entries[leaf_index] = 0;
        }
        micros_riscv_publish_page_table_mm_locked();
        micros_frame_ownership_runtime_dynamic_page_commit(
            process, frame_index, MICROS_FRAME_OWNER_VM_WIRED, MICROS_FRAME_OWNER_VM_HIDDEN
        );
        --mapping->dynamic_page_count;
        ++mapping->hidden_page_count;
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return MICROS_SYSCALL_ABI_OK;
    }

    uint32_t sv39_perms = 0;
    uint64_t leaf_pte = 0;

    if (
        !prot_to_sv39(new_prot, &sv39_perms)
        || owner.kind != MICROS_FRAME_OWNER_VM_WIRED
        || owner.slot != process.slot
        || owner.generation != process.generation
        || micros_sv39_make_leaf_pte(expected_pa, sv39_perms, &leaf_pte) != MICROS_SV39_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    l0_entries[leaf_index] = leaf_pte;
    micros_riscv_publish_page_table_mm_locked();
    if ((new_prot & MICROS_VM_PROT_EXEC) != 0) {
        micros_riscv_publish_instructions_mm_locked();
    }
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result do_unmap_page(
    struct micros_vm_kernel_mapping_record *mapping,
    struct micros_process_handle process,
    uint64_t va,
    uint64_t expected_pa,
    uint32_t flags
)
{
    uint16_t root_index = (uint16_t)((va >> 30) & UINT64_C(0x1ff));
    uint16_t middle_index = (uint16_t)((va >> 21) & UINT64_C(0x1ff));
    uint16_t leaf_index = (uint16_t)((va >> 12) & UINT64_C(0x1ff));
    uint64_t frame_index = 0;
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    struct micros_frame_owner owner;

    if (
        !dynamic_va_is_valid(va)
        || ownership == NULL
        || micros_device_runtime_page_is_dma_pinned(process, va)
        || micros_frame_ownership_lookup(ownership, expected_pa, &owner) != MICROS_FRAME_OWNERSHIP_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        (owner.kind == MICROS_FRAME_OWNER_VM_SHARED
         || owner.kind == MICROS_FRAME_OWNER_VM_SHARED_RW)
        && owner.slot == 0
        && owner.generation != 0
        && owner.reserved == 0
    ) {
        bool is_cow = owner.kind == MICROS_FRAME_OWNER_VM_SHARED;

        if (!is_cow && owner.generation < 2) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        if (flags == MICROS_VM_DYNAMIC_UNMAP_HIDDEN) {
            if (
                mapping->shared_hidden_count == 0
                || !verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)
            ) {
                return MICROS_SYSCALL_ABI_STATE;
            }
            if (micros_frame_ownership_runtime_shared_release_preflight(expected_pa, &frame_index)
                != MICROS_FRAME_OWNERSHIP_OK) {
                return MICROS_SYSCALL_ABI_STATE;
            }
            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
            micros_frame_ownership_runtime_shared_release_commit(frame_index);
            --mapping->shared_hidden_count;
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
            return MICROS_SYSCALL_ABI_OK;
        }
        if (flags != MICROS_VM_DYNAMIC_UNMAP_MAPPED || mapping->shared_mapped_count == 0) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        uint64_t *l0_entries = NULL;
        struct micros_sv39_decoded_pte current;
        if (
            !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
            || micros_sv39_decode_pte(l0_entries[leaf_index], &current) != MICROS_SV39_OK
            || current.kind != MICROS_SV39_PTE_LEAF
            || current.physical_address != expected_pa
            || (is_cow && (current.permissions & MICROS_SV39_PERMISSION_WRITE) != 0)
            || micros_frame_ownership_runtime_shared_release_preflight(expected_pa, &frame_index)
                != MICROS_FRAME_OWNERSHIP_OK
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        l0_entries[leaf_index] = 0;
        micros_riscv_publish_page_table_mm_locked();
        micros_frame_ownership_runtime_shared_release_commit(frame_index);
        --mapping->shared_mapped_count;
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return MICROS_SYSCALL_ABI_OK;
    }

    if (flags == MICROS_VM_DYNAMIC_UNMAP_HIDDEN) {
        if (
            mapping->hidden_page_count == 0
            || !verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        if (
            micros_frame_ownership_runtime_dynamic_page_preflight(
                process, expected_pa, MICROS_FRAME_OWNER_VM_HIDDEN,
                MICROS_FRAME_OWNER_FREE, &frame_index
            ) != MICROS_FRAME_OWNERSHIP_OK
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        micros_frame_ownership_runtime_dynamic_page_commit(
            process, frame_index, MICROS_FRAME_OWNER_VM_HIDDEN, MICROS_FRAME_OWNER_FREE
        );
        --mapping->hidden_page_count;
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return MICROS_SYSCALL_ABI_OK;
    }
    if (flags != MICROS_VM_DYNAMIC_UNMAP_MAPPED || mapping->dynamic_page_count == 0) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    uint64_t *l0_entries = NULL;
    struct micros_sv39_decoded_pte current;
    if (
        !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
        || micros_sv39_decode_pte(l0_entries[leaf_index], &current) != MICROS_SV39_OK
        || current.kind != MICROS_SV39_PTE_LEAF
        || current.physical_address != expected_pa
        || micros_frame_ownership_runtime_dynamic_page_preflight(
               process, expected_pa, MICROS_FRAME_OWNER_VM_WIRED,
               MICROS_FRAME_OWNER_FREE, &frame_index
           ) != MICROS_FRAME_OWNERSHIP_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    l0_entries[leaf_index] = 0;
    micros_riscv_publish_page_table_mm_locked();
    micros_frame_ownership_runtime_dynamic_page_commit(
        process, frame_index, MICROS_FRAME_OWNER_VM_WIRED, MICROS_FRAME_OWNER_FREE
    );
    --mapping->dynamic_page_count;
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result do_evict_page(
    const struct micros_vm_handoff_state *vm,
    const struct micros_kernel_objects *objects,
    struct micros_vm_kernel_mapping_record *mapping,
    struct micros_process_handle process,
    micros_endpoint_t target_endpoint,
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
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    struct micros_frame_owner owner;
    struct vm_fixed_object_plan dst_plan;

    if (
        !dynamic_va_is_valid(va)
        || ownership == NULL
        || (flags != MICROS_VM_DYNAMIC_EVICT_MAPPED && flags != MICROS_VM_DYNAMIC_EVICT_HIDDEN)
        || dst_va == 0
    ) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (
        micros_vm_handoff_syscall_prepare_fixed_object(
            vm->process, dst_va, MICROS_SV39_PAGE_SIZE,
            MICROS_SV39_PERMISSION_WRITE, &dst_plan
        ) != VM_FIXED_OBJECT_OK
    ) {
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    }
    if (target_page_is_reclaim_pinned(objects, process, target_endpoint, va)) {
        return MICROS_SYSCALL_ABI_WOULD_BLOCK;
    }
    if (micros_frame_ownership_lookup(ownership, expected_pa, &owner) != MICROS_FRAME_OWNERSHIP_OK) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (flags == MICROS_VM_DYNAMIC_EVICT_HIDDEN) {
        if (
            mapping->hidden_page_count == 0
            || owner.kind != MICROS_FRAME_OWNER_VM_HIDDEN
            || owner.slot != process.slot
            || owner.generation != process.generation
            || !verify_dynamic_leaf_absent(mapping, process, root_index, middle_index, leaf_index)
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        if (
            micros_frame_ownership_runtime_dynamic_page_preflight(
                process, expected_pa, MICROS_FRAME_OWNER_VM_HIDDEN,
                MICROS_FRAME_OWNER_FREE, &frame_index
            ) != MICROS_FRAME_OWNERSHIP_OK
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        /* Frame is already unmapped & TLB-quiescent: copy out to VM, zero frame, release. */
        micros_vm_handoff_syscall_write_fixed_object_prevalidated(
            &dst_plan, micros_phys_to_virt_const(expected_pa)
        );
        micros_vm_handoff_syscall_clear_bytes(micros_phys_to_virt(expected_pa), MICROS_SV39_PAGE_SIZE);
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        micros_frame_ownership_runtime_dynamic_page_commit(
            process, frame_index, MICROS_FRAME_OWNER_VM_HIDDEN, MICROS_FRAME_OWNER_FREE
        );
        --mapping->hidden_page_count;
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return MICROS_SYSCALL_ABI_OK;
    }

    uint64_t *l0_entries = NULL;
    struct micros_sv39_decoded_pte current;

    if (
        mapping->dynamic_page_count == 0
        || owner.kind != MICROS_FRAME_OWNER_VM_WIRED
        || owner.slot != process.slot
        || owner.generation != process.generation
        || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
        || micros_sv39_decode_pte(l0_entries[leaf_index], &current) != MICROS_SV39_OK
        || current.kind != MICROS_SV39_PTE_LEAF
        || current.physical_address != expected_pa
        || micros_frame_ownership_runtime_dynamic_page_preflight(
               process, expected_pa, MICROS_FRAME_OWNER_VM_WIRED,
               MICROS_FRAME_OWNER_FREE, &frame_index
           ) != MICROS_FRAME_OWNERSHIP_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    /* Strict SMP order: atomically verify reclaim pins + clear leaf PTE under MM->GRANT->IPC,
     * then 4-hart remote TLB shootdown -> copy quiescent page -> zero -> free under MM. */
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_GRANT);
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
    if (target_page_is_reclaim_pinned_locked(objects, process, target_endpoint, va)) {
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return MICROS_SYSCALL_ABI_WOULD_BLOCK;
    }
    l0_entries[leaf_index] = 0;
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_GRANT);
    micros_riscv_publish_page_table_mm_locked();
    micros_vm_handoff_syscall_write_fixed_object_prevalidated(
        &dst_plan, micros_phys_to_virt_const(expected_pa)
    );
    micros_vm_handoff_syscall_clear_bytes(micros_phys_to_virt(expected_pa), MICROS_SV39_PAGE_SIZE);
    micros_frame_ownership_runtime_dynamic_page_commit(
        process, frame_index, MICROS_FRAME_OWNER_VM_WIRED, MICROS_FRAME_OWNER_FREE
    );
    --mapping->dynamic_page_count;
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    return MICROS_SYSCALL_ABI_OK;
}

static bool resolve_fork_prepared_child(
    struct micros_vm_handoff_state *vm,
    const struct micros_endpoint_registry *registry,
    const struct micros_kernel_objects *objects,
    micros_endpoint_t parent_endpoint,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    struct micros_process_handle *parent_process_out,
    struct micros_vm_kernel_mapping_record **parent_mapping_out,
    struct micros_process_handle *child_process_out,
    struct micros_vm_kernel_mapping_record **child_mapping_out
)
{
    const struct micros_pm_control_state *pm_control = micros_pm_control_runtime_state();
    struct micros_process_handle child_proc;
    struct micros_vm_kernel_mapping_record *child_map;

    if (
        pm_control == NULL
        || child_load_token == 0
        || child_mapping_generation == 0
        || pm_control->prepared.token == 0
        || pm_control->prepared.fork_parent_endpoint == 0
        || pm_control->prepared.load_token != child_load_token
        || pm_control->prepared.mapping_generation != child_mapping_generation
        || vm->load.phase != MICROS_VM_LOAD_PHASE_FROZEN
        || vm->load.load_token != child_load_token
        || micros_user_address_space_active_root() != vm->root_physical_address
    ) {
        return false;
    }
    child_proc = pm_control->prepared.process;
    if (child_proc.slot >= MICROS_PROCESS_CAPACITY) {
        return false;
    }
    child_map = &vm->mappings[child_proc.slot];
    if (
        child_map->phase != MICROS_VM_KERNEL_MAPPING_PREPARED
        || !micros_vm_handoff_syscall_process_handles_equal(child_map->process, child_proc)
        || child_map->load_token != child_load_token
        || child_map->mapping_generation != child_mapping_generation
        || !micros_vm_handoff_selected_record_is_valid(vm, child_proc.slot)
    ) {
        return false;
    }
    if (parent_endpoint != MICROS_ENDPOINT_NONE) {
        const struct micros_endpoint_record *endpoint;
        const struct micros_process *parent_proc;
        struct micros_thread_handle parent_thread_handle = {0, 0};
        const struct micros_thread *parent_thread;
        struct micros_vm_kernel_mapping_record *parent_map;
        uint32_t flags;

        if (
            pm_control->prepared.fork_parent_endpoint != parent_endpoint
            || micros_endpoint_resolve_active(registry, objects, parent_endpoint, &endpoint)
                != MICROS_ENDPOINT_OK
            || endpoint->owner.slot == child_proc.slot
            || micros_process_resolve(objects, endpoint->owner, &parent_proc)
                != MICROS_KERNEL_OBJECT_OK
            || parent_proc->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
            || !micros_process_find_ipc_reply_thread(
                   objects, endpoint->owner, pm_control->endpoint, &parent_thread_handle
               )
            || micros_thread_resolve(objects, parent_thread_handle, &parent_thread)
                != MICROS_KERNEL_OBJECT_OK
            || !micros_vm_handoff_syscall_process_handles_equal(parent_thread->owner, endpoint->owner)
        ) {
            return false;
        }
        flags = parent_thread->runtime_flags
            & ~(MICROS_THREAD_RTS_NO_QUANTUM | MICROS_THREAD_RTS_SIGNAL_STOP);
        if (
            flags != MICROS_THREAD_RTS_IPC_REPLY
            || parent_thread->ipc_reply_callee != pm_control->endpoint
            || parent_thread->ipc_reply_token == 0
            || parent_thread->ipc_reply_phase != MICROS_IPC_REPLY_PHASE_RETURNED
            || parent_thread->ipc_delivery_pending
        ) {
            return false;
        }
        parent_map = &vm->mappings[endpoint->owner.slot];
        if (
            parent_map->phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
            || !micros_vm_handoff_syscall_process_handles_equal(parent_map->process, endpoint->owner)
            || !micros_vm_handoff_selected_record_is_valid(vm, endpoint->owner.slot)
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

static enum micros_syscall_abi_result do_fork_share_page(
    struct micros_vm_kernel_mapping_record *parent_mapping,
    struct micros_process_handle parent_process,
    struct micros_vm_kernel_mapping_record *child_mapping,
    struct micros_process_handle child_process,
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

    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    struct micros_frame_owner owner;

    if (
        !dynamic_va_is_valid(va)
        || ownership == NULL
        || micros_device_runtime_page_is_dma_pinned(parent_process, va)
        || (flags != MICROS_VM_DYNAMIC_FORK_SHARE_MAPPED
            && flags != MICROS_VM_DYNAMIC_FORK_SHARE_HIDDEN)
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    mapped = flags == MICROS_VM_DYNAMIC_FORK_SHARE_MAPPED;
    if (
        micros_frame_ownership_lookup(ownership, pa, &owner) == MICROS_FRAME_OWNERSHIP_OK
        && owner.kind == MICROS_FRAME_OWNER_VM_SHARED_RW
        && owner.slot == 0
        && owner.generation != 0
        && owner.reserved == 0
    ) {
        if (micros_frame_ownership_runtime_shared_rw_attach_preflight(pa, &frame_index)
            != MICROS_FRAME_OWNERSHIP_OK) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        if (mapped) {
            uint64_t *parent_l0 = NULL;
            uint64_t *child_l0 = NULL;
            struct micros_sv39_decoded_pte parent_leaf;

            if (
                parent_mapping->shared_mapped_count == 0
                || !verify_dynamic_l0_table(parent_mapping, parent_process, root_index, middle_index, &parent_l0)
                || !verify_dynamic_l0_table(child_mapping, child_process, root_index, middle_index, &child_l0)
                || micros_sv39_decode_pte(parent_l0[leaf_index], &parent_leaf) != MICROS_SV39_OK
                || parent_leaf.kind != MICROS_SV39_PTE_LEAF
                || parent_leaf.physical_address != pa
                || child_l0[leaf_index] != 0
            ) {
                return MICROS_SYSCALL_ABI_STATE;
            }
            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
            micros_frame_ownership_runtime_shared_rw_attach_commit(frame_index);
            child_l0[leaf_index] = parent_l0[leaf_index];
            ++child_mapping->shared_mapped_count;
            micros_riscv_publish_page_table_mm_locked();
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
            return MICROS_SYSCALL_ABI_OK;
        }
        if (
            parent_mapping->shared_hidden_count == 0
            || !verify_dynamic_leaf_absent(parent_mapping, parent_process, root_index, middle_index, leaf_index)
            || !verify_dynamic_leaf_absent(child_mapping, child_process, root_index, middle_index, leaf_index)
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        micros_frame_ownership_runtime_shared_rw_attach_commit(frame_index);
        ++child_mapping->shared_hidden_count;
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return MICROS_SYSCALL_ABI_OK;
    }
    if (
        micros_frame_ownership_runtime_shared_share_preflight(
            parent_process, pa, mapped, &frame_index, &promoted
        ) != MICROS_FRAME_OWNERSHIP_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (mapped) {
        uint64_t *parent_l0 = NULL;
        uint64_t *child_l0 = NULL;
        struct micros_sv39_decoded_pte parent_leaf;
        uint32_t ro_perms;
        uint64_t ro_pte = 0;

        if (
            !verify_dynamic_l0_table(parent_mapping, parent_process, root_index, middle_index, &parent_l0)
            || !verify_dynamic_l0_table(child_mapping, child_process, root_index, middle_index, &child_l0)
            || micros_sv39_decode_pte(parent_l0[leaf_index], &parent_leaf) != MICROS_SV39_OK
            || parent_leaf.kind != MICROS_SV39_PTE_LEAF
            || parent_leaf.physical_address != pa
            || child_l0[leaf_index] != 0
            || (promoted
                ? parent_mapping->dynamic_page_count == 0
                : (parent_mapping->shared_mapped_count == 0
                    || (parent_leaf.permissions & MICROS_SV39_PERMISSION_WRITE) != 0))
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        ro_perms = parent_leaf.permissions & ~MICROS_SV39_PERMISSION_WRITE;
        if (micros_sv39_make_leaf_pte(pa, ro_perms, &ro_pte) != MICROS_SV39_OK) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
        micros_frame_ownership_runtime_shared_share_commit(frame_index, promoted, true);
        parent_l0[leaf_index] = ro_pte;
        child_l0[leaf_index] = ro_pte;
        if (promoted) {
            --parent_mapping->dynamic_page_count;
            ++parent_mapping->shared_mapped_count;
        }
        ++child_mapping->shared_mapped_count;
        micros_riscv_publish_page_table_mm_locked();
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
        return MICROS_SYSCALL_ABI_OK;
    }

    if (
        (promoted ? parent_mapping->hidden_page_count == 0 : parent_mapping->shared_hidden_count == 0)
        || !verify_dynamic_leaf_absent(parent_mapping, parent_process, root_index, middle_index, leaf_index)
        || !verify_dynamic_leaf_absent(child_mapping, child_process, root_index, middle_index, leaf_index)
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_frame_ownership_runtime_shared_share_commit(frame_index, promoted, false);
    if (promoted) {
        --parent_mapping->hidden_page_count;
        ++parent_mapping->shared_hidden_count;
    }
    ++child_mapping->shared_hidden_count;
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result do_cow_split(
    struct micros_vm_kernel_mapping_record *mapping,
    struct micros_process_handle process,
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
        || (new_prot & MICROS_VM_PROT_WRITE) == 0
        || (flags != MICROS_VM_DYNAMIC_COW_FROM_MAPPED
            && flags != MICROS_VM_DYNAMIC_COW_FROM_HIDDEN)
        || !verify_dynamic_l0_table(mapping, process, root_index, middle_index, &l0_entries)
        || micros_sv39_make_leaf_pte(new_pa, sv39_perms, &leaf_pte) != MICROS_SV39_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    from_mapped = flags == MICROS_VM_DYNAMIC_COW_FROM_MAPPED;
    if (from_mapped) {
        struct micros_sv39_decoded_pte current;
        if (
            mapping->shared_mapped_count == 0
            || micros_sv39_decode_pte(l0_entries[leaf_index], &current) != MICROS_SV39_OK
            || current.kind != MICROS_SV39_PTE_LEAF
            || current.physical_address != old_pa
            || (current.permissions & MICROS_SV39_PERMISSION_WRITE) != 0
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
    } else {
        if (mapping->shared_hidden_count == 0 || l0_entries[leaf_index] != 0) {
            return MICROS_SYSCALL_ABI_STATE;
        }
    }
    if (
        micros_frame_ownership_runtime_shared_split_preflight(
            process, old_pa, new_pa, &old_index, &new_index
        ) != MICROS_FRAME_OWNERSHIP_OK
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (new_pa != old_pa) {
        micros_vm_handoff_syscall_copy_bytes(
            micros_phys_to_virt(new_pa), micros_phys_to_virt_const(old_pa), MICROS_SV39_PAGE_SIZE
        );
    }
    micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
    micros_frame_ownership_runtime_shared_split_commit(process, old_index, new_index);
    l0_entries[leaf_index] = leaf_pte;
    if (from_mapped) {
        --mapping->shared_mapped_count;
    } else {
        --mapping->shared_hidden_count;
    }
    ++mapping->dynamic_page_count;
    micros_riscv_publish_page_table_mm_locked();
    if ((new_prot & MICROS_VM_PROT_EXEC) != 0) {
        micros_riscv_publish_instructions_mm_locked();
    }
    micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
    return MICROS_SYSCALL_ABI_OK;
}

static bool bootstrap_has_rs_service(const struct micros_bootstrap_control_state *bootstrap)
{
    if (bootstrap == NULL || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED) {
        return false;
    }
    for (size_t i = 0U; i < bootstrap->entry_count; ++i) {
        if (bootstrap->manifest.entries[i].profile_id == MICROS_PRIVILEGE_PROFILE_RS) {
            return true;
        }
    }
    return false;
}

static bool profile_is_recoverable_core_service(
    const struct micros_bootstrap_control_state *bootstrap,
    uint32_t profile
)
{
    if (!bootstrap_has_rs_service(bootstrap)) {
        return false;
    }
    return profile == MICROS_PRIVILEGE_PROFILE_BLK
        || profile == MICROS_PRIVILEGE_PROFILE_TTY
        || profile == MICROS_PRIVILEGE_PROFILE_MFS
        || profile == MICROS_PRIVILEGE_PROFILE_NET
        || profile == MICROS_PRIVILEGE_PROFILE_SCHED;
}

bool micros_vm_dynamic_handle_user_page_fault(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    uint64_t cause_code
)
{
    const struct micros_bootstrap_control_state *bootstrap = micros_bootstrap_runtime_state();
    struct micros_vm_handoff_state *vm = micros_vm_handoff_runtime_authoritative_state();
    struct micros_kernel_objects *objects = micros_kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry = micros_ipc_runtime_authoritative_registry();
    struct micros_thread_handle current_thread;
    const struct micros_thread *thread;
    const struct micros_process *process;
    struct micros_ipc_kernel_notification_plan notify_plan;
    uint16_t slot;
    uint16_t tail;

    if (
        bootstrap == NULL
        || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        || vm == NULL
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || objects == NULL
        || registry == NULL
        || micros_hart_current_thread(
               objects, micros_kernel_object_runtime_hart_handle(hart), &current_thread
           ) != MICROS_KERNEL_OBJECT_OK
        || micros_thread_resolve(objects, current_thread, &thread) != MICROS_KERNEL_OBJECT_OK
        || micros_process_resolve(objects, thread->owner, &process) != MICROS_KERNEL_OBJECT_OK
    ) {
        return false;
    }
    if (profile_is_recoverable_core_service(bootstrap, process->privilege_profile)) {
        struct micros_hart_handle hart_handle =
            micros_kernel_object_runtime_hart_handle(hart);
        struct micros_process_handle fault_owner = thread->owner;
        micros_endpoint_t fault_endpoint = process->primary_endpoint;
        uint8_t fault_profile = (uint8_t)process->privilege_profile;
        struct micros_grant_registry *grants = micros_grant_runtime_authoritative_registry();

        if (
            (thread->runtime_flags & ~MICROS_THREAD_RTS_NO_QUANTUM) != 0
            || !micros_vm_dynamic_enqueue_pm_fault(
                fault_owner, current_thread, (uint32_t)cause_code
            )
        ) {
            return false;
        }
        if (
            cause_code == MICROS_EXCEPTION_INSTRUCTION_PAGE_FAULT
            || cause_code == MICROS_EXCEPTION_LOAD_PAGE_FAULT
            || cause_code == MICROS_EXCEPTION_STORE_PAGE_FAULT
        ) {
            micros_perf_runtime_record_page_fault(hart);
        }
        /* Detach the faulted core-service thread from this hart BEFORE tearing down its
         * endpoint so ipc_endpoint_close() sees !current_thread and runs even when no
         * other thread was runnable yet (preventing publish_idle_return() from skipping
         * teardown and immediately waking VFS/RS callers with DEAD_ENDPOINT). */
        micros_smp_rq_lock(hart_handle.slot);
        hart->current_thread = (struct micros_thread_handle){0U, 0U};
        hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
        hart->trap.primary_stack_top = hart->idle_primary_stack_top;
        micros_smp_rq_unlock(hart_handle.slot);

        if (grants != NULL) {
            (void)micros_bootstrap_runtime_teardown_faulted_core_service(
                objects, registry, grants, hart,
                fault_owner, current_thread, fault_endpoint, fault_profile
            );
        }
        if (
            micros_scheduler_select_captured_user_return(hart, frame)
                != MICROS_SCHEDULER_OK
        ) {
            MICROS_TRAP_PANIC(hart->hardware_id, "core-service-fault-return", frame);
        }
        return true;
    }
    if (
        cause_code != MICROS_EXCEPTION_INSTRUCTION_PAGE_FAULT
        && cause_code != MICROS_EXCEPTION_LOAD_PAGE_FAULT
        && cause_code != MICROS_EXCEPTION_STORE_PAGE_FAULT
    ) {
        return false;
    }
    if (process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION) {
        return false;
    }

    slot = thread->owner.slot;
    if (
        slot >= MICROS_PROCESS_CAPACITY
        || vm->mappings[slot].phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_vm_handoff_syscall_process_handles_equal(vm->mappings[slot].process, thread->owner)
        || (thread->runtime_flags & ~MICROS_THREAD_RTS_NO_QUANTUM) != 0
    ) {
        return false;
    }
    if (vm->faults[slot].state != MICROS_VM_FAULT_STATE_NONE) {
        /* Another sibling thread already has an in-flight fault for this process. */
        if (process->live_thread_count <= 1U) {
            return false;
        }
        uint32_t wait_flags =
            (vm->faults[slot].state == MICROS_VM_FAULT_STATE_KILLED
                || vm->faults[slot].state == MICROS_VM_FAULT_STATE_PM_CLAIMED)
                ? (MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE)
                : MICROS_THREAD_RTS_PAGEFAULT;

        {
            uint64_t rq_mask = micros_smp_online_slot_mask();
            enum micros_kernel_object_error set_err;

            micros_smp_rq_lock_mask(rq_mask);
            set_err = micros_thread_runtime_flags_set(objects, current_thread, wait_flags);
            micros_smp_rq_unlock_mask(rq_mask);
            if (set_err != MICROS_KERNEL_OBJECT_OK) {
                return false;
            }
        }
        micros_perf_runtime_record_page_fault(hart);
        if (micros_scheduler_select_user_return(hart, frame) != MICROS_SCHEDULER_OK) {
            MICROS_TRAP_PANIC(hart->hardware_id, "vm-pagefault-return", frame);
        }
        return true;
    }
    if (
        vm->vm_fault_count >= MICROS_PROCESS_CAPACITY
        || vm->last_fault_token == UINT64_MAX
    ) {
        return false;
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_rq_lock_mask(rq_mask);
        if (
            micros_ipc_prepare_kernel_notification(
                registry, objects, vm->endpoint, MICROS_KERNEL_EVENT_VM_PAGEFAULT, &notify_plan
            ) != MICROS_IPC_OK
        ) {
            micros_smp_rq_unlock_mask(rq_mask);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return false;
        }
        if (
            micros_thread_runtime_flags_set(objects, current_thread, MICROS_THREAD_RTS_PAGEFAULT)
                != MICROS_KERNEL_OBJECT_OK
        ) {
            micros_smp_rq_unlock_mask(rq_mask);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return false;
        }

        if (objects->threads[current_thread.slot].page_faults < UINT32_MAX) {
            ++objects->threads[current_thread.slot].page_faults;
        }
        ++vm->last_fault_token;
        vm->faults[slot] = (struct micros_vm_fault_record){
            .state = MICROS_VM_FAULT_STATE_PENDING,
            .cause = (uint32_t)cause_code,
            .endpoint = process->primary_endpoint,
            .flags = 0,
            .fault_token = vm->last_fault_token,
            .fault_address = frame->stval,
            .fault_pc = frame->sepc,
            .fault_thread = current_thread,
        };
        tail = (uint16_t)((vm->vm_fault_head + vm->vm_fault_count) % MICROS_PROCESS_CAPACITY);
        vm->vm_fault_queue[tail] = slot;
        ++vm->vm_fault_count;
        micros_ipc_commit_kernel_notification_prevalidated(registry, objects, &notify_plan);
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    }
    micros_perf_runtime_record_page_fault(hart);

    if (micros_scheduler_select_user_return(hart, frame) != MICROS_SCHEDULER_OK) {
        MICROS_TRAP_PANIC(hart->hardware_id, "vm-pagefault-return", frame);
    }
    return true;
}

bool micros_vm_dynamic_enqueue_vm_fault(
    struct micros_process_handle owner,
    struct micros_thread_handle thread_handle,
    uint64_t fault_address,
    uint64_t fault_pc,
    uint32_t cause_code
)
{
    const struct micros_bootstrap_control_state *bootstrap = micros_bootstrap_runtime_state();
    struct micros_vm_handoff_state *vm = micros_vm_handoff_runtime_authoritative_state();
    struct micros_kernel_objects *objects = micros_kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry = micros_ipc_runtime_authoritative_registry();
    const struct micros_process *process;
    const struct micros_thread *thread;
    struct micros_ipc_kernel_notification_plan notify_plan;
    uint16_t slot = owner.slot;
    uint16_t tail;

    if (
        bootstrap == NULL
        || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        || vm == NULL
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || objects == NULL
        || registry == NULL
        || slot >= MICROS_PROCESS_CAPACITY
        || !micros_vm_dynamic_address_is_valid(fault_address)
        || vm->mappings[slot].phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
        || !micros_vm_handoff_syscall_process_handles_equal(vm->mappings[slot].process, owner)
        || micros_process_resolve(objects, owner, &process) != MICROS_KERNEL_OBJECT_OK
        || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
        || micros_thread_resolve(objects, thread_handle, &thread) != MICROS_KERNEL_OBJECT_OK
        || !micros_vm_handoff_syscall_process_handles_equal(thread->owner, owner)
        || (thread->runtime_flags & ~MICROS_THREAD_RTS_NO_QUANTUM) != 0
    ) {
        return false;
    }
    if (vm->faults[slot].state != MICROS_VM_FAULT_STATE_NONE) {
        if (process->live_thread_count <= 1U) {
            return false;
        }
        uint32_t wait_flags =
            (vm->faults[slot].state == MICROS_VM_FAULT_STATE_KILLED
                || vm->faults[slot].state == MICROS_VM_FAULT_STATE_PM_CLAIMED)
                ? (MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE)
                : MICROS_THREAD_RTS_PAGEFAULT;

        {
            uint64_t rq_mask = micros_smp_online_slot_mask();
            enum micros_kernel_object_error set_err;

            micros_smp_rq_lock_mask(rq_mask);
            set_err = micros_thread_runtime_flags_set(objects, thread_handle, wait_flags);
            micros_smp_rq_unlock_mask(rq_mask);
            return set_err == MICROS_KERNEL_OBJECT_OK;
        }
    }
    if (
        vm->vm_fault_count >= MICROS_PROCESS_CAPACITY
        || vm->last_fault_token == UINT64_MAX
    ) {
        return false;
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_rq_lock_mask(rq_mask);
        if (
            micros_ipc_prepare_kernel_notification(
                registry, objects, vm->endpoint, MICROS_KERNEL_EVENT_VM_PAGEFAULT, &notify_plan
            ) != MICROS_IPC_OK
        ) {
            micros_smp_rq_unlock_mask(rq_mask);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return false;
        }
        if (
            micros_thread_runtime_flags_set(
                objects, thread_handle, MICROS_THREAD_RTS_PAGEFAULT
            ) != MICROS_KERNEL_OBJECT_OK
        ) {
            micros_smp_rq_unlock_mask(rq_mask);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return false;
        }
        if (objects->threads[thread_handle.slot].page_faults < UINT32_MAX) {
            ++objects->threads[thread_handle.slot].page_faults;
        }
        ++vm->last_fault_token;
        vm->faults[slot] = (struct micros_vm_fault_record){
            .state = MICROS_VM_FAULT_STATE_PENDING,
            .cause = cause_code,
            .endpoint = process->primary_endpoint,
            .flags = 0,
            .fault_token = vm->last_fault_token,
            .fault_address = fault_address,
            .fault_pc = fault_pc,
            .fault_thread = thread_handle,
        };
        tail = (uint16_t)((vm->vm_fault_head + vm->vm_fault_count) % MICROS_PROCESS_CAPACITY);
        vm->vm_fault_queue[tail] = slot;
        ++vm->vm_fault_count;
        micros_ipc_commit_kernel_notification_prevalidated(registry, objects, &notify_plan);
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    }
    return true;
}

bool micros_vm_dynamic_enqueue_pm_fault(
    struct micros_process_handle owner,
    struct micros_thread_handle thread_handle,
    uint32_t cause_code
)
{
    const struct micros_bootstrap_control_state *bootstrap = micros_bootstrap_runtime_state();
    const struct micros_pm_control_state *pm_control = micros_pm_control_runtime_state();
    struct micros_vm_handoff_state *vm = micros_vm_handoff_runtime_authoritative_state();
    struct micros_kernel_objects *objects = micros_kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry = micros_ipc_runtime_authoritative_registry();
    const struct micros_process *process;
    const struct micros_thread *thread;
    struct micros_ipc_kernel_notification_plan notify_plan;
    uint16_t slot = owner.slot;
    uint16_t tail;

    if (
        bootstrap == NULL
        || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        || pm_control == NULL
        || vm == NULL
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || objects == NULL
        || registry == NULL
        || slot >= MICROS_PROCESS_CAPACITY
        || micros_process_resolve(objects, owner, &process) != MICROS_KERNEL_OBJECT_OK
        || micros_thread_resolve(objects, thread_handle, &thread) != MICROS_KERNEL_OBJECT_OK
        || !micros_vm_handoff_syscall_process_handles_equal(thread->owner, owner)
    ) {
        return false;
    }
    if (process->privilege_profile == MICROS_PRIVILEGE_PROFILE_APPLICATION) {
        if (
            vm->mappings[slot].phase != MICROS_VM_KERNEL_MAPPING_ACTIVE
            || !micros_vm_handoff_syscall_process_handles_equal(vm->mappings[slot].process, owner)
        ) {
            return false;
        }
    } else if (!profile_is_recoverable_core_service(bootstrap, process->privilege_profile)) {
        return false;
    }
    if (vm->faults[slot].state != MICROS_VM_FAULT_STATE_NONE) {
        if (
            cause_code == MICROS_FAULT_CAUSE_SYSCALL_ENTRY
            || cause_code == MICROS_FAULT_CAUSE_SYSCALL_EXIT
            || process->live_thread_count <= 1U
        ) {
            return false;
        }
        if (
            vm->faults[slot].state == MICROS_VM_FAULT_STATE_PENDING
            || vm->faults[slot].state == MICROS_VM_FAULT_STATE_CLAIMED
        ) {
            vm->faults[slot].flags |= MICROS_VM_FAULT_FLAG_KILL_PENDING;
        }
        {
            uint64_t rq_mask = micros_smp_online_slot_mask();
            enum micros_kernel_object_error set_err;

            micros_smp_rq_lock_mask(rq_mask);
            set_err = micros_thread_runtime_flags_set(
                objects, thread_handle, MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE
            );
            micros_smp_rq_unlock_mask(rq_mask);
            return set_err == MICROS_KERNEL_OBJECT_OK;
        }
    }
    if (vm->pm_fault_count >= MICROS_PROCESS_CAPACITY) {
        return false;
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_rq_lock_mask(rq_mask);
        if (
            micros_ipc_prepare_kernel_notification(
                registry, objects, pm_control->endpoint, MICROS_KERNEL_EVENT_PM_FAULT_EXIT, &notify_plan
            ) != MICROS_IPC_OK
        ) {
            micros_smp_rq_unlock_mask(rq_mask);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return false;
        }
        if (
            micros_thread_runtime_flags_set(
                objects, thread_handle, MICROS_THREAD_RTS_PAGEFAULT | MICROS_THREAD_RTS_INACTIVE
            ) != MICROS_KERNEL_OBJECT_OK
        ) {
            micros_smp_rq_unlock_mask(rq_mask);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return false;
        }
        vm->faults[slot] = (struct micros_vm_fault_record){
            .state = MICROS_VM_FAULT_STATE_KILLED,
            .cause = cause_code,
            .endpoint = process->primary_endpoint,
            .fault_pc = thread->user_context.sepc,
            .fault_thread = thread_handle,
        };
        tail = (uint16_t)((vm->pm_fault_head + vm->pm_fault_count) % MICROS_PROCESS_CAPACITY);
        vm->pm_fault_queue[tail] = slot;
        ++vm->pm_fault_count;
        micros_ipc_commit_kernel_notification_prevalidated(registry, objects, &notify_plan);
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    }
    return true;
}

bool micros_vm_dynamic_handle_user_exception(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    uint64_t cause_code
)
{
    const struct micros_bootstrap_control_state *bootstrap = micros_bootstrap_runtime_state();
    struct micros_kernel_objects *objects = micros_kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry = micros_ipc_runtime_authoritative_registry();
    struct micros_thread_handle current_thread;
    const struct micros_thread *thread;
    const struct micros_process *process;

    if (
        cause_code != MICROS_EXCEPTION_INSTRUCTION_MISALIGNED
        && cause_code != MICROS_EXCEPTION_INSTRUCTION_ACCESS_FAULT
        && cause_code != MICROS_EXCEPTION_ILLEGAL_INSTRUCTION
        && cause_code != MICROS_EXCEPTION_BREAKPOINT
        && cause_code != MICROS_EXCEPTION_LOAD_ADDRESS_MISALIGNED
        && cause_code != MICROS_EXCEPTION_LOAD_ACCESS_FAULT
        && cause_code != MICROS_EXCEPTION_STORE_ADDRESS_MISALIGNED
        && cause_code != MICROS_EXCEPTION_STORE_ACCESS_FAULT
    ) {
        return false;
    }
    if (
        objects == NULL
        || registry == NULL
        || micros_hart_current_thread(
               objects, micros_kernel_object_runtime_hart_handle(hart), &current_thread
           ) != MICROS_KERNEL_OBJECT_OK
        || micros_thread_resolve(objects, current_thread, &thread) != MICROS_KERNEL_OBJECT_OK
        || micros_process_resolve(objects, thread->owner, &process) != MICROS_KERNEL_OBJECT_OK
        || (thread->runtime_flags & ~MICROS_THREAD_RTS_NO_QUANTUM) != 0
        || !micros_vm_dynamic_enqueue_pm_fault(thread->owner, current_thread, (uint32_t)cause_code)
    ) {
        return false;
    }
    if (
        bootstrap != NULL
        && bootstrap->phase == MICROS_BOOTSTRAP_PHASE_SEALED
        && profile_is_recoverable_core_service(bootstrap, process->privilege_profile)
    ) {
        struct micros_hart_handle hart_handle = micros_kernel_object_runtime_hart_handle(hart);
        struct micros_process_handle fault_owner = thread->owner;
        micros_endpoint_t fault_endpoint = process->primary_endpoint;
        uint8_t fault_profile = (uint8_t)process->privilege_profile;
        struct micros_grant_registry *grants = micros_grant_runtime_authoritative_registry();

        micros_smp_rq_lock(hart_handle.slot);
        hart->current_thread = (struct micros_thread_handle){0U, 0U};
        hart->trap.primary_stack_bottom = hart->idle_primary_stack_bottom;
        hart->trap.primary_stack_top = hart->idle_primary_stack_top;
        micros_smp_rq_unlock(hart_handle.slot);

        if (grants != NULL) {
            (void)micros_bootstrap_runtime_teardown_faulted_core_service(
                objects, registry, grants, hart,
                fault_owner, current_thread, fault_endpoint, fault_profile
            );
        }
        if (
            micros_scheduler_select_captured_user_return(hart, frame)
                != MICROS_SCHEDULER_OK
        ) {
            MICROS_TRAP_PANIC(hart->hardware_id, "core-service-exception-return", frame);
        }
        return true;
    }
    if (micros_scheduler_select_user_return(hart, frame) != MICROS_SCHEDULER_OK) {
        MICROS_TRAP_PANIC(hart->hardware_id, "user-exception-return", frame);
    }
    return true;
}

static enum micros_syscall_abi_result handle_fault_dequeue(
    struct micros_vm_handoff_state *vm,
    uint64_t output_address
)
{
    struct vm_fixed_object_plan output_plan;
    struct micros_vm_page_fault_info info;
    uint16_t slot;
    struct micros_vm_fault_record *fault;

    if (output_address == 0 || (output_address % 8) != 0) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (
        micros_vm_handoff_syscall_prepare_fixed_object(
            vm->process, output_address, MICROS_VM_PAGE_FAULT_INFO_SIZE,
            MICROS_SV39_PERMISSION_WRITE, &output_plan
        ) != VM_FIXED_OBJECT_OK
    ) {
        return MICROS_SYSCALL_ABI_MEMORY_FAULT;
    }
    if (vm->vm_fault_count == 0) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    slot = vm->vm_fault_queue[vm->vm_fault_head];
    if (slot >= MICROS_PROCESS_CAPACITY || vm->faults[slot].state != MICROS_VM_FAULT_STATE_PENDING) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    vm->vm_fault_head = (uint16_t)((vm->vm_fault_head + 1U) % MICROS_PROCESS_CAPACITY);
    --vm->vm_fault_count;
    fault = &vm->faults[slot];
    fault->state = MICROS_VM_FAULT_STATE_CLAIMED;
    info = (struct micros_vm_page_fault_info){
        .version = MICROS_VM_PAGE_FAULT_INFO_VERSION,
        .size = MICROS_VM_PAGE_FAULT_INFO_SIZE,
        .endpoint = fault->endpoint,
        .cause = fault->cause,
        .fault_token = fault->fault_token,
        .fault_address = fault->fault_address,
        .fault_pc = fault->fault_pc,
    };
    micros_vm_handoff_syscall_write_fixed_object_prevalidated(&output_plan, &info);
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result handle_fault_kill(
    struct micros_vm_handoff_state *vm,
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint_value,
    uint64_t fault_token,
    uint32_t cause
);

static enum micros_syscall_abi_result handle_fault_resume(
    struct micros_vm_handoff_state *vm,
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint_value,
    uint64_t fault_token
)
{
    const struct micros_endpoint_record *endpoint;
    const struct micros_process *process;
    struct micros_thread_handle fault_thread;
    struct micros_thread_handle threads[MICROS_PROCESS_MAX_THREADS];
    size_t thread_count = 0U;
    const struct micros_hart *current_hart = micros_kernel_object_runtime_current_hart();
    uint16_t slot;

    if (fault_token == 0) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (
        micros_endpoint_resolve_active(registry, objects, endpoint_value, &endpoint) != MICROS_ENDPOINT_OK
        || micros_process_resolve(objects, endpoint->owner, &process) != MICROS_KERNEL_OBJECT_OK
        || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    slot = endpoint->owner.slot;
    if (
        vm->faults[slot].state != MICROS_VM_FAULT_STATE_CLAIMED
        || vm->faults[slot].endpoint != endpoint_value
        || vm->faults[slot].fault_token != fault_token
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    fault_thread = vm->faults[slot].fault_thread;
    if (fault_thread.generation == 0U && process->live_thread_count == 1U) {
        fault_thread = process->sole_thread;
    }
    if (fault_thread.generation != 0U) {
        const struct micros_thread *thread;

        if (
            micros_thread_resolve(objects, fault_thread, &thread) != MICROS_KERNEL_OBJECT_OK
            || (thread->runtime_flags
                & ~(MICROS_THREAD_RTS_NO_QUANTUM | MICROS_THREAD_RTS_SIGNAL_STOP))
                != MICROS_THREAD_RTS_PAGEFAULT
        ) {
            return MICROS_SYSCALL_ABI_STATE;
        }
    }
    if ((vm->faults[slot].flags & MICROS_VM_FAULT_FLAG_KILL_PENDING) != 0) {
        return handle_fault_kill(vm, registry, objects, endpoint_value, fault_token, 0);
    }
    if (
        micros_process_collect_live_threads(
            objects, endpoint->owner, threads, MICROS_PROCESS_MAX_THREADS, &thread_count
        )
    ) {
        for (size_t i = 0; i < thread_count; ++i) {
            const struct micros_thread *t;

            if (
                micros_thread_resolve(objects, threads[i], &t) == MICROS_KERNEL_OBJECT_OK
                && (t->runtime_flags & MICROS_THREAD_RTS_PAGEFAULT) != 0U
                && (t->runtime_flags & MICROS_THREAD_RTS_INACTIVE) == 0U
            ) {
                size_t rq_slot = t->scheduler_hart.slot;
                enum micros_kernel_object_error unset_err;

                if (rq_slot < MICROS_HART_CAPACITY) {
                    micros_smp_rq_lock(rq_slot);
                }
                unset_err = micros_thread_runtime_flags_unset(
                    objects, threads[i], MICROS_THREAD_RTS_PAGEFAULT
                );
                if (rq_slot < MICROS_HART_CAPACITY) {
                    micros_smp_rq_unlock(rq_slot);
                }
                if (unset_err != MICROS_KERNEL_OBJECT_OK) {
                    return MICROS_SYSCALL_ABI_STATE;
                }
                micros_smp_notify_runnable_thread(objects, threads[i], current_hart);
            }
        }
    }
    micros_vm_handoff_syscall_clear_bytes(&vm->faults[slot], sizeof(vm->faults[slot]));
    return MICROS_SYSCALL_ABI_OK;
}

static enum micros_syscall_abi_result handle_fault_kill(
    struct micros_vm_handoff_state *vm,
    struct micros_endpoint_registry *registry,
    struct micros_kernel_objects *objects,
    micros_endpoint_t endpoint_value,
    uint64_t fault_token,
    uint32_t cause
)
{
    const struct micros_pm_control_state *pm_control = micros_pm_control_runtime_state();
    const struct micros_endpoint_record *endpoint;
    const struct micros_process *process;
    struct micros_thread_handle fault_thread;
    const struct micros_thread *thread;
    struct micros_ipc_kernel_notification_plan notify_plan;
    uint16_t slot;
    uint16_t tail;

    if (fault_token == 0 || pm_control == NULL || vm->pm_fault_count >= MICROS_PROCESS_CAPACITY) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    if (
        micros_endpoint_resolve_active(registry, objects, endpoint_value, &endpoint) != MICROS_ENDPOINT_OK
        || micros_process_resolve(objects, endpoint->owner, &process) != MICROS_KERNEL_OBJECT_OK
        || process->privilege_profile != MICROS_PRIVILEGE_PROFILE_APPLICATION
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    slot = endpoint->owner.slot;
    fault_thread = vm->faults[slot].fault_thread;
    if (fault_thread.generation == 0U && process->live_thread_count == 1U) {
        fault_thread = process->sole_thread;
    }
    if (
        vm->faults[slot].state != MICROS_VM_FAULT_STATE_CLAIMED
        || vm->faults[slot].endpoint != endpoint_value
        || vm->faults[slot].fault_token != fault_token
        || micros_thread_resolve(objects, fault_thread, &thread) != MICROS_KERNEL_OBJECT_OK
        || (thread->runtime_flags
            & ~(MICROS_THREAD_RTS_NO_QUANTUM | MICROS_THREAD_RTS_SIGNAL_STOP))
            != MICROS_THREAD_RTS_PAGEFAULT
    ) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    {
        uint64_t rq_mask = micros_smp_online_slot_mask();

        micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_IPC);
        micros_smp_rq_lock_mask(rq_mask);
        if (
            micros_ipc_prepare_kernel_notification(
                registry, objects, pm_control->endpoint, MICROS_KERNEL_EVENT_PM_FAULT_EXIT, &notify_plan
            ) != MICROS_IPC_OK
        ) {
            micros_smp_rq_unlock_mask(rq_mask);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return MICROS_SYSCALL_ABI_STATE;
        }
        if (
            micros_thread_runtime_flags_set(objects, fault_thread, MICROS_THREAD_RTS_INACTIVE)
                != MICROS_KERNEL_OBJECT_OK
        ) {
            micros_smp_rq_unlock_mask(rq_mask);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
            return MICROS_SYSCALL_ABI_STATE;
        }
        if (
            objects->threads[fault_thread.slot].ipc_delivery_pending
            && objects->threads[fault_thread.slot].ipc_inbound_message.reply_token == 0U
        ) {
            objects->threads[fault_thread.slot].ipc_receive_buffer = 0U;
            objects->threads[fault_thread.slot].ipc_delivery_pending = false;
            micros_vm_handoff_syscall_clear_bytes(
                &objects->threads[fault_thread.slot].ipc_inbound_message,
                sizeof(objects->threads[fault_thread.slot].ipc_inbound_message)
            );
            objects->threads[fault_thread.slot].ipc_staged_result = MICROS_IPC_OK;
        }
        vm->faults[slot].fault_thread = fault_thread;
        vm->faults[slot].state = MICROS_VM_FAULT_STATE_KILLED;
        vm->faults[slot].cause = cause != 0 ? cause : vm->faults[slot].cause;
        tail = (uint16_t)((vm->pm_fault_head + vm->pm_fault_count) % MICROS_PROCESS_CAPACITY);
        vm->pm_fault_queue[tail] = slot;
        ++vm->pm_fault_count;
        micros_ipc_commit_kernel_notification_prevalidated(registry, objects, &notify_plan);
        micros_smp_rq_unlock_mask(rq_mask);
        micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_IPC);
    }
    return MICROS_SYSCALL_ABI_OK;
}

static void vm_dynamic_refresh_maxrss(
    struct micros_kernel_objects *objects,
    const struct micros_vm_kernel_mapping_record *mapping,
    struct micros_process_handle process
)
{
    const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
    struct micros_thread_handle first_thread = {0, 0};
    struct micros_thread *thread;
    uint64_t pages;
    uint32_t kib;

    if (
        objects == NULL || mapping == NULL || ownership == NULL
        || process.slot >= MICROS_PROCESS_CAPACITY
        || !micros_process_find_first_live_thread(objects, process, &first_thread)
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

enum micros_syscall_return micros_vm_dynamic_syscall_handle(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_syscall_arguments *args,
    const struct micros_syscall_context *context
)
{
    const struct micros_bootstrap_control_state *bootstrap = micros_bootstrap_runtime_state();
    struct micros_endpoint_registry *registry = micros_ipc_runtime_authoritative_registry();
    struct micros_vm_handoff_state *vm = micros_vm_handoff_runtime_authoritative_state();
    struct micros_process_handle target_process;
    struct micros_vm_kernel_mapping_record *mapping = NULL;
    enum micros_syscall_abi_result result = MICROS_SYSCALL_ABI_ARGUMENT;

    (void)hart;
    if (
        !micros_vm_handoff_syscall_vm_is_authorized(vm, registry, context->objects, context)
    ) {
        return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_UNAUTHORIZED);
    }
    if (
        bootstrap == NULL
        || bootstrap->phase != MICROS_BOOTSTRAP_PHASE_SEALED
        || vm->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || vm->load.phase == MICROS_VM_LOAD_PHASE_LOADING
    ) {
        return micros_vm_handoff_syscall_return_result(frame, MICROS_SYSCALL_ABI_STATE);
    }

    switch (args->a0) {
    case MICROS_VM_DYNAMIC_FAULT_DEQUEUE:
        if (args->a2 != 0 || args->a3 != 0 || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else {
            result = handle_fault_dequeue(vm, args->a1);
        }
        break;
    case MICROS_VM_DYNAMIC_FAULT_RESUME:
        if (args->a1 > UINT32_MAX || args->a3 != 0 || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else {
            result = handle_fault_resume(vm, registry, context->objects, (micros_endpoint_t)args->a1, args->a2);
        }
        break;
    case MICROS_VM_DYNAMIC_FAULT_KILL:
        if (args->a1 > UINT32_MAX || args->a3 > UINT32_MAX || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else {
            result = handle_fault_kill(
                vm, registry, context->objects, (micros_endpoint_t)args->a1, args->a2, (uint32_t)args->a3
            );
        }
        break;
    case MICROS_VM_DYNAMIC_INSTALL_TABLE:
        if (args->a1 > UINT32_MAX || !dynamic_table_key_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_active_target(vm, registry, context->objects, (micros_endpoint_t)args->a1,
                                          false, &target_process, &mapping)) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            result = do_install_table(mapping, target_process, (uint32_t)args->a2, args->a3);
        }
        break;
    case MICROS_VM_DYNAMIC_REMOVE_TABLE:
        if (args->a1 > UINT32_MAX || !dynamic_table_key_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_active_target(vm, registry, context->objects, (micros_endpoint_t)args->a1,
                                          true, &target_process, &mapping)) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            result = do_remove_table(mapping, target_process, (uint32_t)args->a2, args->a3);
        }
        break;
    case MICROS_VM_DYNAMIC_MAP_PAGE: {
        bool load_flag = args->a5 == MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE
            || args->a5 == MICROS_VM_DYNAMIC_MAP_LOAD_SHARED
            || args->a5 == MICROS_VM_DYNAMIC_MAP_OVERWRITE_SHARED;
        bool swapoff_restore = args->a5 == MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE
            && args->a4 == MICROS_VM_PROT_NONE;

        if (args->a1 > UINT32_MAX || !dynamic_va_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 > UINT32_MAX || args->a5 > MICROS_VM_DYNAMIC_MAP_OVERWRITE_SHARED
            || (!load_flag && args->a6 != 0)) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (
            !(swapoff_restore
                ? resolve_reclaim_target(vm, registry, context->objects, (micros_endpoint_t)args->a1,
                                         &target_process, &mapping)
                : resolve_active_target(vm, registry, context->objects, (micros_endpoint_t)args->a1,
                                        false, &target_process, &mapping))
        ) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            result = do_map_page(
                vm, mapping, target_process, args->a2, args->a3,
                (uint32_t)args->a4, (uint32_t)args->a5, args->a6
            );
            if (result == MICROS_SYSCALL_ABI_OK) {
                vm_dynamic_refresh_maxrss(context->objects, mapping, target_process);
            }
        }
        break;
    }
    case MICROS_VM_DYNAMIC_PROTECT_PAGE: {
        bool reclaim_age = args->a5 == MICROS_VM_DYNAMIC_PROTECT_RECLAIM
            && args->a4 == MICROS_VM_PROT_NONE;

        if (args->a1 > UINT32_MAX || !dynamic_va_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 > UINT32_MAX
            || (args->a5 != MICROS_VM_DYNAMIC_PROTECT_NORMAL && !reclaim_age)
            || args->a6 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (
            !(reclaim_age
                ? resolve_reclaim_target(vm, registry, context->objects, (micros_endpoint_t)args->a1,
                                         &target_process, &mapping)
                : resolve_active_target(vm, registry, context->objects, (micros_endpoint_t)args->a1,
                                        false, &target_process, &mapping))
        ) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            result = do_protect_page(
                context->objects, mapping, target_process, (micros_endpoint_t)args->a1,
                reclaim_age, args->a2, args->a3, (uint32_t)args->a4
            );
        }
        break;
    }
    case MICROS_VM_DYNAMIC_EVICT_PAGE:
        if (args->a1 > UINT32_MAX || !dynamic_va_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0
            || (args->a4 != MICROS_VM_DYNAMIC_EVICT_MAPPED && args->a4 != MICROS_VM_DYNAMIC_EVICT_HIDDEN)
            || args->a5 == 0 || args->a6 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_reclaim_target(vm, registry, context->objects, (micros_endpoint_t)args->a1,
                                           &target_process, &mapping)) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            result = do_evict_page(
                vm, context->objects, mapping, target_process, (micros_endpoint_t)args->a1,
                args->a2, args->a3, (uint32_t)args->a4, args->a5
            );
        }
        break;
    case MICROS_VM_DYNAMIC_UNMAP_PAGE:
        if (args->a1 > UINT32_MAX || !dynamic_va_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 > UINT32_MAX || args->a5 != 0 || args->a6 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_active_target(vm, registry, context->objects, (micros_endpoint_t)args->a1,
                                          true, &target_process, &mapping)) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            result = do_unmap_page(mapping, target_process, args->a2, args->a3, (uint32_t)args->a4);
        }
        break;
    case MICROS_VM_DYNAMIC_EXIT_UNMAP_PAGE:
        if (!dynamic_va_is_valid(args->a3) || args->a4 == 0
            || (args->a4 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0 || args->a5 > UINT32_MAX) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_exit_target(vm, args->a1, args->a2, args->a6, &target_process, &mapping)) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            result = do_unmap_page(mapping, target_process, args->a3, args->a4, (uint32_t)args->a5);
        }
        break;
    case MICROS_VM_DYNAMIC_EXIT_REMOVE_TABLE:
        if (!dynamic_table_key_is_valid(args->a3) || args->a4 == 0
            || (args->a4 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0 || args->a5 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_exit_target(vm, args->a1, args->a2, args->a6, &target_process, &mapping)) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            result = do_remove_table(mapping, target_process, (uint32_t)args->a3, args->a4);
        }
        break;
    case MICROS_VM_DYNAMIC_FORK_INSTALL_TABLE:
        if (args->a1 == 0 || args->a2 == 0 || !dynamic_table_key_is_valid(args->a3)
            || args->a4 == 0 || (args->a4 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0
            || args->a5 != 0 || args->a6 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_fork_prepared_child(
                       vm, registry, context->objects, MICROS_ENDPOINT_NONE,
                       args->a1, args->a2, NULL, NULL, &target_process, &mapping)) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            result = do_install_table(mapping, target_process, (uint32_t)args->a3, args->a4);
        }
        break;
    case MICROS_VM_DYNAMIC_FORK_SHARE_PAGE: {
        struct micros_process_handle parent_process;
        struct micros_vm_kernel_mapping_record *parent_mapping = NULL;

        if (args->a1 > UINT32_MAX || args->a1 == MICROS_ENDPOINT_NONE
            || args->a1 == MICROS_ENDPOINT_ANY || args->a2 == 0 || args->a3 == 0
            || !dynamic_va_is_valid(args->a4) || args->a5 == 0
            || (args->a5 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0 || args->a6 > UINT32_MAX) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_fork_prepared_child(
                       vm, registry, context->objects, (micros_endpoint_t)args->a1,
                       args->a2, args->a3, &parent_process, &parent_mapping,
                       &target_process, &mapping)) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            result = do_fork_share_page(
                parent_mapping, parent_process, mapping, target_process,
                args->a4, args->a5, (uint32_t)args->a6
            );
        }
        break;
    }
    case MICROS_VM_DYNAMIC_COW_SPLIT:
        if (args->a1 > UINT32_MAX || !dynamic_va_is_valid(args->a2)
            || args->a3 == 0 || (args->a3 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0
            || args->a4 == 0 || (args->a4 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0
            || args->a5 > UINT32_MAX || args->a6 > UINT32_MAX) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (!resolve_active_target(vm, registry, context->objects, (micros_endpoint_t)args->a1,
                                          false, &target_process, &mapping)) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            result = do_cow_split(
                mapping, target_process, args->a2, args->a3, args->a4,
                (uint32_t)args->a5, (uint32_t)args->a6
            );
            if (result == MICROS_SYSCALL_ABI_OK) {
                vm_dynamic_refresh_maxrss(context->objects, mapping, target_process);
            }
        }
        break;
    case MICROS_VM_DYNAMIC_RELEASE_SHARED_FRAME: {
        const struct micros_frame_ownership *ownership = micros_frame_ownership_runtime_ledger();
        struct micros_frame_owner owner;
        uint64_t frame_index = 0;

        if (args->a1 == 0 || (args->a1 & (MICROS_SV39_PAGE_SIZE - 1U)) != 0
            || args->a2 != 0 || args->a3 != 0 || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (
            ownership == NULL
            || micros_user_address_space_active_root() != vm->root_physical_address
            || micros_frame_ownership_lookup(ownership, args->a1, &owner) != MICROS_FRAME_OWNERSHIP_OK
            || owner.kind != MICROS_FRAME_OWNER_VM_SHARED_RW
            || owner.slot != 0
            || owner.generation != 1
            || owner.reserved != 0
            || micros_frame_ownership_runtime_shared_release_preflight(args->a1, &frame_index)
                != MICROS_FRAME_OWNERSHIP_OK
        ) {
            result = MICROS_SYSCALL_ABI_STATE;
        } else {
            micros_smp_domain_lock_acquire(MICROS_LOCK_DOMAIN_MM);
            micros_frame_ownership_runtime_shared_release_commit(frame_index);
            micros_smp_domain_lock_release(MICROS_LOCK_DOMAIN_MM);
            result = MICROS_SYSCALL_ABI_OK;
        }
        break;
    }
    case MICROS_VM_DYNAMIC_READ_ENTROPY: {
        struct vm_fixed_object_plan output_plan;
        uint64_t entropy_word;

        if (args->a1 == 0 || (args->a1 % 8U) != 0
            || args->a2 != 0 || args->a3 != 0 || args->a4 != 0 || args->a5 != 0 || args->a6 != 0) {
            result = MICROS_SYSCALL_ABI_ARGUMENT;
        } else if (
            micros_vm_handoff_syscall_prepare_fixed_object(
                vm->process, args->a1, sizeof(entropy_word),
                MICROS_SV39_PERMISSION_WRITE, &output_plan
            ) != VM_FIXED_OBJECT_OK
        ) {
            result = MICROS_SYSCALL_ABI_MEMORY_FAULT;
        } else {
            static uint64_t vm_aslr_entropy_seq;
            const struct micros_hart *cur_hart = micros_kernel_object_runtime_current_hart();
            uint64_t hart_mix = cur_hart != NULL ? ((uint64_t)cur_hart->hardware_id << 56) : 0U;
            uint64_t seq = __atomic_add_fetch(&vm_aslr_entropy_seq, 1U, __ATOMIC_RELAXED);

            entropy_word = riscv_read_time() ^ hart_mix ^ (seq * UINT64_C(0x9e3779b97f4a7c15));
            micros_vm_handoff_syscall_write_fixed_object_prevalidated(&output_plan, &entropy_word);
            result = MICROS_SYSCALL_ABI_OK;
        }
        break;
    }
    default:
        result = MICROS_SYSCALL_ABI_ARGUMENT;
        break;
    }
    return micros_vm_handoff_syscall_return_result(frame, result);
}

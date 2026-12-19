#include "servers/vm/vm_dynamic_runtime.h"

#include "lib/runtime/memory.h"
#include "lib/runtime/raw_syscall.h"
#include "lib/vm/vm_load_token.h"
#include "micros/blk.h"
#include "micros/runtime.h"
#include "micros/spawn.h"
#include "micros/sv39.h"
#include "micros/vm_dynamic.h"
#include "servers/vm/vm_aslr.h"
#include "servers/vm/vm_dynamic.h"
#include "servers/vm/vm_internal.h"

static struct micros_vm_region_store vm_region_store;
static uint8_t vm_populate_page[MICROS_VM_DYNAMIC_PAGE_SIZE];
static uint8_t vm_swap_read_page[MICROS_VM_DYNAMIC_PAGE_SIZE];
static uint8_t vm_swap_write_page[MICROS_VM_DYNAMIC_PAGE_SIZE];

static size_t application_slot(micros_endpoint_t endpoint)
{
    return endpoint & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);
}

static bool rt_has_free_frames(void *context, size_t count)
{
    struct micros_vm_service *service = context;

    return vm_core_has_free_frames(service->state, count);
}

static bool rt_alloc_frame(void *context, uint64_t *physical_address)
{
    struct micros_vm_service *service = context;

    return vm_core_reserve_file_frame(service->state, physical_address) == MICROS_VM_CORE_OK;
}

static void rt_free_frame(void *context, uint64_t physical_address)
{
    struct micros_vm_service *service = context;
    struct micros_vm_state *state = service->state;
    uint64_t frame = 0;

    if (!vm_core_physical_to_frame_index(state, physical_address, &frame)) {
        __builtin_trap();
    }
    uint8_t local = state->boot_info->frame_states[frame];
    if (local == MICROS_VM_LOCAL_FRAME_PROCESS_PAGE_TABLE) {
        if (state->dynamic_table_count == 0) {
            __builtin_trap();
        }
        --state->dynamic_table_count;
    } else if (local == MICROS_VM_LOCAL_FRAME_PROCESS_WIRED) {
        if (state->dynamic_wired_count == 0) {
            __builtin_trap();
        }
        --state->dynamic_wired_count;
    } else if (local != MICROS_VM_LOCAL_FRAME_LOAD_RESERVED) {
        __builtin_trap();
    }
    vm_core_release_frame_prevalidated(state, frame);
}

static bool rt_resolve_application(
    void *context,
    micros_endpoint_t endpoint,
    uint16_t *process_slot
)
{
    const struct micros_vm_service *service = context;
    const struct micros_vm_state *state = service->state;
    size_t slot = application_slot(endpoint);
    const struct micros_vm_mapping_record *record;

    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || slot >= MICROS_VM_MAPPING_RECORD_CAPACITY
    ) {
        return false;
    }
    record = &state->mapping_records[slot];
    if (
        record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
        || record->process_generation != (endpoint >> MICROS_ENDPOINT_SLOT_BITS)
    ) {
        return false;
    }
    *process_slot = (uint16_t)slot;
    return true;
}

static bool rt_static_range_is_mapped(
    void *context,
    uint16_t process_slot,
    uint64_t start_va,
    uint64_t end_va
)
{
    const struct micros_vm_service *service = context;
    const struct micros_vm_state *state = service->state;
    const struct micros_vm_mapping_record *record;
    uint64_t pages;

    if (
        process_slot >= MICROS_VM_MAPPING_RECORD_CAPACITY
        || start_va >= end_va
        || (start_va & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
        || (end_va & (MICROS_VM_DYNAMIC_PAGE_SIZE - 1U)) != 0
    ) {
        return false;
    }
    record = &state->mapping_records[process_slot];
    if (record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE) {
        return false;
    }
    pages = (end_va - start_va) / MICROS_VM_DYNAMIC_PAGE_SIZE;
    if (pages > record->entry_count) {
        return false;
    }
    for (uint64_t va = start_va; va < end_va; va += MICROS_VM_DYNAMIC_PAGE_SIZE) {
        bool found = false;

        for (uint8_t i = 0; i < record->entry_count; ++i) {
            if (
                record->entries[i].role == MICROS_VM_MAPPING_ENTRY_USER_PAGE
                && record->entries[i].virtual_address == va
            ) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

static enum micros_syscall_abi_result rt_install_table(
    void *context,
    micros_endpoint_t endpoint,
    uint32_t table_key,
    uint64_t physical_address
)
{
    struct micros_vm_service *service = context;
    struct micros_vm_state *state = service->state;
    micros_runtime_result_t result = micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_INSTALL_TABLE, endpoint, table_key, physical_address,
        0, 0, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );

    if (result == MICROS_SYSCALL_ABI_OK) {
        uint64_t frame = 0;
        if (!vm_core_physical_to_frame_index(state, physical_address, &frame)) {
            __builtin_trap();
        }
        state->boot_info->frame_states[frame] = MICROS_VM_LOCAL_FRAME_PROCESS_PAGE_TABLE;
        ++state->dynamic_table_count;
    }
    return (enum micros_syscall_abi_result)result;
}

static enum micros_syscall_abi_result rt_remove_table(
    void *context,
    micros_endpoint_t endpoint,
    uint32_t table_key,
    uint64_t physical_address
)
{
    (void)context;
    return (enum micros_syscall_abi_result)micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_REMOVE_TABLE, endpoint, table_key, physical_address,
        0, 0, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );
}

static enum micros_syscall_abi_result rt_map_page(
    void *context,
    micros_endpoint_t endpoint,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t prot,
    uint32_t flags
)
{
    struct micros_vm_service *service = context;
    struct micros_vm_state *state = service->state;
    micros_runtime_result_t result = micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_MAP_PAGE, endpoint, virtual_address, physical_address,
        prot, flags, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );

    if (
        result == MICROS_SYSCALL_ABI_OK
        && (flags == MICROS_VM_DYNAMIC_MAP_ZERO_NEW || flags == MICROS_VM_DYNAMIC_MAP_SHARED_NEW)
    ) {
        uint64_t frame = 0;
        if (!vm_core_physical_to_frame_index(state, physical_address, &frame)) {
            __builtin_trap();
        }
        state->boot_info->frame_states[frame] = MICROS_VM_LOCAL_FRAME_PROCESS_WIRED;
        ++state->dynamic_wired_count;
    }
    return (enum micros_syscall_abi_result)result;
}

static enum micros_syscall_abi_result rt_protect_page(
    void *context,
    micros_endpoint_t endpoint,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t prot
)
{
    (void)context;
    return (enum micros_syscall_abi_result)micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_PROTECT_PAGE, endpoint, virtual_address, physical_address,
        prot, 0, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );
}

static enum micros_syscall_abi_result rt_unmap_page(
    void *context,
    micros_endpoint_t endpoint,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t flags
)
{
    (void)context;
    return (enum micros_syscall_abi_result)micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_UNMAP_PAGE, endpoint, virtual_address, physical_address,
        flags, 0, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );
}

static enum micros_syscall_abi_result rt_fault_resume(
    void *context,
    micros_endpoint_t endpoint,
    uint64_t fault_token
)
{
    (void)context;
    return (enum micros_syscall_abi_result)micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_FAULT_RESUME, endpoint, fault_token,
        0, 0, 0, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );
}

static enum micros_syscall_abi_result rt_fault_kill(
    void *context,
    micros_endpoint_t endpoint,
    uint64_t fault_token,
    uint32_t cause
)
{
    (void)context;
    return (enum micros_syscall_abi_result)micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_FAULT_KILL, endpoint, fault_token, cause,
        0, 0, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );
}

static enum micros_syscall_abi_result rt_exit_unmap_page(
    void *context,
    uint64_t exit_token,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t flags
)
{
    (void)context;
    return (enum micros_syscall_abi_result)micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_EXIT_UNMAP_PAGE, exit_token, load_token,
        virtual_address, physical_address, flags, mapping_generation,
        MICROS_SYSCALL_ABI_VM_DYNAMIC
    );
}

static enum micros_syscall_abi_result rt_exit_remove_table(
    void *context,
    uint64_t exit_token,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint32_t table_key,
    uint64_t physical_address
)
{
    (void)context;
    return (enum micros_syscall_abi_result)micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_EXIT_REMOVE_TABLE, exit_token, load_token,
        table_key, physical_address, 0, mapping_generation,
        MICROS_SYSCALL_ABI_VM_DYNAMIC
    );
}

static enum micros_syscall_abi_result rt_fork_install_table(
    void *context,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    uint32_t table_key,
    uint64_t physical_address
)
{
    struct micros_vm_service *service = context;
    struct micros_vm_state *state = service->state;
    micros_runtime_result_t result = micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_FORK_INSTALL_TABLE, child_load_token, child_mapping_generation,
        table_key, physical_address, 0, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );

    if (result == MICROS_SYSCALL_ABI_OK) {
        uint64_t frame = 0;
        if (!vm_core_physical_to_frame_index(state, physical_address, &frame)) {
            __builtin_trap();
        }
        state->boot_info->frame_states[frame] = MICROS_VM_LOCAL_FRAME_PROCESS_PAGE_TABLE;
        ++state->dynamic_table_count;
    }
    return (enum micros_syscall_abi_result)result;
}

static enum micros_syscall_abi_result rt_fork_share_page(
    void *context,
    micros_endpoint_t parent_endpoint,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t flags
)
{
    (void)context;
    return (enum micros_syscall_abi_result)micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_FORK_SHARE_PAGE, parent_endpoint, child_load_token,
        child_mapping_generation, virtual_address, physical_address, flags,
        MICROS_SYSCALL_ABI_VM_DYNAMIC
    );
}

static enum micros_syscall_abi_result rt_cow_split(
    void *context,
    micros_endpoint_t endpoint,
    uint64_t virtual_address,
    uint64_t old_physical_address,
    uint64_t new_physical_address,
    uint32_t new_prot,
    uint32_t flags
)
{
    struct micros_vm_service *service = context;
    struct micros_vm_state *state = service->state;
    micros_runtime_result_t result = micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_COW_SPLIT, endpoint, virtual_address, old_physical_address,
        new_physical_address, new_prot, flags, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );

    if (result == MICROS_SYSCALL_ABI_OK && new_physical_address != old_physical_address) {
        uint64_t frame = 0;
        if (!vm_core_physical_to_frame_index(state, new_physical_address, &frame)) {
            __builtin_trap();
        }
        state->boot_info->frame_states[frame] = MICROS_VM_LOCAL_FRAME_PROCESS_WIRED;
        ++state->dynamic_wired_count;
    }
    return (enum micros_syscall_abi_result)result;
}

static bool rt_is_vfs_endpoint(void *context, micros_endpoint_t endpoint)
{
    const struct micros_vm_service *service = context;

    return service != NULL && endpoint == service->bindings.vfs;
}

static bool rt_copy_from_grant(void *context, micros_endpoint_t endpoint, uint32_t grant)
{
    micros_runtime_result_t status;

    (void)context;
    status = micros_runtime_grant_copy_from(
        endpoint, grant, 0, (uintptr_t)vm_populate_page, sizeof(vm_populate_page)
    );
    if (status != MICROS_SYSCALL_ABI_OK) {
        vm_core_zero_bytes(vm_populate_page, sizeof(vm_populate_page));
        return false;
    }
    return true;
}

static enum micros_syscall_abi_result rt_load_page(
    void *context,
    micros_endpoint_t endpoint,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t prot,
    uint32_t flags
)
{
    struct micros_vm_service *service = context;
    struct micros_vm_state *state = service->state;
    micros_runtime_result_t result = micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_MAP_PAGE, endpoint, virtual_address, physical_address,
        prot, flags, (uintptr_t)vm_populate_page, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );

    vm_core_zero_bytes(vm_populate_page, sizeof(vm_populate_page));
    if (
        result == MICROS_SYSCALL_ABI_OK
        && (flags == MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE || flags == MICROS_VM_DYNAMIC_MAP_LOAD_SHARED)
    ) {
        uint64_t frame = 0;
        if (!vm_core_physical_to_frame_index(state, physical_address, &frame)) {
            __builtin_trap();
        }
        state->boot_info->frame_states[frame] = MICROS_VM_LOCAL_FRAME_PROCESS_WIRED;
        ++state->dynamic_wired_count;
    }
    return (enum micros_syscall_abi_result)result;
}

static enum micros_syscall_abi_result rt_release_shared_frame(
    void *context,
    uint64_t physical_address
)
{
    (void)context;
    return (enum micros_syscall_abi_result)micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_RELEASE_SHARED_FRAME, physical_address,
        0, 0, 0, 0, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );
}

static uint32_t rt_static_page_count(
    void *context,
    uint16_t process_slot
)
{
    const struct micros_vm_service *service = context;
    const struct micros_vm_mapping_record *record;

    if (service == NULL || process_slot >= MICROS_VM_MAPPING_RECORD_CAPACITY) {
        return 0;
    }
    record = &service->state->mapping_records[process_slot];
    if (
        record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
        || record->entry_count <= MICROS_VM_PAGE_TABLE_FRAME_COUNT
    ) {
        return 0;
    }
    return (uint32_t)(record->entry_count - MICROS_VM_PAGE_TABLE_FRAME_COUNT);
}

static bool rt_copy_to_grant(
    void *context,
    micros_endpoint_t endpoint,
    uint32_t grant,
    const void *src,
    size_t length
)
{
    (void)context;
    return src != NULL
        && length != 0U
        && micros_runtime_grant_copy_to(endpoint, grant, 0, (uintptr_t)src, length)
            == MICROS_SYSCALL_ABI_OK;
}

static void rt_query_frame_stats(
    void *context,
    uint64_t *total_frames_out,
    uint64_t *free_frames_out,
    uint64_t *wired_frames_out,
    uint64_t *dynamic_wired_out,
    uint64_t *dynamic_table_out
)
{
    const struct micros_vm_service *service = context;
    const struct micros_vm_state *state = service != NULL ? service->state : NULL;
    uint64_t total = 0U;
    uint64_t free_cnt = 0U;
    uint64_t dyn_wired = 0U;
    uint64_t dyn_tbl = 0U;

    if (state != NULL) {
        total = state->boot_summary.managed_frame_count;
        size_t words = (size_t)((total + 63U) / 64U);

        if (words > MICROS_VM_FREE_BITMAP_WORDS) {
            words = MICROS_VM_FREE_BITMAP_WORDS;
        }
        for (size_t w = 0U; w < words; ++w) {
            free_cnt += (uint64_t)__builtin_popcountll(state->free_bitmap[w]);
        }
        dyn_wired = state->dynamic_wired_count;
        dyn_tbl = state->dynamic_table_count;
    }
    if (total_frames_out != NULL) {
        *total_frames_out = total;
    }
    if (free_frames_out != NULL) {
        *free_frames_out = free_cnt;
    }
    if (dynamic_wired_out != NULL) {
        *dynamic_wired_out = dyn_wired;
    }
    if (dynamic_table_out != NULL) {
        *dynamic_table_out = dyn_tbl;
    }
    if (wired_frames_out != NULL) {
        uint64_t accounted = free_cnt + dyn_wired + dyn_tbl;

        *wired_frames_out = total > accounted ? (total - accounted) : 0U;
    }
}

static uint64_t rt_read_entropy_ticks(void *context)
{
    uint64_t entropy_word = 0U;

    (void)context;
    if (micros_runtime_raw_syscall(
            MICROS_VM_DYNAMIC_READ_ENTROPY, (uintptr_t)&entropy_word,
            0, 0, 0, 0, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
        ) == MICROS_SYSCALL_ABI_OK) {
        return entropy_word;
    }
    return 0U;
}

static uint32_t sv39_perms_to_vm_prot(uint32_t perms)
{
    uint32_t prot = MICROS_VM_PROT_NONE;

    if ((perms & MICROS_SV39_PERMISSION_READ) != 0U) {
        prot |= MICROS_VM_PROT_READ;
    }
    if ((perms & MICROS_SV39_PERMISSION_WRITE) != 0U) {
        prot |= MICROS_VM_PROT_WRITE;
    }
    if ((perms & MICROS_SV39_PERMISSION_EXECUTE) != 0U) {
        prot |= MICROS_VM_PROT_EXEC;
    }
    return prot;
}

static void rt_query_static_maps(
    void *context,
    uint16_t process_slot,
    struct micros_vm_map_entry *entries,
    size_t max_entries,
    size_t *count_out
)
{
    const struct micros_vm_service *service = context;
    const struct micros_vm_mapping_record *record;
    size_t count = 0U;

    if (count_out != NULL) {
        *count_out = 0U;
    }
    if (service == NULL || entries == NULL || max_entries == 0U
        || process_slot >= MICROS_VM_MAPPING_RECORD_CAPACITY) {
        return;
    }
    record = &service->state->mapping_records[process_slot];
    if (record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
        || record->entry_count <= MICROS_VM_PAGE_TABLE_FRAME_COUNT) {
        return;
    }
    for (size_t i = MICROS_VM_PAGE_TABLE_FRAME_COUNT; i < record->entry_count; ++i) {
        const struct micros_vm_mapping_entry *me = &record->entries[i];
        uint64_t va = me->virtual_address;
        uint64_t va_end = va + (uint64_t)MICROS_VM_DYNAMIC_PAGE_SIZE;
        uint32_t prot = sv39_perms_to_vm_prot(me->permissions);
        uint32_t kind = (va >= MICROS_APPLICATION_STACK_BASE && va < MICROS_APPLICATION_STACK_TOP)
            ? MICROS_VM_MAP_ENTRY_KIND_STACK
            : MICROS_VM_MAP_ENTRY_KIND_IMAGE;

        if (count > 0U
            && entries[count - 1U].kind == kind
            && entries[count - 1U].prot == prot
            && entries[count - 1U].end == va) {
            entries[count - 1U].end = va_end;
            continue;
        }
        if (count >= max_entries) {
            break;
        }
        entries[count++] = (struct micros_vm_map_entry){
            .start = va,
            .end = va_end,
            .offset = kind == MICROS_VM_MAP_ENTRY_KIND_IMAGE
                ? (va - MICROS_APPLICATION_ENTRY) : 0U,
            .prot = prot,
            .flags = MICROS_VM_MAP_PRIVATE,
            .kind = kind,
            .reserved = 0U,
        };
    }
    if (count_out != NULL) {
        *count_out = count;
    }
}

static uint32_t rt_read_u32_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

static uint64_t rt_read_u64_le(const uint8_t *bytes)
{
    return (uint64_t)rt_read_u32_le(bytes)
        | ((uint64_t)rt_read_u32_le(bytes + 4) << 32);
}

static void rt_write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)(value & 0xffU);
    bytes[1] = (uint8_t)((value >> 8) & 0xffU);
    bytes[2] = (uint8_t)((value >> 16) & 0xffU);
    bytes[3] = (uint8_t)((value >> 24) & 0xffU);
}

static void rt_write_u64_le(uint8_t *bytes, uint64_t value)
{
    rt_write_u32_le(bytes, (uint32_t)value);
    rt_write_u32_le(bytes + 4, (uint32_t)(value >> 32));
}

static bool rt_blk_transfer(
    micros_endpoint_t blk,
    uint32_t block,
    micros_grant_t grant,
    uint32_t type,
    bool *stale_out
)
{
    uint64_t lba = (uint64_t)block * MICROS_BLK_SECTORS_PER_BLOCK;
    struct micros_ipc_message message;
    micros_runtime_result_t call_rc;

    if (stale_out != NULL) {
        *stale_out = false;
    }
    vm_core_zero_bytes(&message, sizeof(message));
    message.type = type;
    rt_write_u32_le(message.payload, MICROS_BLK_PROTOCOL_VERSION);
    rt_write_u32_le(
        message.payload + 4,
        type == MICROS_BLK_MESSAGE_WRITE ? MICROS_BLK_WRITE_FLAG_FUA : 0U
    );
    rt_write_u64_le(message.payload + 8, lba);
    rt_write_u32_le(message.payload + 16, MICROS_BLK_SECTORS_PER_BLOCK);
    rt_write_u32_le(message.payload + 20, grant);
    call_rc = micros_runtime_call(blk, &message);
    if (
        call_rc == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || call_rc == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING
    ) {
        if (stale_out != NULL) {
            *stale_out = true;
        }
        return false;
    }
    return call_rc == MICROS_SYSCALL_ABI_OK
        && message.source == blk
        && message.type == MICROS_BLK_MESSAGE_RESULT
        && message.reply_token == 0
        && rt_read_u32_le(message.payload) == MICROS_BLK_PROTOCOL_VERSION
        && rt_read_u32_le(message.payload + 4) == type
        && (int32_t)rt_read_u32_le(message.payload + 8) == MICROS_BLK_RESULT_OK
        && rt_read_u32_le(message.payload + 12) == MICROS_BLK_SECTORS_PER_BLOCK
        && rt_read_u64_le(message.payload + 16) == lba
        && rt_read_u64_le(message.payload + 24) == MICROS_VM_DYNAMIC_PAGE_SIZE;
}

static bool rt_slot_to_endpoint(
    void *context,
    uint16_t process_slot,
    micros_endpoint_t *endpoint_out
)
{
    const struct micros_vm_service *service = context;
    const struct micros_vm_mapping_record *record;

    if (service == NULL || endpoint_out == NULL
        || process_slot >= MICROS_VM_MAPPING_RECORD_CAPACITY) {
        return false;
    }
    record = &service->state->mapping_records[process_slot];
    if (record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE || record->process_generation == 0U) {
        return false;
    }
    *endpoint_out = ((uint32_t)record->process_generation << MICROS_ENDPOINT_SLOT_BITS)
        | (uint32_t)process_slot;
    return true;
}

static enum micros_syscall_abi_result rt_age_page(
    void *context,
    micros_endpoint_t endpoint,
    uint64_t virtual_address,
    uint64_t physical_address
)
{
    (void)context;
    return (enum micros_syscall_abi_result)micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_PROTECT_PAGE, endpoint, virtual_address, physical_address,
        MICROS_VM_PROT_NONE, MICROS_VM_DYNAMIC_PROTECT_RECLAIM, 0,
        MICROS_SYSCALL_ABI_VM_DYNAMIC
    );
}

static enum micros_syscall_abi_result rt_evict_page(
    void *context,
    micros_endpoint_t endpoint,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t flags
)
{
    struct micros_vm_service *service = context;
    struct micros_vm_state *state = service->state;
    micros_runtime_result_t result = micros_runtime_raw_syscall(
        MICROS_VM_DYNAMIC_EVICT_PAGE, endpoint, virtual_address, physical_address,
        flags, (uintptr_t)vm_populate_page, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
    );

    if (result == MICROS_SYSCALL_ABI_OK) {
        uint64_t frame = 0;

        if (!vm_core_physical_to_frame_index(state, physical_address, &frame)) {
            __builtin_trap();
        }
        if (state->boot_info->frame_states[frame] != MICROS_VM_LOCAL_FRAME_PROCESS_WIRED
            || state->dynamic_wired_count == 0U) {
            __builtin_trap();
        }
        state->boot_info->frame_states[frame] = MICROS_VM_LOCAL_FRAME_LOAD_RESERVED;
        --state->dynamic_wired_count;
    }
    return (enum micros_syscall_abi_result)result;
}

static bool rt_swap_write_block(void *context, uint32_t disk_block)
{
    const struct micros_vm_service *service = context;
    micros_grant_t grant = MICROS_GRANT_NONE;
    bool ok;

    if (service == NULL || service->bindings.blk == 0U
        || service->bindings.blk == MICROS_ENDPOINT_NONE) {
        return false;
    }
    micros_runtime_memcpy(vm_swap_write_page, vm_populate_page, sizeof(vm_swap_write_page));
    if (
        micros_runtime_grant_create(
            service->bindings.blk, (uintptr_t)vm_swap_write_page, sizeof(vm_swap_write_page),
            MICROS_GRANT_PERMISSION_READ, &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        vm_core_zero_bytes(vm_swap_write_page, sizeof(vm_swap_write_page));
        return false;
    }
    ok = rt_blk_transfer(service->bindings.blk, disk_block, grant, MICROS_BLK_MESSAGE_WRITE, NULL);
    {
        micros_runtime_result_t rev = micros_runtime_grant_revoke(grant);

        if (rev != MICROS_SYSCALL_ABI_OK && rev != MICROS_SYSCALL_ABI_STALE_GRANT) {
            __builtin_trap();
        }
    }
    vm_core_zero_bytes(vm_swap_write_page, sizeof(vm_swap_write_page));
    if (ok) {
        vm_core_zero_bytes(vm_populate_page, sizeof(vm_populate_page));
    }
    return ok;
}

static bool rt_swap_read_block(void *context, uint32_t disk_block, bool *stale_out)
{
    const struct micros_vm_service *service = context;
    micros_grant_t grant = MICROS_GRANT_NONE;
    micros_runtime_result_t gr_rc;
    bool ok;

    if (stale_out != NULL) {
        *stale_out = false;
    }
    if (service == NULL || service->bindings.blk == 0U
        || service->bindings.blk == MICROS_ENDPOINT_NONE) {
        return false;
    }
    gr_rc = micros_runtime_grant_create(
        service->bindings.blk, (uintptr_t)vm_swap_read_page, sizeof(vm_swap_read_page),
        MICROS_GRANT_PERMISSION_WRITE, &grant
    );
    if (gr_rc != MICROS_SYSCALL_ABI_OK || grant == MICROS_GRANT_NONE) {
        if (
            stale_out != NULL
            && (gr_rc == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
                || gr_rc == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING)
        ) {
            *stale_out = true;
        }
        return false;
    }
    ok = rt_blk_transfer(
        service->bindings.blk, disk_block, grant, MICROS_BLK_MESSAGE_READ, stale_out
    );
    {
        micros_runtime_result_t rev = micros_runtime_grant_revoke(grant);

        if (rev != MICROS_SYSCALL_ABI_OK && rev != MICROS_SYSCALL_ABI_STALE_GRANT) {
            __builtin_trap();
        }
    }
    if (!ok) {
        vm_core_zero_bytes(vm_swap_read_page, sizeof(vm_swap_read_page));
        return false;
    }
    micros_runtime_memcpy(vm_populate_page, vm_swap_read_page, sizeof(vm_populate_page));
    vm_core_zero_bytes(vm_swap_read_page, sizeof(vm_swap_read_page));
    return true;
}

static bool rt_copy_from_grant_bytes(
    void *context,
    micros_endpoint_t endpoint,
    uint32_t grant,
    void *dst,
    size_t length
)
{
    (void)context;
    return dst != NULL
        && length != 0U
        && micros_runtime_grant_copy_from(endpoint, grant, 0, (uintptr_t)dst, length)
            == MICROS_SYSCALL_ABI_OK;
}

static const struct micros_vm_dynamic_backend runtime_backend = {
    .alloc_frame = rt_alloc_frame,
    .free_frame = rt_free_frame,
    .has_free_frames = rt_has_free_frames,
    .resolve_application = rt_resolve_application,
    .static_range_is_mapped = rt_static_range_is_mapped,
    .install_table = rt_install_table,
    .remove_table = rt_remove_table,
    .map_page = rt_map_page,
    .protect_page = rt_protect_page,
    .unmap_page = rt_unmap_page,
    .fault_resume = rt_fault_resume,
    .fault_kill = rt_fault_kill,
    .exit_unmap_page = rt_exit_unmap_page,
    .exit_remove_table = rt_exit_remove_table,
    .fork_install_table = rt_fork_install_table,
    .fork_share_page = rt_fork_share_page,
    .cow_split = rt_cow_split,
    .is_vfs_endpoint = rt_is_vfs_endpoint,
    .copy_from_grant = rt_copy_from_grant,
    .load_page = rt_load_page,
    .release_shared_frame = rt_release_shared_frame,
    .static_page_count = rt_static_page_count,
    .copy_to_grant = rt_copy_to_grant,
    .query_frame_stats = rt_query_frame_stats,
    .read_entropy_ticks = rt_read_entropy_ticks,
    .query_static_maps = rt_query_static_maps,
    .slot_to_endpoint = rt_slot_to_endpoint,
    .age_page = rt_age_page,
    .evict_page = rt_evict_page,
    .swap_write_block = rt_swap_write_block,
    .swap_read_block = rt_swap_read_block,
    .copy_from_grant_bytes = rt_copy_from_grant_bytes,
};

void micros_vm_dynamic_runtime_init(void)
{
    micros_vm_region_store_init(&vm_region_store);
    (void)micros_vm_aslr_set_mode(&vm_region_store.aslr, MICROS_VM_ASLR_FULL);
}

bool micros_vm_dynamic_runtime_serve_user(
    struct micros_vm_service *service,
    const struct micros_ipc_message *request
)
{
    struct micros_ipc_message reply;

    if (service == NULL || request == NULL || request->reply_token == 0) {
        return false;
    }
    micros_vm_dynamic_handle_user_message(
        &vm_region_store, &runtime_backend, service, request, &reply
    );
    return micros_runtime_reply(request->reply_token, &reply) == MICROS_SYSCALL_ABI_OK;
}

bool micros_vm_dynamic_runtime_drain_faults(
    struct micros_vm_service *service
)
{
    if (service == NULL) {
        return false;
    }
    for (;;) {
        struct micros_vm_page_fault_info info;
        micros_runtime_result_t status;

        (void)micros_runtime_memset(&info, 0, sizeof(info));
        status = micros_runtime_raw_syscall(
            MICROS_VM_DYNAMIC_FAULT_DEQUEUE, (uintptr_t)&info,
            0, 0, 0, 0, 0, MICROS_SYSCALL_ABI_VM_DYNAMIC
        );

        if (status == MICROS_SYSCALL_ABI_STATE) {
            return true;
        }
        if (status != MICROS_SYSCALL_ABI_OK) {
            return false;
        }
        if (!micros_vm_dynamic_handle_page_fault(&vm_region_store, &runtime_backend, service, &info)) {
            return false;
        }
    }
}

bool micros_vm_dynamic_runtime_release_exit(
    struct micros_vm_service *service,
    uint64_t exit_token,
    uint64_t load_token,
    uint64_t mapping_generation
)
{
    size_t slot = micros_vm_load_token_slot(load_token);

    if (service == NULL || slot >= MICROS_PROCESS_CAPACITY) {
        return false;
    }
    return micros_vm_dynamic_release_process_exit(
        &vm_region_store, &runtime_backend, service, (uint16_t)slot,
        exit_token, load_token, mapping_generation
    );
}

bool micros_vm_dynamic_runtime_release_exec(
    struct micros_vm_service *service,
    micros_endpoint_t caller_endpoint
)
{
    uint16_t slot = 0;

    if (service == NULL || !rt_resolve_application(service, caller_endpoint, &slot)) {
        return false;
    }
    return micros_vm_dynamic_release_process_exec(
        &vm_region_store, &runtime_backend, service, slot, caller_endpoint
    );
}

enum micros_vm_service_error micros_vm_dynamic_runtime_fork_clone(
    struct micros_vm_service *service,
    micros_endpoint_t parent_endpoint,
    uint64_t child_load_token,
    uint64_t child_mapping_generation,
    enum micros_vm_control_result *result_out
)
{
    uint16_t parent_slot = 0;
    size_t child_slot = micros_vm_load_token_slot(child_load_token);

    if (result_out == NULL) {
        return MICROS_VM_SERVICE_ERROR_ARGUMENT;
    }
    if (
        service == NULL
        || !rt_resolve_application(service, parent_endpoint, &parent_slot)
        || child_slot >= MICROS_PROCESS_CAPACITY
    ) {
        *result_out = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    return micros_vm_dynamic_clone_fork(
        &vm_region_store, &runtime_backend, service,
        parent_slot, (uint16_t)child_slot,
        parent_endpoint, child_load_token, child_mapping_generation,
        result_out
    ) ? MICROS_VM_SERVICE_OK : MICROS_VM_SERVICE_ERROR_INVARIANT;
}

enum micros_vm_service_error micros_vm_dynamic_runtime_sync_rlimit(
    struct micros_vm_service *service,
    micros_endpoint_t target_endpoint,
    uint64_t rlim_as_bytes,
    uint64_t rlim_data_bytes,
    enum micros_vm_control_result *result_out
)
{
    size_t slot;
    const struct micros_vm_mapping_record *record;

    if (result_out == NULL) {
        return MICROS_VM_SERVICE_ERROR_ARGUMENT;
    }
    if (
        service == NULL
        || target_endpoint == MICROS_ENDPOINT_NONE
        || target_endpoint == MICROS_ENDPOINT_ANY
    ) {
        *result_out = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    slot = application_slot(target_endpoint);
    if (slot >= MICROS_VM_MAPPING_RECORD_CAPACITY) {
        *result_out = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    record = &service->state->mapping_records[slot];
    if (
        (record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
            && record->phase != MICROS_VM_MAPPING_RECORD_FROZEN)
        || record->process_generation != (target_endpoint >> MICROS_ENDPOINT_SLOT_BITS)
    ) {
        *result_out = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    if (!micros_vm_dynamic_set_rlimit(&vm_region_store, (uint16_t)slot, rlim_as_bytes, rlim_data_bytes)) {
        return MICROS_VM_SERVICE_ERROR_INVARIANT;
    }
    *result_out = MICROS_VM_CONTROL_RESULT_OK;
    return MICROS_VM_SERVICE_OK;
}

enum micros_vm_service_error micros_vm_dynamic_runtime_sync_sandbox(
    struct micros_vm_service *service,
    micros_endpoint_t target_endpoint,
    uint32_t sandbox_flags,
    uint32_t sandbox_promises,
    enum micros_vm_control_result *result_out
)
{
    size_t slot;
    const struct micros_vm_mapping_record *record;

    if (result_out == NULL) {
        return MICROS_VM_SERVICE_ERROR_ARGUMENT;
    }
    if (
        service == NULL
        || target_endpoint == MICROS_ENDPOINT_NONE
        || target_endpoint == MICROS_ENDPOINT_ANY
    ) {
        *result_out = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    slot = application_slot(target_endpoint);
    if (slot >= MICROS_VM_MAPPING_RECORD_CAPACITY) {
        *result_out = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    record = &service->state->mapping_records[slot];
    if (
        (record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
            && record->phase != MICROS_VM_MAPPING_RECORD_FROZEN)
        || record->process_generation != (target_endpoint >> MICROS_ENDPOINT_SLOT_BITS)
    ) {
        *result_out = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    if (!micros_vm_dynamic_set_sandbox(&vm_region_store, (uint16_t)slot, sandbox_flags, sandbox_promises)) {
        *result_out = MICROS_VM_CONTROL_RESULT_MALFORMED;
        return MICROS_VM_SERVICE_OK;
    }
    *result_out = MICROS_VM_CONTROL_RESULT_OK;
    return MICROS_VM_SERVICE_OK;
}

enum micros_vm_service_error micros_vm_dynamic_runtime_sync_cgroup(
    struct micros_vm_service *service,
    uint32_t sub_op,
    micros_endpoint_t target_endpoint,
    uint64_t arg1,
    uint64_t arg2,
    enum micros_vm_control_result *result_out,
    uint64_t outputs[4]
)
{
    if (result_out == NULL || outputs == NULL) {
        return MICROS_VM_SERVICE_ERROR_ARGUMENT;
    }
    if (service == NULL) {
        *result_out = MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    switch (sub_op) {
    case MICROS_VM_CGROUP_SET_LIMIT:
        if (arg1 >= MICROS_CGROUP_CAPACITY || arg2 > UINT32_MAX) {
            *result_out = MICROS_VM_CONTROL_RESULT_MALFORMED;
            return MICROS_VM_SERVICE_OK;
        }
        *result_out = micros_vm_dynamic_cgroup_set_limit(
            &vm_region_store, (uint8_t)arg1, (uint32_t)arg2
        ) ? MICROS_VM_CONTROL_RESULT_OK : MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    case MICROS_VM_CGROUP_ATTACH: {
        size_t slot;
        const struct micros_vm_mapping_record *record;

        if (
            target_endpoint == MICROS_ENDPOINT_NONE
            || target_endpoint == MICROS_ENDPOINT_ANY
            || arg1 >= MICROS_CGROUP_CAPACITY
            || arg2 != 0U
        ) {
            *result_out = MICROS_VM_CONTROL_RESULT_MALFORMED;
            return MICROS_VM_SERVICE_OK;
        }
        slot = application_slot(target_endpoint);
        if (slot >= MICROS_VM_MAPPING_RECORD_CAPACITY) {
            *result_out = MICROS_VM_CONTROL_RESULT_STATE;
            return MICROS_VM_SERVICE_OK;
        }
        record = &service->state->mapping_records[slot];
        if (
            (record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
                && record->phase != MICROS_VM_MAPPING_RECORD_FROZEN)
            || record->process_generation != (target_endpoint >> MICROS_ENDPOINT_SLOT_BITS)
        ) {
            *result_out = MICROS_VM_CONTROL_RESULT_STATE;
            return MICROS_VM_SERVICE_OK;
        }
        *result_out = micros_vm_dynamic_cgroup_attach(
            &vm_region_store, (uint16_t)slot, (uint8_t)arg1
        ) ? MICROS_VM_CONTROL_RESULT_OK : MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    }
    case MICROS_VM_CGROUP_QUERY: {
        uint32_t used = 0U, maxp = 0U, oom = 0U;

        if (arg1 >= MICROS_CGROUP_CAPACITY || arg2 != 0U) {
            *result_out = MICROS_VM_CONTROL_RESULT_MALFORMED;
            return MICROS_VM_SERVICE_OK;
        }
        if (!micros_vm_dynamic_cgroup_query(&vm_region_store, (uint8_t)arg1, &used, &maxp, &oom)) {
            *result_out = MICROS_VM_CONTROL_RESULT_STATE;
            return MICROS_VM_SERVICE_OK;
        }
        outputs[0] = used;
        outputs[1] = maxp;
        outputs[2] = oom;
        outputs[3] = 0U;
        *result_out = MICROS_VM_CONTROL_RESULT_OK;
        return MICROS_VM_SERVICE_OK;
    }
    case MICROS_VM_CGROUP_RESET:
        if (arg1 == 0U || arg1 >= MICROS_CGROUP_CAPACITY || arg2 != 0U) {
            *result_out = MICROS_VM_CONTROL_RESULT_MALFORMED;
            return MICROS_VM_SERVICE_OK;
        }
        *result_out = micros_vm_dynamic_cgroup_reset(&vm_region_store, (uint8_t)arg1)
            ? MICROS_VM_CONTROL_RESULT_OK : MICROS_VM_CONTROL_RESULT_STATE;
        return MICROS_VM_SERVICE_OK;
    default:
        *result_out = MICROS_VM_CONTROL_RESULT_MALFORMED;
        return MICROS_VM_SERVICE_OK;
    }
}

void micros_vm_dynamic_runtime_reset_rlimit(uint64_t load_token)
{
    size_t slot = micros_vm_load_token_slot(load_token);

    if (slot < MICROS_PROCESS_CAPACITY) {
        (void)micros_vm_dynamic_set_rlimit(&vm_region_store, (uint16_t)slot, UINT64_MAX, UINT64_MAX);
        (void)micros_vm_dynamic_set_sandbox(&vm_region_store, (uint16_t)slot, 0U, 0U);
        (void)micros_vm_dynamic_cgroup_attach(&vm_region_store, (uint16_t)slot, 0U);
    }
}

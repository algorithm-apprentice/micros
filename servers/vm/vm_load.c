#include "servers/vm/vm_internal.h"
#include "lib/vm/vm_load_token.h"

#include "micros/endpoint.h"
#include "micros/sv39.h"

static void vm_core_clear_input_buffers(struct micros_vm_state *state)
{
    vm_core_zero_bytes(
        state->executable_header,
        sizeof(state->executable_header)
    );
    vm_core_zero_bytes(
        state->executable_page,
        sizeof(state->executable_page)
    );
    vm_core_zero_bytes(
        state->request_bytes,
        sizeof(state->request_bytes)
    );
}

static void vm_core_clear_transaction(struct micros_vm_state *state)
{
    vm_core_zero_bytes(&state->transaction, sizeof(state->transaction));
    vm_core_clear_input_buffers(state);
}

static enum micros_vm_core_error vm_core_prepare_failure(
    struct micros_vm_state *state,
    enum micros_vm_core_error error
)
{
    vm_core_clear_input_buffers(state);
    return error;
}

static bool prepare_source_shape_is_valid(
    const struct micros_vm_state *state,
    uint64_t process_reservation_token,
    uint64_t semantic_pid,
    const uint8_t *executable_header,
    size_t executable_header_size,
    size_t executable_size,
    const uint8_t *request_bytes,
    size_t request_size,
    const struct micros_application_stack_values *stack_values
)
{
    bool header_is_staged = executable_header == state->executable_header;
    bool request_is_staged = request_bytes == state->request_bytes;

    return (
        process_reservation_token != 0
        && semantic_pid != 0
        && stack_values->pid == semantic_pid
        && vm_core_endpoint_is_canonical(stack_values->pm_endpoint)
        && vm_core_endpoint_is_canonical(stack_values->vfs_endpoint)
        && vm_core_endpoint_is_canonical(stack_values->vm_endpoint)
        && executable_header_size != 0
        && executable_size != 0
        && executable_header_size <= executable_size
        && request_size >= MICROS_SPAWN_REQUEST_SIZE_MIN
        && (!header_is_staged || executable_header_size <= sizeof(state->executable_header))
        && (!request_is_staged || request_size <= sizeof(state->request_bytes))
        && (
            header_is_staged
            || !vm_core_ranges_overlap(
                executable_header, executable_header_size, state, sizeof(*state)
            )
        )
        && (
            request_is_staged
            || !vm_core_ranges_overlap(request_bytes, request_size, state, sizeof(*state))
        )
        && !vm_core_ranges_overlap(
            executable_header, executable_header_size, request_bytes, request_size
        )
    );
}

static enum micros_vm_core_error prepare_binary_plans(
    struct micros_vm_state *state,
    const uint8_t *executable_header,
    size_t executable_header_size,
    size_t executable_size,
    const uint8_t *request_bytes,
    size_t request_size,
    struct micros_vm_elf_plan *elf_plan,
    struct micros_application_stack_plan *stack_plan
)
{
    if (executable_size > MICROS_APPLICATION_EXECUTABLE_SIZE_MAX) {
        return vm_core_prepare_failure(state, MICROS_VM_CORE_ERROR_TOO_BIG);
    }
    if (request_size > MICROS_SPAWN_REQUEST_SIZE_MAX) {
        return vm_core_prepare_failure(state, MICROS_VM_CORE_ERROR_REQUEST);
    }
    switch (micros_vm_elf_plan_header(
        executable_header, executable_header_size, executable_size, elf_plan
    )) {
    case MICROS_VM_ELF_OK:
        break;
    case MICROS_VM_ELF_ERROR_TOO_BIG:
        return vm_core_prepare_failure(state, MICROS_VM_CORE_ERROR_TOO_BIG);
    case MICROS_VM_ELF_ERROR_ARGUMENT:
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    case MICROS_VM_ELF_ERROR_EXECUTABLE:
    default:
        return vm_core_prepare_failure(state, MICROS_VM_CORE_ERROR_EXECUTABLE);
    }
    switch (micros_application_stack_plan(request_bytes, request_size, stack_plan)) {
    case MICROS_APPLICATION_STACK_OK:
        return MICROS_VM_CORE_OK;
    case MICROS_APPLICATION_STACK_ERROR_TOO_BIG:
        return vm_core_prepare_failure(state, MICROS_VM_CORE_ERROR_TOO_BIG);
    case MICROS_APPLICATION_STACK_ERROR_ARGUMENT:
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    case MICROS_APPLICATION_STACK_ERROR_MALFORMED:
    default:
        return vm_core_prepare_failure(state, MICROS_VM_CORE_ERROR_REQUEST);
    }
}

static void publish_load_input(
    uint8_t *destination,
    size_t capacity,
    const uint8_t *source,
    size_t size
)
{
    if (source == destination) {
        vm_core_zero_bytes(&destination[size], capacity - size);
    } else {
        vm_core_zero_bytes(destination, capacity);
        vm_core_copy_bytes(destination, source, size);
    }
}

static enum micros_vm_core_error vm_load_prepare_transaction(
    struct micros_vm_state *state,
    uint64_t process_reservation_token,
    uint64_t semantic_pid,
    uint64_t exec_replace_load_token,
    const uint8_t *executable_header,
    size_t executable_header_size,
    size_t executable_size,
    const uint8_t *request_bytes,
    size_t request_size,
    const struct micros_application_stack_values *stack_values
)
{
    struct micros_application_stack_plan stack_plan;
    uint64_t table_frames[MICROS_VM_PAGE_TABLE_FRAME_COUNT] = {0};
    enum micros_vm_core_error error;
    size_t page_count;

    vm_core_zero_bytes(&state->scratch_elf_plan, sizeof(state->scratch_elf_plan));
    vm_core_zero_bytes(state->scratch_data_frames, sizeof(state->scratch_data_frames));
    error = prepare_binary_plans(
        state, executable_header, executable_header_size, executable_size,
        request_bytes, request_size, &state->scratch_elf_plan, &stack_plan
    );
    if (error != MICROS_VM_CORE_OK) {
        vm_core_zero_bytes(&state->scratch_elf_plan, sizeof(state->scratch_elf_plan));
        return error;
    }
    page_count = state->scratch_elf_plan.page_count + 1;
    error = vm_core_reserve_frames(
        state, page_count, table_frames, state->scratch_data_frames
    );
    if (error == MICROS_VM_CORE_ERROR_NO_SPACE) {
        vm_core_zero_bytes(&state->scratch_elf_plan, sizeof(state->scratch_elf_plan));
        vm_core_zero_bytes(state->scratch_data_frames, sizeof(state->scratch_data_frames));
        return vm_core_prepare_failure(state, MICROS_VM_CORE_ERROR_NO_SPACE);
    }
    if (error != MICROS_VM_CORE_OK) {
        vm_core_zero_bytes(&state->scratch_elf_plan, sizeof(state->scratch_elf_plan));
        vm_core_zero_bytes(state->scratch_data_frames, sizeof(state->scratch_data_frames));
        return error;
    }
    publish_load_input(
        state->executable_header, sizeof(state->executable_header),
        executable_header, MICROS_VM_ELF_HEADER_BYTES
    );
    vm_core_zero_bytes(state->executable_page, sizeof(state->executable_page));
    publish_load_input(
        state->request_bytes, sizeof(state->request_bytes), request_bytes, request_size
    );
    vm_core_zero_bytes(&state->transaction, sizeof(state->transaction));
    state->transaction.process_reservation_token = process_reservation_token;
    state->transaction.semantic_pid = semantic_pid;
    state->transaction.exec_replace_load_token = exec_replace_load_token;
    state->transaction.stack_values = *stack_values;
    state->transaction.executable_size = (uint32_t)executable_size;
    state->transaction.request_size = (uint32_t)request_size;
    state->transaction.page_count = (uint32_t)page_count;
    vm_core_copy_bytes(
        &state->transaction.elf_plan,
        &state->scratch_elf_plan,
        sizeof(state->transaction.elf_plan)
    );
    vm_core_copy_bytes(
        &state->transaction.stack_plan,
        &stack_plan,
        sizeof(state->transaction.stack_plan)
    );
    vm_core_copy_bytes(
        state->transaction.table_frames, table_frames, sizeof(state->transaction.table_frames)
    );
    vm_core_copy_bytes(
        state->transaction.data_frames,
        state->scratch_data_frames,
        page_count * sizeof(state->transaction.data_frames[0])
    );
    vm_core_zero_bytes(&state->scratch_elf_plan, sizeof(state->scratch_elf_plan));
    vm_core_zero_bytes(state->scratch_data_frames, sizeof(state->scratch_data_frames));
    state->phase = MICROS_VM_LOADER_INPUT_COPIED;
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_load_prepare(
    struct micros_vm_state *state,
    uint64_t process_reservation_token,
    uint64_t semantic_pid,
    const uint8_t *executable_header,
    size_t executable_header_size,
    size_t executable_size,
    const uint8_t *request_bytes,
    size_t request_size,
    const struct micros_application_stack_values *stack_values
)
{
    enum micros_vm_core_error error;

    if (
        state == NULL || executable_header == NULL
        || request_bytes == NULL || stack_values == NULL
    ) {
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    }
    error = vm_core_state_is_initialized(state);
    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (state->phase != MICROS_VM_LOADER_IDLE) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    if (!prepare_source_shape_is_valid(
        state, process_reservation_token, semantic_pid,
        executable_header, executable_header_size, executable_size,
        request_bytes, request_size, stack_values
    )) {
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    }
    return vm_load_prepare_transaction(
        state, process_reservation_token, semantic_pid, 0,
        executable_header, executable_header_size, executable_size,
        request_bytes, request_size, stack_values
    );
}

enum micros_vm_core_error micros_vm_exec_load_prepare(
    struct micros_vm_state *state,
    uint64_t process_reservation_token,
    uint64_t semantic_pid,
    uint64_t old_load_token,
    const uint8_t *executable_header,
    size_t executable_header_size,
    size_t executable_size,
    const uint8_t *request_bytes,
    size_t request_size,
    const struct micros_application_stack_values *stack_values
)
{
    const struct micros_vm_mapping_record *replaced;
    enum micros_vm_core_error error;
    size_t replaced_slot;

    if (
        state == NULL || executable_header == NULL
        || request_bytes == NULL || stack_values == NULL
    ) {
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    }
    error = vm_core_state_is_initialized(state);
    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (state->phase != MICROS_VM_LOADER_IDLE || old_load_token == 0) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    if (!prepare_source_shape_is_valid(
        state, process_reservation_token, semantic_pid,
        executable_header, executable_header_size, executable_size,
        request_bytes, request_size, stack_values
    )) {
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    }
    replaced_slot = micros_vm_load_token_slot(old_load_token);
    if (replaced_slot >= MICROS_VM_MAPPING_RECORD_CAPACITY) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    if (!vm_core_record_header_is_valid(state, replaced_slot)) {
        return MICROS_VM_CORE_ERROR_INVARIANT;
    }
    replaced = &state->mapping_records[replaced_slot];
    if (
        replaced->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
        || replaced->load_token != old_load_token
        || replaced->semantic_pid != semantic_pid
    ) {
        return vm_core_prepare_failure(state, MICROS_VM_CORE_ERROR_STATE);
    }
    return vm_load_prepare_transaction(
        state, process_reservation_token, semantic_pid, old_load_token,
        executable_header, executable_header_size, executable_size,
        request_bytes, request_size, stack_values
    );
}

enum micros_vm_core_error micros_vm_fork_load_prepare(
    struct micros_vm_state *state,
    uint64_t process_reservation_token,
    uint64_t semantic_pid,
    uint64_t parent_load_token
)
{
    uint64_t table_frames[MICROS_VM_PAGE_TABLE_FRAME_COUNT] = {0};
    enum micros_vm_core_error error;
    size_t parent_slot;
    const struct micros_vm_mapping_record *parent_record;
    size_t page_count;

    error = vm_core_state_is_initialized(state);
    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_IDLE
        || process_reservation_token == 0
        || semantic_pid == 0
        || parent_load_token == 0
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    parent_slot = micros_vm_load_token_slot(parent_load_token);
    if (parent_slot >= MICROS_VM_MAPPING_RECORD_CAPACITY) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    parent_record = &state->mapping_records[parent_slot];
    if (
        parent_record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
        || parent_record->load_token != parent_load_token
        || parent_record->semantic_pid == semantic_pid
        || parent_record->entry_count <= MICROS_VM_PAGE_TABLE_FRAME_COUNT
        || state->file_pages[parent_slot] != 0
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    if (!vm_core_record_headers_are_valid(state)) {
        return MICROS_VM_CORE_ERROR_INVARIANT;
    }
    for (size_t slot = 0; slot < MICROS_VM_MAPPING_RECORD_CAPACITY; ++slot) {
        if (
            state->mapping_records[slot].phase != MICROS_VM_MAPPING_RECORD_UNUSED
            && state->mapping_records[slot].semantic_pid == semantic_pid
        ) {
            return MICROS_VM_CORE_ERROR_STATE;
        }
    }
    page_count = parent_record->entry_count - MICROS_VM_PAGE_TABLE_FRAME_COUNT;
    vm_core_zero_bytes(state->scratch_data_frames, sizeof(state->scratch_data_frames));
    error = vm_core_reserve_frames(state, page_count, table_frames, state->scratch_data_frames);
    if (error != MICROS_VM_CORE_OK) {
        vm_core_zero_bytes(state->scratch_data_frames, sizeof(state->scratch_data_frames));
        return error;
    }
    vm_core_clear_input_buffers(state);
    vm_core_zero_bytes(&state->transaction, sizeof(state->transaction));
    state->transaction.process_reservation_token = process_reservation_token;
    state->transaction.semantic_pid = semantic_pid;
    state->transaction.fork_parent_load_token = parent_load_token;
    state->transaction.page_count = (uint32_t)page_count;
    vm_core_copy_bytes(state->transaction.table_frames, table_frames, sizeof(table_frames));
    vm_core_copy_bytes(
        state->transaction.data_frames,
        state->scratch_data_frames,
        sizeof(state->transaction.data_frames)
    );
    vm_core_zero_bytes(state->scratch_data_frames, sizeof(state->scratch_data_frames));
    state->phase = MICROS_VM_LOADER_INPUT_COPIED;
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_fork_load_plan(
    const struct micros_vm_state *state,
    uint32_t parent_endpoint,
    struct micros_vm_fork_clone_plan *plan
)
{
    enum micros_vm_core_error error;
    size_t index;

    if (state == NULL || plan == NULL || parent_endpoint == MICROS_ENDPOINT_NONE
        || parent_endpoint == MICROS_ENDPOINT_ANY) {
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    }
    error = vm_core_state_is_initialized(state);
    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_LOADING
        || state->transaction.fork_parent_load_token == 0
        || state->transaction.completed_page_count != 0
        || state->transaction.scratch_page != 0
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    vm_core_zero_bytes(plan, sizeof(*plan));
    plan->version = MICROS_VM_FORK_CLONE_PLAN_VERSION;
    plan->size = MICROS_VM_FORK_CLONE_PLAN_SIZE;
    plan->parent_endpoint = parent_endpoint;
    plan->entry_count = state->transaction.page_count;
    plan->parent_load_token = state->transaction.fork_parent_load_token;
    plan->child_load_token = state->transaction.load_token;
    for (index = 0; index < MICROS_VM_PAGE_TABLE_FRAME_COUNT; ++index) {
        plan->table_frames[index] = state->transaction.table_frames[index];
    }
    for (index = 0; index < state->transaction.page_count; ++index) {
        plan->data_frames[index] = state->transaction.data_frames[index];
    }
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_fork_load_frozen(
    struct micros_vm_state *state,
    uint64_t mapping_generation
)
{
    enum micros_vm_core_error error = vm_core_state_is_initialized(state);
    struct micros_vm_mapping_record *record;
    size_t index;

    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_LOADING
        || state->transaction.fork_parent_load_token == 0
        || state->transaction.completed_page_count != 0
        || state->transaction.scratch_page != 0
        || mapping_generation == 0
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    record = &state->mapping_records[state->transaction.process.slot];
    for (index = 0; index < MICROS_VM_PAGE_TABLE_FRAME_COUNT; ++index) {
        uint64_t frame_index;
        (void)vm_core_physical_to_frame_index(
            state, state->transaction.table_frames[index], &frame_index
        );
        state->boot_info->frame_states[frame_index] = MICROS_VM_LOCAL_FRAME_PROCESS_PAGE_TABLE;
    }
    for (index = 0; index < state->transaction.page_count; ++index) {
        uint64_t frame_index;
        (void)vm_core_physical_to_frame_index(
            state, state->transaction.data_frames[index], &frame_index
        );
        state->boot_info->frame_states[frame_index] = MICROS_VM_LOCAL_FRAME_PROCESS_WIRED;
    }
    state->transaction.completed_page_count = state->transaction.page_count;
    state->transaction.mapping_generation = mapping_generation;
    record->mapping_generation = mapping_generation;
    record->phase = MICROS_VM_MAPPING_RECORD_FROZEN;
    state->phase = MICROS_VM_LOADER_FROZEN;
    return MICROS_VM_CORE_OK;
}

bool micros_vm_state_is_frozen_fork_child(
    const struct micros_vm_state *state,
    uint32_t application
)
{
    size_t slot;
    const struct micros_vm_mapping_record *mapping;

    if (state == NULL) {
        return false;
    }
    slot = application & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);
    if (slot >= MICROS_VM_MAPPING_RECORD_CAPACITY) {
        return false;
    }
    mapping = &state->mapping_records[slot];
    return state->phase == MICROS_VM_LOADER_FROZEN
        && state->transaction.fork_parent_load_token != 0
        && slot == state->transaction.process.slot
        && mapping->phase == MICROS_VM_MAPPING_RECORD_FROZEN
        && mapping->process_generation == (application >> MICROS_ENDPOINT_SLOT_BITS)
        && state->file_pages[slot] == 0;
}

static bool load_record_identity_is_available(
    const struct micros_vm_state *state,
    uint64_t load_token
)
{
    size_t slot;

    for (slot = 0; slot < MICROS_VM_MAPPING_RECORD_CAPACITY; ++slot) {
        const struct micros_vm_mapping_record *record = &state->mapping_records[slot];

        if (vm_core_record_is_zero(record)) {
            continue;
        }
        if (record->load_token == load_token) {
            return false;
        }
        if (record->semantic_pid == state->transaction.semantic_pid) {
            if (
                state->transaction.exec_replace_load_token == 0
                || record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
                || record->load_token != state->transaction.exec_replace_load_token
            ) {
                return false;
            }
        }
    }
    return true;
}

static bool selected_frame_is_available(
    const struct micros_vm_state *state,
    const struct vm_core_membership_view *membership,
    uint64_t physical_address
)
{
    uint64_t frame_index;
    bool present;

    return (
        vm_core_physical_to_frame_index(state, physical_address, &frame_index)
        && vm_core_frame_availability_is_valid(state, frame_index)
        && state->boot_info->frame_states[frame_index] == MICROS_VM_LOCAL_FRAME_LOAD_RESERVED
        && vm_core_membership_query(membership, physical_address,
            MICROS_VM_MAPPING_RECORD_CAPACITY, &present) == MICROS_VM_CORE_OK
        && !present
    );
}

static bool build_load_table_entries(
    const struct micros_vm_state *state,
    const struct vm_core_membership_view *membership,
    struct micros_vm_mapping_record *candidate
)
{
    static const uint8_t roles[MICROS_VM_PAGE_TABLE_FRAME_COUNT] = {
        MICROS_VM_MAPPING_ENTRY_ROOT_PAGE_TABLE,
        MICROS_VM_MAPPING_ENTRY_LEVEL1_PAGE_TABLE,
        MICROS_VM_MAPPING_ENTRY_IMAGE_PAGE_TABLE,
        MICROS_VM_MAPPING_ENTRY_STACK_PAGE_TABLE,
    };
    size_t index;

    for (index = 0; index < MICROS_VM_PAGE_TABLE_FRAME_COUNT; ++index) {
        uint64_t physical = state->transaction.table_frames[index];

        if (!selected_frame_is_available(state, membership, physical)) {
            return false;
        }
        candidate->entries[index].physical_address = physical;
        candidate->entries[index].role = roles[index];
    }
    return true;
}

static bool build_load_data_entries(
    const struct micros_vm_state *state,
    const struct vm_core_membership_view *membership,
    struct micros_vm_mapping_record *candidate
)
{
    const struct micros_vm_mapping_record *fork_parent = NULL;
    size_t index;

    if (state->transaction.fork_parent_load_token != 0) {
        size_t parent_slot =
            micros_vm_load_token_slot(state->transaction.fork_parent_load_token);
        if (parent_slot >= MICROS_VM_MAPPING_RECORD_CAPACITY) {
            return false;
        }
        fork_parent = &state->mapping_records[parent_slot];
    }
    for (index = 0; index < state->transaction.page_count; ++index) {
        struct micros_vm_mapping_entry *entry =
            &candidate->entries[MICROS_VM_PAGE_TABLE_FRAME_COUNT + index];
        uint64_t physical = state->transaction.data_frames[index];

        if (!selected_frame_is_available(state, membership, physical)) {
            return false;
        }
        if (fork_parent != NULL) {
            const struct micros_vm_mapping_entry *src =
                &fork_parent->entries[MICROS_VM_PAGE_TABLE_FRAME_COUNT + index];
            entry->virtual_address = src->virtual_address;
            entry->permissions = src->permissions;
        } else {
            entry->virtual_address = index < state->transaction.elf_plan.page_count
                ? state->transaction.elf_plan.pages[index].virtual_address
                : MICROS_APPLICATION_STACK_BASE;
            entry->permissions = index < state->transaction.elf_plan.page_count
                ? state->transaction.elf_plan.pages[index].permissions
                : MICROS_SV39_PERMISSION_USER
                    | MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_WRITE;
        }
        entry->physical_address = physical;
        entry->role = MICROS_VM_MAPPING_ENTRY_USER_PAGE;
    }
    return true;
}

enum micros_vm_core_error micros_vm_load_bind(
    struct micros_vm_state *state,
    struct micros_process_handle process,
    uint64_t load_token
)
{
    struct micros_vm_mapping_record *candidate;
    struct vm_core_membership_view membership;
    enum micros_vm_core_error error = vm_core_state_is_initialized(state);
    bool available;
    size_t index;

    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_INPUT_COPIED
        || !vm_core_process_is_canonical(process)
        || load_token == 0
        || micros_vm_load_token_slot(load_token) != process.slot
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    if (!vm_core_record_headers_are_valid(state)
        || (state->mapping_records[process.slot].phase == MICROS_VM_MAPPING_RECORD_UNUSED
            && !vm_core_record_is_zero(&state->mapping_records[process.slot]))) {
        return MICROS_VM_CORE_ERROR_INVARIANT;
    }
    if (!vm_core_record_is_zero(&state->mapping_records[process.slot])
        || !load_record_identity_is_available(state, load_token)) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    error = vm_core_membership_begin(state, &membership);
    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    candidate = &state->mapping_records[process.slot];
    candidate->load_token = load_token;
    candidate->semantic_pid = state->transaction.semantic_pid;
    candidate->process_generation = process.generation;
    candidate->process_slot = process.slot;
    candidate->phase = MICROS_VM_MAPPING_RECORD_LOADING;
    candidate->entry_count = (uint8_t)(
        MICROS_VM_PAGE_TABLE_FRAME_COUNT + state->transaction.page_count
    );
    available = build_load_table_entries(state, &membership, candidate)
        && build_load_data_entries(state, &membership, candidate);
    if (!vm_core_membership_end(&membership) || !available) {
        vm_core_zero_bytes(candidate, sizeof(*candidate));
        return MICROS_VM_CORE_ERROR_INVARIANT;
    }
    for (index = 0; index < MICROS_VM_PAGE_TABLE_FRAME_COUNT; ++index) {
        uint64_t frame_index;

        (void)vm_core_physical_to_frame_index(
            state, state->transaction.table_frames[index], &frame_index
        );
        state->boot_info->frame_states[frame_index] = MICROS_VM_LOCAL_FRAME_LOAD_RESERVED;
    }
    state->transaction.process.slot = process.slot;
    state->transaction.process.generation = process.generation;
    state->transaction.load_token = load_token;
    state->phase = MICROS_VM_LOADER_LOADING;
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_load_next_page(
    const struct micros_vm_state *state,
    struct micros_vm_load_page_action *action
)
{
    struct micros_vm_load_page_action candidate;
    enum micros_vm_core_error error;
    size_t page_index;

    if (action == NULL) {
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    }
    error = vm_core_state_is_initialized(state);
    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_LOADING
        || state->transaction.fork_parent_load_token != 0
        || state->transaction.scratch_page != 0
        || state->transaction.completed_page_count
            >= state->transaction.page_count
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    page_index = state->transaction.completed_page_count;
    vm_core_zero_bytes(&candidate, sizeof(candidate));
    candidate.virtual_address = page_index
            < state->transaction.elf_plan.page_count
        ? state->transaction.elf_plan.pages[page_index]
            .virtual_address
        : MICROS_APPLICATION_STACK_BASE;
    candidate.physical_address =
        state->transaction.data_frames[page_index];
    candidate.permissions = page_index
            < state->transaction.elf_plan.page_count
        ? state->transaction.elf_plan.pages[page_index].permissions
        : MICROS_SV39_PERMISSION_USER
            | MICROS_SV39_PERMISSION_READ
            | MICROS_SV39_PERMISSION_WRITE;
    candidate.page_index = (uint32_t)page_index;
    if (page_index < state->transaction.elf_plan.page_count) {
        const struct micros_vm_image_page *image_page =
            &state->transaction.elf_plan.pages[page_index];

        candidate.kind = MICROS_VM_LOAD_PAGE_IMAGE;
        candidate.file_offset = image_page->file_offset;
        candidate.file_size = image_page->file_size;
    } else {
        candidate.kind = MICROS_VM_LOAD_PAGE_STACK;
    }
    vm_core_copy_bytes(action, &candidate, sizeof(*action));
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_load_scratch_mapped(
    struct micros_vm_state *state,
    uint32_t page_index
)
{
    enum micros_vm_core_error error = vm_core_state_is_initialized(state);
    uint64_t frame_index;

    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_LOADING
        || state->transaction.fork_parent_load_token != 0
        || state->transaction.scratch_page != 0
        || page_index != state->transaction.completed_page_count
        || page_index >= state->transaction.page_count
        || !vm_core_physical_to_frame_index(
            state,
            state->transaction.data_frames[page_index],
            &frame_index
        )
        || state->boot_info->frame_states[frame_index]
            != MICROS_VM_LOCAL_FRAME_LOAD_RESERVED
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    state->boot_info->frame_states[frame_index] =
        MICROS_VM_LOCAL_FRAME_TRANSFERABLE;
    state->transaction.scratch_page = page_index + 1;
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_load_fill_scratch(
    struct micros_vm_state *state,
    uint32_t page_index,
    const uint8_t *image_bytes,
    size_t image_bytes_size,
    uint8_t *page,
    size_t page_size
)
{
    struct micros_application_stack_plan stack_plan;
    enum micros_vm_core_error error;

    if (
        state == NULL
        || page == NULL
        || page_size != MICROS_APPLICATION_STACK_PAGE_SIZE
        || image_bytes_size > page_size
        || (image_bytes_size != 0 && image_bytes == NULL)
    ) {
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    }
    error = vm_core_state_is_initialized(state);
    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        vm_core_ranges_overlap(page, page_size, state, sizeof(*state))
        || vm_core_ranges_overlap(
            page,
            page_size,
            state->boot_info,
            sizeof(*state->boot_info)
        )
        || (
            image_bytes_size != 0
            && (
                vm_core_ranges_overlap(page, page_size, image_bytes, image_bytes_size)
                || (
                    image_bytes != state->executable_page
                    && vm_core_ranges_overlap(
                        image_bytes, image_bytes_size, state, sizeof(*state)
                    )
                )
            )
        )
    ) {
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    }
    if (
        state->phase != MICROS_VM_LOADER_LOADING
        || state->transaction.fork_parent_load_token != 0
        || state->transaction.scratch_page != page_index + 1
        || state->transaction.scratch_filled != 0
        || page_index != state->transaction.completed_page_count
        || page_index >= state->transaction.page_count
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    if (page_index < state->transaction.elf_plan.page_count) {
        const struct micros_vm_image_page *image_page =
            &state->transaction.elf_plan.pages[page_index];

        if (
            image_page->file_offset
                > state->transaction.executable_size
            || image_page->file_size
                > state->transaction.executable_size
                    - image_page->file_offset
        ) {
            return MICROS_VM_CORE_ERROR_INVARIANT;
        }
        if (image_bytes_size != image_page->file_size) {
            return MICROS_VM_CORE_ERROR_ARGUMENT;
        }
        if (image_bytes_size != 0) {
            vm_core_copy_bytes(page, image_bytes, image_bytes_size);
        }
        if (image_bytes_size < page_size) {
            vm_core_zero_bytes(
                page + image_bytes_size,
                page_size - image_bytes_size
            );
        }
        if (image_bytes == state->executable_page && image_bytes_size != 0) {
            vm_core_zero_bytes(state->executable_page, image_bytes_size);
        }
    } else {
        if (image_bytes_size != 0) {
            return MICROS_VM_CORE_ERROR_ARGUMENT;
        }
        if (
            micros_application_stack_build(
                state->request_bytes,
                state->transaction.request_size,
                &state->transaction.stack_values,
                page,
                page_size,
                &stack_plan
            ) != MICROS_APPLICATION_STACK_OK
            || !vm_core_stack_plan_equal(
                &stack_plan,
                &state->transaction.stack_plan
            )
        ) {
            return MICROS_VM_CORE_ERROR_INVARIANT;
        }
    }
    state->transaction.scratch_filled = 1;
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_load_scratch_committed(
    struct micros_vm_state *state,
    uint32_t page_index
)
{
    enum micros_vm_core_error error = vm_core_state_is_initialized(state);
    uint64_t frame_index;

    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_LOADING
        || state->transaction.fork_parent_load_token != 0
        || state->transaction.scratch_page != page_index + 1
        || state->transaction.scratch_filled != 1
        || page_index != state->transaction.completed_page_count
        || !vm_core_physical_to_frame_index(
            state,
            state->transaction.data_frames[page_index],
            &frame_index
        )
        || state->boot_info->frame_states[frame_index]
            != MICROS_VM_LOCAL_FRAME_TRANSFERABLE
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    state->transaction.scratch_page = 0;
    state->transaction.scratch_filled = 0;
    ++state->transaction.completed_page_count;
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_load_freeze_plan(
    const struct micros_vm_state *state,
    struct micros_vm_freeze_plan *plan
)
{
    struct micros_vm_freeze_plan candidate;
    enum micros_vm_core_error error;

    if (plan == NULL) {
        return MICROS_VM_CORE_ERROR_ARGUMENT;
    }
    error = vm_core_state_is_initialized(state);
    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_LOADING
        || state->transaction.fork_parent_load_token != 0
        || state->transaction.scratch_page != 0
        || state->transaction.scratch_filled != 0
        || state->transaction.completed_page_count
            != state->transaction.page_count
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    vm_core_zero_bytes(&candidate, sizeof(candidate));
    candidate.load_token = state->transaction.load_token;
    vm_core_copy_bytes(
        candidate.table_frames,
        state->transaction.table_frames,
        sizeof(candidate.table_frames)
    );
    candidate.entry = state->transaction.elf_plan.entry;
    candidate.stack_pointer =
        state->transaction.stack_plan.stack_pointer;
    candidate.image_page_count =
        state->transaction.elf_plan.page_count;
    candidate.data_page_count = state->transaction.page_count;
    candidate.page_plan_digest = vm_core_load_page_digest(state);
    vm_core_copy_bytes(plan, &candidate, sizeof(*plan));
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_load_frozen(
    struct micros_vm_state *state,
    uint64_t mapping_generation
)
{
    enum micros_vm_core_error error = vm_core_state_is_initialized(state);
    struct micros_vm_mapping_record *record;
    size_t index;

    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_LOADING
        || state->transaction.fork_parent_load_token != 0
        || mapping_generation == 0
        || state->transaction.scratch_page != 0
        || state->transaction.completed_page_count
            != state->transaction.page_count
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    record =
        &state->mapping_records[state->transaction.process.slot];
    for (
        index = 0;
        index < MICROS_VM_PAGE_TABLE_FRAME_COUNT;
        ++index
    ) {
        uint64_t frame_index;

        if (
            !vm_core_physical_to_frame_index(
                state,
                state->transaction.table_frames[index],
                &frame_index
            )
            || state->boot_info->frame_states[frame_index]
                != MICROS_VM_LOCAL_FRAME_LOAD_RESERVED
        ) {
            return MICROS_VM_CORE_ERROR_INVARIANT;
        }
    }
    for (index = 0; index < state->transaction.page_count; ++index) {
        uint64_t frame_index;

        if (
            !vm_core_physical_to_frame_index(
                state,
                state->transaction.data_frames[index],
                &frame_index
            )
            || state->boot_info->frame_states[frame_index]
                != MICROS_VM_LOCAL_FRAME_TRANSFERABLE
        ) {
            return MICROS_VM_CORE_ERROR_INVARIANT;
        }
    }
    for (
        index = 0;
        index < MICROS_VM_PAGE_TABLE_FRAME_COUNT;
        ++index
    ) {
        uint64_t frame_index;

        (void)vm_core_physical_to_frame_index(
            state,
            state->transaction.table_frames[index],
            &frame_index
        );
        state->boot_info->frame_states[frame_index] =
            MICROS_VM_LOCAL_FRAME_PROCESS_PAGE_TABLE;
    }
    for (index = 0; index < state->transaction.page_count; ++index) {
        uint64_t frame_index;

        (void)vm_core_physical_to_frame_index(
            state,
            state->transaction.data_frames[index],
            &frame_index
        );
        state->boot_info->frame_states[frame_index] =
            MICROS_VM_LOCAL_FRAME_PROCESS_WIRED;
    }
    state->transaction.mapping_generation = mapping_generation;
    record->mapping_generation = mapping_generation;
    record->phase = MICROS_VM_MAPPING_RECORD_FROZEN;
    state->phase = MICROS_VM_LOADER_FROZEN;
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_load_aborted(
    struct micros_vm_state *state,
    uint64_t load_token,
    uint64_t mapping_generation
)
{
    enum micros_vm_core_error error = vm_core_state_is_initialized(state);
    size_t index;

    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (state->phase == MICROS_VM_LOADER_INPUT_COPIED) {
        if (load_token != 0 || mapping_generation != 0) {
            return MICROS_VM_CORE_ERROR_STATE;
        }
        for (index = 0; index < MICROS_VM_PAGE_TABLE_FRAME_COUNT + state->transaction.page_count; ++index) {
            uint64_t frame_index;
            uint64_t physical = index < MICROS_VM_PAGE_TABLE_FRAME_COUNT
                ? state->transaction.table_frames[index]
                : state->transaction.data_frames[index - MICROS_VM_PAGE_TABLE_FRAME_COUNT];

            (void)vm_core_physical_to_frame_index(state, physical, &frame_index);
            vm_core_release_frame_prevalidated(state, frame_index);
        }
        vm_core_clear_transaction(state);
        state->phase = MICROS_VM_LOADER_IDLE;
        return MICROS_VM_CORE_OK;
    }
    if (
        (
            state->phase != MICROS_VM_LOADER_LOADING
            && state->phase != MICROS_VM_LOADER_FROZEN
        )
        || load_token != state->transaction.load_token
        || mapping_generation
            != state->transaction.mapping_generation
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    for (
        index = 0;
        index < MICROS_VM_PAGE_TABLE_FRAME_COUNT;
        ++index
    ) {
        uint64_t frame_index;

        (void)vm_core_physical_to_frame_index(
            state, state->transaction.table_frames[index], &frame_index
        );
        vm_core_release_frame_prevalidated(state, frame_index);
    }
    for (index = 0; index < state->transaction.page_count; ++index) {
        uint64_t frame_index;

        (void)vm_core_physical_to_frame_index(
            state, state->transaction.data_frames[index], &frame_index
        );
        vm_core_release_frame_prevalidated(state, frame_index);
    }
    vm_core_zero_bytes(
        &state->mapping_records[state->transaction.process.slot],
        sizeof(state->mapping_records[0])
    );
    vm_core_clear_transaction(state);
    state->phase = MICROS_VM_LOADER_IDLE;
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_load_committed(
    struct micros_vm_state *state,
    uint64_t load_token,
    uint64_t mapping_generation,
    uint64_t semantic_pid
)
{
    enum micros_vm_core_error error = vm_core_state_is_initialized(state);
    struct micros_vm_mapping_record *record;

    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_FROZEN
        || state->transaction.exec_replace_load_token != 0
        || load_token != state->transaction.load_token
        || mapping_generation
            != state->transaction.mapping_generation
        || semantic_pid != state->transaction.semantic_pid
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    record =
        &state->mapping_records[state->transaction.process.slot];
    record->phase = MICROS_VM_MAPPING_RECORD_ACTIVE;
    vm_core_clear_transaction(state);
    state->phase = MICROS_VM_LOADER_IDLE;
    return MICROS_VM_CORE_OK;
}

enum micros_vm_core_error micros_vm_exec_committed(
    struct micros_vm_state *state,
    uint64_t old_load_token,
    uint64_t staging_load_token,
    uint64_t staging_mapping_generation,
    uint64_t semantic_pid,
    uint64_t final_load_token
)
{
    enum micros_vm_core_error error = vm_core_state_is_initialized(state);
    struct micros_vm_mapping_record *caller_record;
    struct micros_vm_mapping_record *staging_record;
    size_t caller_slot;
    size_t staging_slot;
    uint32_t caller_generation;
    size_t entry_index;

    if (error != MICROS_VM_CORE_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_LOADER_FROZEN
        || old_load_token == 0
        || final_load_token == 0
        || state->transaction.exec_replace_load_token != old_load_token
        || state->transaction.load_token != staging_load_token
        || state->transaction.mapping_generation != staging_mapping_generation
        || state->transaction.semantic_pid != semantic_pid
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    caller_slot = micros_vm_load_token_slot(old_load_token);
    staging_slot = state->transaction.process.slot;
    if (
        caller_slot >= MICROS_VM_MAPPING_RECORD_CAPACITY
        || caller_slot == staging_slot
        || micros_vm_load_token_slot(final_load_token) != caller_slot
        || state->file_pages[caller_slot] != 0
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    if (
        !vm_core_record_header_is_valid(state, caller_slot)
        || !vm_core_selected_record_is_valid(state, caller_slot)
        || !vm_core_record_header_is_valid(state, staging_slot)
        || !vm_core_selected_record_is_valid(state, staging_slot)
    ) {
        return MICROS_VM_CORE_ERROR_INVARIANT;
    }
    caller_record = &state->mapping_records[caller_slot];
    staging_record = &state->mapping_records[staging_slot];
    if (
        caller_record->phase != MICROS_VM_MAPPING_RECORD_ACTIVE
        || caller_record->load_token != old_load_token
        || caller_record->semantic_pid != semantic_pid
        || staging_record->phase != MICROS_VM_MAPPING_RECORD_FROZEN
        || staging_record->load_token != staging_load_token
        || staging_record->mapping_generation != staging_mapping_generation
        || staging_record->semantic_pid != semantic_pid
    ) {
        return MICROS_VM_CORE_ERROR_STATE;
    }
    for (entry_index = 0; entry_index < caller_record->entry_count; ++entry_index) {
        uint64_t frame_index;

        (void)vm_core_physical_to_frame_index(
            state, caller_record->entries[entry_index].physical_address, &frame_index
        );
        vm_core_release_frame_prevalidated(state, frame_index);
    }
    caller_generation = caller_record->process_generation;
    vm_core_copy_bytes(caller_record, staging_record, sizeof(*caller_record));
    caller_record->load_token = final_load_token;
    caller_record->process_slot = (uint16_t)caller_slot;
    caller_record->process_generation = caller_generation;
    caller_record->phase = MICROS_VM_MAPPING_RECORD_ACTIVE;
    vm_core_zero_bytes(staging_record, sizeof(*staging_record));
    vm_core_clear_transaction(state);
    state->phase = MICROS_VM_LOADER_IDLE;
    return MICROS_VM_CORE_OK;
}

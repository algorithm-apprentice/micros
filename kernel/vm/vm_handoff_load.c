#include "kernel/vm/vm_handoff_internal.h"
#include "lib/vm/vm_load_token.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/platform_info.h"

/* ---- Boot handoff preparation & TTY mapping matching ---- */

bool micros_vm_tty_mapping_matches(
    const struct micros_vm_tty_mapping_request *request,
    micros_endpoint_t tty_endpoint
)
{
    return (
        request != NULL
        && micros_vm_handoff_pointer_is_aligned(
            request,
            _Alignof(struct micros_vm_tty_mapping_request)
        )
        && tty_endpoint != MICROS_ENDPOINT_NONE
        && tty_endpoint != MICROS_ENDPOINT_ANY
        && request->command == MICROS_VM_HANDOFF_MAP_TTY_UART
        && request->version == MICROS_TTY_MAPPING_VERSION
        && request->service_id == MICROS_TTY_SERVICE_ID
        && request->endpoint == tty_endpoint
        && request->virtual_base == MICROS_TTY_UART_VIRTUAL_BASE
        && request->physical_base == micros_platform_uart_physical_base()
        && request->irq_source == micros_platform_uart_irq_source()
        && request->mapped_length == micros_platform_uart_mapped_length()
    );
}

enum micros_vm_handoff_error micros_vm_handoff_state_prepare(
    struct micros_vm_handoff_state *state,
    uint32_t service_id,
    uint32_t endpoint,
    uint32_t image_id,
    uint32_t profile_id,
    struct micros_process_handle process,
    struct micros_thread_handle thread,
    uint64_t root_physical_address,
    uint64_t boot_info_address,
    uint32_t boot_info_size,
    const struct micros_vm_boot_summary *summary
)
{
    if (
        state == NULL
        || summary == NULL
        || !micros_vm_handoff_pointer_is_aligned(
            state, _Alignof(struct micros_vm_handoff_state)
        )
        || !micros_vm_handoff_pointer_is_aligned(
            summary, _Alignof(struct micros_vm_boot_summary)
        )
    ) {
        return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
    }
    if (!micros_vm_handoff_bytes_are_zero(state, sizeof(*state))) {
        return MICROS_VM_HANDOFF_ERROR_STORAGE;
    }
    if (
        service_id == 0U
        || service_id > 63U
        || !micros_vm_handoff_endpoint_matches_process(endpoint, process)
        || image_id == 0U
        || profile_id == 0U
        || profile_id >= MICROS_PRIVILEGE_PROFILE_CAPACITY
        || !micros_vm_handoff_thread_is_valid(thread)
        || root_physical_address == 0U
        || root_physical_address % MICROS_FRAME_SIZE != 0U
        || boot_info_address == 0U
        || boot_info_address % MICROS_VM_BOOT_INFO_ALIGNMENT != 0U
        || boot_info_size != MICROS_VM_BOOT_INFO_SIZE
        || !micros_vm_handoff_summary_is_valid(summary)
    ) {
        return MICROS_VM_HANDOFF_ERROR_IDENTITY;
    }
    state->initialization_magic = MICROS_VM_HANDOFF_MAGIC;
    state->phase = MICROS_VM_HANDOFF_PHASE_PREPARED;
    state->service_id = service_id;
    state->endpoint = endpoint;
    state->image_id = image_id;
    state->profile_id = profile_id;
    state->process = process;
    state->thread = thread;
    state->root_physical_address = root_physical_address;
    state->boot_info_address = boot_info_address;
    state->boot_info_size = boot_info_size;
    micros_vm_handoff_copy_bytes(&state->summary, summary, sizeof(state->summary));
    return MICROS_VM_HANDOFF_OK;
}

bool micros_vm_handoff_summary_matches(
    const struct micros_vm_handoff_state *state,
    const struct micros_vm_handoff_request *request
)
{
    return (
        state != NULL
        && request != NULL
        && micros_vm_handoff_pointer_is_aligned(
            state, _Alignof(struct micros_vm_handoff_state)
        )
        && micros_vm_handoff_pointer_is_aligned(
            request, _Alignof(struct micros_vm_handoff_request)
        )
        && micros_vm_handoff_state_validate(state) == MICROS_VM_HANDOFF_OK
        && request->command == MICROS_VM_HANDOFF_READY
        && request->version == state->summary.version
        && request->managed_range_count == state->summary.managed_range_count
        && request->address_space_count == state->summary.address_space_count
        && request->managed_frame_count == state->summary.managed_frame_count
        && request->free_frame_count == state->summary.free_frame_count
        && request->mapping_count == state->summary.mapping_count
        && request->digest == state->summary.digest
    );
}

void micros_vm_handoff_commit_prevalidated(
    struct micros_vm_handoff_state *state
)
{
    state->phase = MICROS_VM_HANDOFF_PHASE_HANDED_OFF;
}

enum micros_vm_self_fault_action micros_vm_self_fault_classify(
    enum micros_bootstrap_phase bootstrap_phase,
    enum micros_bootstrap_service_state service_state
)
{
    if (bootstrap_phase == MICROS_BOOTSTRAP_PHASE_RUNNING) {
        if (service_state == MICROS_BOOTSTRAP_SERVICE_STARTING) {
            return MICROS_VM_SELF_FAULT_RUNNING_STARTING;
        }
        if (service_state == MICROS_BOOTSTRAP_SERVICE_READY) {
            return MICROS_VM_SELF_FAULT_RUNNING_READY;
        }
        return MICROS_VM_SELF_FAULT_INVALID;
    }
    return bootstrap_phase == MICROS_BOOTSTRAP_PHASE_SEALED
        ? MICROS_VM_SELF_FAULT_SEALED
        : MICROS_VM_SELF_FAULT_INVALID;
}

/* ---- Load begin ---- */

uint64_t micros_vm_handoff_next_load_token(uint64_t previous, uint16_t slot)
{
    uint64_t token = (previous & ~(uint64_t)(MICROS_VM_LOAD_TOKEN_SLOT_COUNT - 1U)) | slot;

    if (token <= previous) {
        if (token > UINT64_MAX - MICROS_VM_LOAD_TOKEN_SLOT_COUNT) {
            return 0U;
        }
        token += MICROS_VM_LOAD_TOKEN_SLOT_COUNT;
    }
    return token;
}

enum micros_vm_handoff_error micros_vm_load_begin_preflight(
    const struct micros_vm_handoff_state *state,
    uint64_t process_reservation_token,
    struct micros_process_handle process,
    bool process_is_empty,
    struct micros_vm_load_begin_plan *plan
)
{
    struct micros_vm_load_begin_plan candidate;
    enum micros_vm_handoff_error error;
    uint64_t load_token;

    if (
        plan == NULL
        || !micros_vm_handoff_pointer_is_aligned(
            plan, _Alignof(struct micros_vm_load_begin_plan)
        )
    ) {
        return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
    }
    error = micros_vm_handoff_validate_selected(state);
    if (error != MICROS_VM_HANDOFF_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || state->load.phase != MICROS_VM_LOAD_PHASE_IDLE
        || process_reservation_token == 0U
        || !micros_vm_handoff_process_is_valid(process)
        || micros_vm_handoff_process_handles_equal(process, state->process)
        || !process_is_empty
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    if (!micros_vm_handoff_selected_record_is_valid(state, process.slot)) {
        return MICROS_VM_HANDOFF_ERROR_INVARIANT;
    }
    if (!micros_vm_handoff_mapping_record_is_zero(&state->mappings[process.slot])) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    load_token = micros_vm_handoff_next_load_token(state->last_load_token, process.slot);
    if (load_token == 0U) {
        return MICROS_VM_HANDOFF_ERROR_CAPACITY;
    }

    micros_vm_handoff_clear_bytes(&candidate, sizeof(candidate));
    candidate.process_reservation_token = process_reservation_token;
    candidate.load_token = load_token;
    candidate.process = process;
    candidate.result.version = MICROS_VM_LOAD_BEGIN_RESULT_VERSION;
    candidate.result.size = MICROS_VM_LOAD_BEGIN_RESULT_SIZE;
    candidate.result.load_token = load_token;
    candidate.result.process_slot = process.slot;
    candidate.result.process_generation = process.generation;
    micros_vm_handoff_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_VM_HANDOFF_OK;
}

void micros_vm_load_begin_commit_prevalidated(
    struct micros_vm_handoff_state *state,
    const struct micros_vm_load_begin_plan *plan
)
{
    struct micros_vm_kernel_mapping_record *record = &state->mappings[plan->process.slot];

    state->last_load_token = plan->load_token;
    state->load.phase = MICROS_VM_LOAD_PHASE_LOADING;
    state->load.scratch_phase = MICROS_VM_SCRATCH_CLEAR;
    state->load.process_reservation_token = plan->process_reservation_token;
    state->load.load_token = plan->load_token;
    state->load.process = plan->process;

    record->load_token = plan->load_token;
    record->process = plan->process;
    record->phase = MICROS_VM_KERNEL_MAPPING_LOADING;
}

/* ---- Scratch mapping & commit ---- */

enum micros_vm_handoff_error micros_vm_scratch_map_preflight(
    const struct micros_vm_handoff_state *state,
    const struct micros_frame_ownership *ownership,
    const struct micros_vm_scratch_map_request *request,
    struct micros_vm_scratch_plan *plan
)
{
    struct micros_vm_scratch_plan candidate;
    struct micros_vm_kernel_mapping_entry entry;
    const struct micros_vm_kernel_mapping_record *record;
    enum micros_vm_handoff_error error;
    bool present;

    if (
        request == NULL
        || plan == NULL
        || !micros_vm_handoff_pointer_is_aligned(
            request, _Alignof(struct micros_vm_scratch_map_request)
        )
        || !micros_vm_handoff_pointer_is_aligned(
            plan, _Alignof(struct micros_vm_scratch_plan)
        )
    ) {
        return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
    }
    error = micros_vm_handoff_validate_selected(state);
    if (error != MICROS_VM_HANDOFF_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || state->load.phase != MICROS_VM_LOAD_PHASE_LOADING
        || state->load.scratch_phase != MICROS_VM_SCRATCH_CLEAR
        || request->load_token != state->load.load_token
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }

    micros_vm_handoff_clear_bytes(&entry, sizeof(entry));
    entry.virtual_address = request->virtual_address;
    entry.physical_address = request->physical_address;
    entry.permissions = request->permissions;
    record = &state->mappings[state->load.process.slot];
    if (!micros_vm_handoff_mapping_entry_is_valid(&entry)) {
        return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
    }
    if (!micros_vm_handoff_loading_record_can_append(record, &entry)) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    if (
        micros_frame_ownership_validate_metadata(ownership) != MICROS_FRAME_OWNERSHIP_OK
        || ownership->phase != MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF
    ) {
        return MICROS_VM_HANDOFF_ERROR_INVARIANT;
    }
    error = micros_vm_handoff_frame_membership_prevalidated(
        state, ownership, entry.physical_address, &present
    );
    if (error != MICROS_VM_HANDOFF_OK) {
        return error;
    }
    if (present) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }

    micros_vm_handoff_clear_bytes(&candidate, sizeof(candidate));
    candidate.entry = entry;
    micros_vm_handoff_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_VM_HANDOFF_OK;
}

void micros_vm_scratch_map_commit_prevalidated(
    struct micros_vm_handoff_state *state,
    const struct micros_vm_scratch_plan *plan
)
{
    micros_vm_scratch_map_bind_prevalidated(state, plan);
    micros_vm_scratch_map_finish_prevalidated(state);
}

void micros_vm_scratch_map_bind_prevalidated(
    struct micros_vm_handoff_state *state,
    const struct micros_vm_scratch_plan *plan
)
{
    state->load.scratch = plan->entry;
}

void micros_vm_scratch_map_finish_prevalidated(
    struct micros_vm_handoff_state *state
)
{
    state->load.scratch_phase = MICROS_VM_SCRATCH_MAPPED;
}

enum micros_vm_handoff_error micros_vm_scratch_commit_preflight(
    const struct micros_vm_handoff_state *state,
    const struct micros_vm_scratch_commit_request *request,
    struct micros_vm_scratch_plan *plan
)
{
    struct micros_vm_scratch_plan candidate;
    enum micros_vm_handoff_error error;

    if (
        request == NULL
        || plan == NULL
        || !micros_vm_handoff_pointer_is_aligned(
            request, _Alignof(struct micros_vm_scratch_commit_request)
        )
        || !micros_vm_handoff_pointer_is_aligned(
            plan, _Alignof(struct micros_vm_scratch_plan)
        )
    ) {
        return MICROS_VM_HANDOFF_ERROR_ARGUMENT;
    }
    error = micros_vm_handoff_validate_selected(state);
    if (error != MICROS_VM_HANDOFF_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || state->load.phase != MICROS_VM_LOAD_PHASE_LOADING
        || state->load.scratch_phase != MICROS_VM_SCRATCH_MAPPED
        || request->load_token != state->load.load_token
        || request->virtual_address != state->load.scratch.virtual_address
        || request->physical_address != state->load.scratch.physical_address
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    micros_vm_handoff_clear_bytes(&candidate, sizeof(candidate));
    candidate.entry = state->load.scratch;
    micros_vm_handoff_copy_bytes(plan, &candidate, sizeof(candidate));
    return MICROS_VM_HANDOFF_OK;
}

void micros_vm_scratch_commit_commit_prevalidated(
    struct micros_vm_handoff_state *state,
    const struct micros_vm_scratch_plan *plan
)
{
    struct micros_vm_kernel_mapping_record *record = &state->mappings[state->load.process.slot];

    record->entries[record->entry_count] = plan->entry;
    ++record->entry_count;
    micros_vm_handoff_clear_bytes(&state->load.scratch, sizeof(state->load.scratch));
    state->load.scratch_phase = MICROS_VM_SCRATCH_CLEAR;
}

/* ---- Load commit & phase transitions ---- */

static enum micros_vm_handoff_error load_record_transition(
    struct micros_vm_handoff_state *state,
    struct micros_process_handle process,
    uint64_t process_reservation_token,
    uint64_t load_token,
    uint64_t mapping_generation,
    enum micros_vm_kernel_mapping_phase expected_phase,
    enum micros_vm_kernel_mapping_phase next_phase
)
{
    struct micros_vm_kernel_mapping_record *record;
    enum micros_vm_handoff_error error = micros_vm_handoff_validate_selected(state);

    if (error != MICROS_VM_HANDOFF_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || state->load.phase != MICROS_VM_LOAD_PHASE_FROZEN
        || !micros_vm_handoff_process_handles_equal(process, state->load.process)
        || process_reservation_token != state->load.process_reservation_token
        || load_token != state->load.load_token
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    record = &state->mappings[process.slot];
    if (record->phase != expected_phase || record->mapping_generation != mapping_generation) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    record->phase = next_phase;
    return MICROS_VM_HANDOFF_OK;
}

enum micros_vm_handoff_error micros_vm_load_mark_prepared(
    struct micros_vm_handoff_state *state,
    struct micros_process_handle process,
    uint64_t process_reservation_token,
    uint64_t load_token,
    uint64_t mapping_generation
)
{
    return load_record_transition(
        state, process, process_reservation_token, load_token, mapping_generation,
        MICROS_VM_KERNEL_MAPPING_FROZEN, MICROS_VM_KERNEL_MAPPING_PREPARED
    );
}

enum micros_vm_handoff_error micros_vm_load_mark_unprepared(
    struct micros_vm_handoff_state *state,
    struct micros_process_handle process,
    uint64_t process_reservation_token,
    uint64_t load_token,
    uint64_t mapping_generation
)
{
    return load_record_transition(
        state, process, process_reservation_token, load_token, mapping_generation,
        MICROS_VM_KERNEL_MAPPING_PREPARED, MICROS_VM_KERNEL_MAPPING_FROZEN
    );
}

enum micros_vm_handoff_error micros_vm_load_mark_activated(
    struct micros_vm_handoff_state *state,
    struct micros_process_handle process,
    uint64_t process_reservation_token,
    uint64_t load_token,
    uint64_t mapping_generation
)
{
    return load_record_transition(
        state, process, process_reservation_token, load_token, mapping_generation,
        MICROS_VM_KERNEL_MAPPING_PREPARED, MICROS_VM_KERNEL_MAPPING_ACTIVATED_PENDING_COMMIT
    );
}

enum micros_vm_handoff_error micros_vm_load_commit_preflight(
    const struct micros_vm_handoff_state *state,
    uint64_t load_token,
    uint64_t mapping_generation
)
{
    const struct micros_vm_kernel_mapping_record *record;
    enum micros_vm_handoff_error error = micros_vm_handoff_validate_selected(state);

    if (error != MICROS_VM_HANDOFF_OK) {
        return error;
    }
    if (
        state->phase != MICROS_VM_HANDOFF_PHASE_HANDED_OFF
        || state->load.phase != MICROS_VM_LOAD_PHASE_FROZEN
        || load_token != state->load.load_token
    ) {
        return MICROS_VM_HANDOFF_ERROR_STATE;
    }
    record = &state->mappings[state->load.process.slot];
    return (
        record->phase == MICROS_VM_KERNEL_MAPPING_ACTIVATED_PENDING_COMMIT
        && record->mapping_generation == mapping_generation
    )
        ? MICROS_VM_HANDOFF_OK
        : MICROS_VM_HANDOFF_ERROR_STATE;
}

void micros_vm_load_commit_commit_prevalidated(
    struct micros_vm_handoff_state *state
)
{
    __atomic_store_n(
        &state->mappings[state->load.process.slot].phase,
        MICROS_VM_KERNEL_MAPPING_ACTIVE,
        __ATOMIC_RELEASE
    );
    micros_vm_handoff_clear_bytes(&state->load, sizeof(state->load));
}

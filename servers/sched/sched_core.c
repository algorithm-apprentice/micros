#include "servers/sched/sched_core.h"

#include "micros/syscall_abi.h"

static void sched_clear_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t index;

    for (index = 0; index < size; ++index) {
        bytes[index] = 0;
    }
}

static bool sched_bytes_are_zero(const uint8_t *bytes, size_t size)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
    }
    return true;
}

static uint32_t read_u32_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *bytes)
{
    return (uint64_t)read_u32_le(bytes)
        | ((uint64_t)read_u32_le(bytes + 4) << 32);
}

static void write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void write_u64_le(uint8_t *bytes, uint64_t value)
{
    write_u32_le(bytes, (uint32_t)value);
    write_u32_le(bytes + 4, (uint32_t)(value >> 32));
}

static bool unpack_canonical_endpoint(
    micros_endpoint_t endpoint,
    uint16_t *slot_out
)
{
    const uint32_t slot_mask =
        (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;
    uint32_t slot;
    uint32_t generation;

    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
    ) {
        return false;
    }
    slot = endpoint & slot_mask;
    generation = endpoint >> MICROS_ENDPOINT_SLOT_BITS;
    if (
        slot >= MICROS_PROCESS_CAPACITY
        || generation == 0
        || generation > MICROS_ENDPOINT_GENERATION_MAX
    ) {
        return false;
    }
    if (slot_out != NULL) {
        *slot_out = (uint16_t)slot;
    }
    return true;
}

static enum micros_sched_result map_kernel_result(int64_t result)
{
    switch (result) {
    case MICROS_SYSCALL_ABI_OK:
        return MICROS_SCHED_RESULT_OK;
    case MICROS_SYSCALL_ABI_DEAD_ENDPOINT:
    case MICROS_SYSCALL_ABI_ENDPOINT_CLOSING:
        return MICROS_SCHED_RESULT_DEAD;
    case MICROS_SYSCALL_ABI_UNAUTHORIZED:
        return MICROS_SCHED_RESULT_ACCESS;
    case MICROS_SYSCALL_ABI_ARGUMENT:
        return MICROS_SCHED_RESULT_MALFORMED;
    default:
        return MICROS_SCHED_RESULT_STATE;
    }
}

static void remove_slot(struct micros_sched_state *state, uint16_t slot_index)
{
    struct micros_sched_slot *slot = &state->slots[slot_index];
    uint16_t pos;
    uint16_t last_slot;

    if (!slot->active) {
        return;
    }
    pos = slot->active_pos;
    if (state->active_count > 0 && pos < state->active_count) {
        uint16_t last_pos = (uint16_t)(state->active_count - 1);

        if (pos != last_pos) {
            last_slot = state->active_slots[last_pos];
            state->active_slots[pos] = last_slot;
            state->slots[last_slot].active_pos = pos;
        }
        state->active_slots[last_pos] = 0;
        --state->active_count;
    }
    sched_clear_bytes(slot, sizeof(*slot));
}

static void insert_slot(
    struct micros_sched_state *state,
    uint16_t slot_index,
    micros_endpoint_t endpoint,
    uint8_t max_priority,
    uint8_t current_priority,
    uint64_t quantum_ticks
)
{
    struct micros_sched_slot *slot = &state->slots[slot_index];

    if (slot->active) {
        remove_slot(state, slot_index);
    }
    slot->active = true;
    slot->max_priority = max_priority;
    slot->current_priority = current_priority;
    slot->endpoint = endpoint;
    slot->active_pos = state->active_count;
    slot->quantum_ticks = quantum_ticks;
    slot->no_quantum_count = 0;
    slot->balance_boost_count = 0;
    state->active_slots[state->active_count] = slot_index;
    ++state->active_count;
}

static void format_reply(
    struct micros_ipc_message *response,
    uint32_t request_type,
    enum micros_sched_result result,
    const struct micros_sched_slot *slot
)
{
    sched_clear_bytes(response, sizeof(*response));
    response->type = MICROS_SCHED_MESSAGE_RESULT;
    write_u32_le(&response->payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    write_u32_le(&response->payload[4], request_type);
    write_u32_le(&response->payload[8], (uint32_t)(int32_t)result);
    if (slot != NULL) {
        response->payload[12] = slot->max_priority;
        response->payload[13] = slot->current_priority;
        write_u64_le(&response->payload[16], slot->quantum_ticks);
        write_u64_le(&response->payload[24], slot->no_quantum_count);
        write_u64_le(&response->payload[32], slot->balance_boost_count);
    }
}

bool micros_sched_state_initialize(
    struct micros_sched_state *state,
    micros_endpoint_t self_endpoint,
    micros_endpoint_t controller_endpoint
)
{
    if (
        state == NULL
        || !unpack_canonical_endpoint(self_endpoint, NULL)
        || !unpack_canonical_endpoint(controller_endpoint, NULL)
        || self_endpoint == controller_endpoint
    ) {
        return false;
    }
    sched_clear_bytes(state, sizeof(*state));
    state->initialized = true;
    state->self_endpoint = self_endpoint;
    state->controller_endpoint = controller_endpoint;
    return true;
}

static void handle_start(
    struct micros_sched_state *state,
    const struct micros_sched_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    micros_endpoint_t target;
    uint16_t slot_index;
    uint8_t max_priority;
    uint8_t initial_priority;
    uint64_t quantum_ticks;
    int64_t kernel_result;

    if (request->source != state->controller_endpoint) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_START,
            MICROS_SCHED_RESULT_ACCESS,
            NULL
        );
        return;
    }
    if (
        read_u32_le(&request->payload[4]) != 0
        || request->payload[14] != 0
        || request->payload[15] != 0
        || !sched_bytes_are_zero(&request->payload[24], 24)
    ) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_START,
            MICROS_SCHED_RESULT_MALFORMED,
            NULL
        );
        return;
    }
    target = (micros_endpoint_t)read_u32_le(&request->payload[8]);
    max_priority = request->payload[12];
    initial_priority = request->payload[13];
    quantum_ticks = read_u64_le(&request->payload[16]);
    if (
        !unpack_canonical_endpoint(target, &slot_index)
        || target == state->self_endpoint
        || max_priority < MICROS_SCHED_USER_PRIORITY_MIN
        || max_priority > MICROS_SCHED_USER_PRIORITY_MAX
        || initial_priority < max_priority
        || initial_priority > MICROS_SCHED_USER_PRIORITY_MAX
        || quantum_ticks < MICROS_SCHED_QUANTUM_TICKS_MIN
        || quantum_ticks > MICROS_SCHED_QUANTUM_TICKS_MAX
    ) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_START,
            MICROS_SCHED_RESULT_MALFORMED,
            NULL
        );
        return;
    }
    if (
        state->slots[slot_index].active
        && state->slots[slot_index].endpoint == target
    ) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_START,
            MICROS_SCHED_RESULT_EXISTS,
            &state->slots[slot_index]
        );
        return;
    }

    kernel_result = backend->set_policy(
        backend->context,
        target,
        initial_priority,
        quantum_ticks,
        MICROS_SCHED_CONTROL_FLAG_MANAGE
    );
    if (kernel_result != MICROS_SYSCALL_ABI_OK) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_START,
            map_kernel_result(kernel_result),
            NULL
        );
        return;
    }

    insert_slot(
        state,
        slot_index,
        target,
        max_priority,
        initial_priority,
        quantum_ticks
    );
    format_reply(
        response,
        MICROS_SCHED_MESSAGE_START,
        MICROS_SCHED_RESULT_OK,
        &state->slots[slot_index]
    );
}

static void handle_stop(
    struct micros_sched_state *state,
    const struct micros_sched_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    micros_endpoint_t target;
    uint16_t slot_index;
    struct micros_sched_slot snapshot;
    int64_t kernel_result;

    if (request->source != state->controller_endpoint) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_STOP,
            MICROS_SCHED_RESULT_ACCESS,
            NULL
        );
        return;
    }
    if (
        read_u32_le(&request->payload[4]) != 0
        || !sched_bytes_are_zero(&request->payload[12], 36)
    ) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_STOP,
            MICROS_SCHED_RESULT_MALFORMED,
            NULL
        );
        return;
    }
    target = (micros_endpoint_t)read_u32_le(&request->payload[8]);
    if (!unpack_canonical_endpoint(target, &slot_index)) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_STOP,
            MICROS_SCHED_RESULT_MALFORMED,
            NULL
        );
        return;
    }
    if (
        !state->slots[slot_index].active
        || state->slots[slot_index].endpoint != target
    ) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_STOP,
            MICROS_SCHED_RESULT_NOT_FOUND,
            NULL
        );
        return;
    }

    snapshot = state->slots[slot_index];
    kernel_result = backend->set_policy(
        backend->context,
        target,
        snapshot.max_priority,
        snapshot.quantum_ticks,
        MICROS_SCHED_CONTROL_FLAG_UNMANAGE
    );
    if (kernel_result == MICROS_SYSCALL_ABI_OK) {
        remove_slot(state, slot_index);
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_STOP,
            MICROS_SCHED_RESULT_OK,
            &snapshot
        );
        return;
    }
    if (
        kernel_result == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || kernel_result == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING
    ) {
        remove_slot(state, slot_index);
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_STOP,
            MICROS_SCHED_RESULT_DEAD,
            &snapshot
        );
        return;
    }
    format_reply(
        response,
        MICROS_SCHED_MESSAGE_STOP,
        map_kernel_result(kernel_result),
        &snapshot
    );
}

static void handle_set_nice(
    struct micros_sched_state *state,
    const struct micros_sched_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    micros_endpoint_t target;
    uint16_t slot_index;
    uint8_t new_max;
    uint8_t new_priority;
    uint64_t requested_quantum;
    uint64_t effective_quantum;
    struct micros_sched_slot *slot;
    int64_t kernel_result;

    if (request->source != state->controller_endpoint) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_SET_NICE,
            MICROS_SCHED_RESULT_ACCESS,
            NULL
        );
        return;
    }
    if (
        read_u32_le(&request->payload[4]) != 0
        || request->payload[14] != 0
        || request->payload[15] != 0
        || !sched_bytes_are_zero(&request->payload[24], 24)
    ) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_SET_NICE,
            MICROS_SCHED_RESULT_MALFORMED,
            NULL
        );
        return;
    }
    target = (micros_endpoint_t)read_u32_le(&request->payload[8]);
    new_max = request->payload[12];
    new_priority = request->payload[13];
    requested_quantum = read_u64_le(&request->payload[16]);
    if (
        !unpack_canonical_endpoint(target, &slot_index)
        || new_max < MICROS_SCHED_USER_PRIORITY_MIN
        || new_max > MICROS_SCHED_USER_PRIORITY_MAX
        || new_priority < new_max
        || new_priority > MICROS_SCHED_USER_PRIORITY_MAX
        || (
            requested_quantum != 0
            && (
                requested_quantum < MICROS_SCHED_QUANTUM_TICKS_MIN
                || requested_quantum > MICROS_SCHED_QUANTUM_TICKS_MAX
            )
        )
    ) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_SET_NICE,
            MICROS_SCHED_RESULT_MALFORMED,
            NULL
        );
        return;
    }
    slot = &state->slots[slot_index];
    if (!slot->active || slot->endpoint != target) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_SET_NICE,
            MICROS_SCHED_RESULT_NOT_FOUND,
            NULL
        );
        return;
    }

    effective_quantum =
        requested_quantum != 0 ? requested_quantum : slot->quantum_ticks;
    kernel_result = backend->set_policy(
        backend->context,
        target,
        new_priority,
        effective_quantum,
        0
    );
    if (kernel_result == MICROS_SYSCALL_ABI_OK) {
        slot->max_priority = new_max;
        slot->current_priority = new_priority;
        slot->quantum_ticks = effective_quantum;
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_SET_NICE,
            MICROS_SCHED_RESULT_OK,
            slot
        );
        return;
    }
    if (
        kernel_result == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || kernel_result == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING
    ) {
        remove_slot(state, slot_index);
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_SET_NICE,
            MICROS_SCHED_RESULT_DEAD,
            NULL
        );
        return;
    }
    format_reply(
        response,
        MICROS_SCHED_MESSAGE_SET_NICE,
        map_kernel_result(kernel_result),
        slot
    );
}

static void handle_query(
    const struct micros_sched_state *state,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    micros_endpoint_t target;
    uint16_t slot_index;
    const struct micros_sched_slot *slot;

    if (
        read_u32_le(&request->payload[4]) != 0
        || !sched_bytes_are_zero(&request->payload[12], 36)
    ) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_QUERY,
            MICROS_SCHED_RESULT_MALFORMED,
            NULL
        );
        return;
    }
    target = (micros_endpoint_t)read_u32_le(&request->payload[8]);
    if (!unpack_canonical_endpoint(target, &slot_index)) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_QUERY,
            MICROS_SCHED_RESULT_MALFORMED,
            NULL
        );
        return;
    }
    slot = &state->slots[slot_index];
    if (!slot->active || slot->endpoint != target) {
        format_reply(
            response,
            MICROS_SCHED_MESSAGE_QUERY,
            MICROS_SCHED_RESULT_NOT_FOUND,
            NULL
        );
        return;
    }
    format_reply(
        response,
        MICROS_SCHED_MESSAGE_QUERY,
        MICROS_SCHED_RESULT_OK,
        slot
    );
}

static void handle_query_load(
    const struct micros_sched_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    micros_grant_t grant;
    uint32_t size;
    struct micros_load_info info;
    int64_t status;

    if (
        read_u32_le(&request->payload[4]) != 0
        || !sched_bytes_are_zero(&request->payload[16], 32)
    ) {
        format_reply(response, MICROS_SCHED_MESSAGE_QUERY_LOAD, MICROS_SCHED_RESULT_MALFORMED, NULL);
        return;
    }
    grant = (micros_grant_t)read_u32_le(&request->payload[8]);
    size = read_u32_le(&request->payload[12]);
    if (grant == 0 || grant == MICROS_GRANT_NONE || size != MICROS_LOAD_INFO_SIZE) {
        format_reply(response, MICROS_SCHED_MESSAGE_QUERY_LOAD, MICROS_SCHED_RESULT_MALFORMED, NULL);
        return;
    }
    if (backend->query_load == NULL || backend->grant_copy_to == NULL) {
        format_reply(response, MICROS_SCHED_MESSAGE_QUERY_LOAD, MICROS_SCHED_RESULT_STATE, NULL);
        return;
    }
    status = backend->query_load(backend->context, &info);
    if (status != MICROS_SYSCALL_ABI_OK) {
        format_reply(
            response, MICROS_SCHED_MESSAGE_QUERY_LOAD, map_kernel_result(status), NULL
        );
        return;
    }
    status = backend->grant_copy_to(backend->context, request->source, grant, &info, sizeof(info));
    if (status != MICROS_SYSCALL_ABI_OK) {
        format_reply(response, MICROS_SCHED_MESSAGE_QUERY_LOAD, MICROS_SCHED_RESULT_STATE, NULL);
        return;
    }
    format_reply(response, MICROS_SCHED_MESSAGE_QUERY_LOAD, MICROS_SCHED_RESULT_OK, NULL);
    write_u32_le(&response->payload[16], info.current_runnable);
    write_u64_le(&response->payload[24], info.sample_count);
}

static union {
    struct micros_perf_snapshot snap;
    struct micros_perf_sample_batch batch;
    struct micros_lockstat_snapshot lockstat;
} sched_perf_buf;

static void handle_perf_query(
    const struct micros_sched_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    micros_grant_t grant;
    uint32_t size;
    int64_t status;

    if (
        read_u32_le(&request->payload[4]) != 0U
        || !sched_bytes_are_zero(&request->payload[16], 32U)
    ) {
        format_reply(response, MICROS_SCHED_MESSAGE_PERF_QUERY, MICROS_SCHED_RESULT_MALFORMED, NULL);
        return;
    }
    grant = (micros_grant_t)read_u32_le(&request->payload[8]);
    size = read_u32_le(&request->payload[12]);
    if (grant == 0U || grant == MICROS_GRANT_NONE || size != MICROS_PERF_SNAPSHOT_SIZE) {
        format_reply(response, MICROS_SCHED_MESSAGE_PERF_QUERY, MICROS_SCHED_RESULT_MALFORMED, NULL);
        return;
    }
    if (backend->perf_query == NULL || backend->grant_copy_to == NULL) {
        format_reply(response, MICROS_SCHED_MESSAGE_PERF_QUERY, MICROS_SCHED_RESULT_STATE, NULL);
        return;
    }
    status = backend->perf_query(backend->context, &sched_perf_buf.snap);
    if (status != MICROS_SYSCALL_ABI_OK) {
        format_reply(
            response, MICROS_SCHED_MESSAGE_PERF_QUERY, map_kernel_result(status), NULL
        );
        return;
    }
    status = backend->grant_copy_to(
        backend->context, request->source, grant,
        &sched_perf_buf.snap, sizeof(sched_perf_buf.snap)
    );
    if (status != MICROS_SYSCALL_ABI_OK) {
        format_reply(response, MICROS_SCHED_MESSAGE_PERF_QUERY, MICROS_SCHED_RESULT_STATE, NULL);
        return;
    }
    format_reply(response, MICROS_SCHED_MESSAGE_PERF_QUERY, MICROS_SCHED_RESULT_OK, NULL);
}

static void handle_lockstat_query(
    const struct micros_sched_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    micros_grant_t grant;
    uint32_t size;
    int64_t status;

    if (
        read_u32_le(&request->payload[4]) != 0U
        || !sched_bytes_are_zero(&request->payload[16], 32U)
    ) {
        format_reply(response, MICROS_SCHED_MESSAGE_LOCKSTAT, MICROS_SCHED_RESULT_MALFORMED, NULL);
        return;
    }
    grant = (micros_grant_t)read_u32_le(&request->payload[8]);
    size = read_u32_le(&request->payload[12]);
    if (grant == 0U || grant == MICROS_GRANT_NONE || size != sizeof(sched_perf_buf.lockstat)) {
        format_reply(response, MICROS_SCHED_MESSAGE_LOCKSTAT, MICROS_SCHED_RESULT_MALFORMED, NULL);
        return;
    }
    if (backend->lockstat_query == NULL || backend->grant_copy_to == NULL) {
        format_reply(response, MICROS_SCHED_MESSAGE_LOCKSTAT, MICROS_SCHED_RESULT_STATE, NULL);
        return;
    }
    status = backend->lockstat_query(backend->context, &sched_perf_buf.lockstat);
    if (status != MICROS_SYSCALL_ABI_OK) {
        format_reply(
            response, MICROS_SCHED_MESSAGE_LOCKSTAT, map_kernel_result(status), NULL
        );
        return;
    }
    status = backend->grant_copy_to(
        backend->context, request->source, grant,
        &sched_perf_buf.lockstat, sizeof(sched_perf_buf.lockstat)
    );
    if (status != MICROS_SYSCALL_ABI_OK) {
        format_reply(response, MICROS_SCHED_MESSAGE_LOCKSTAT, MICROS_SCHED_RESULT_STATE, NULL);
        return;
    }
    format_reply(response, MICROS_SCHED_MESSAGE_LOCKSTAT, MICROS_SCHED_RESULT_OK, NULL);
}

static void handle_perf_control(
    const struct micros_sched_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t op;
    uint32_t period_ticks;
    uint32_t flags;
    micros_endpoint_t target_endpoint;
    int64_t status;

    if (!sched_bytes_are_zero(&request->payload[20], 28U)) {
        format_reply(response, MICROS_SCHED_MESSAGE_PERF_CONTROL, MICROS_SCHED_RESULT_MALFORMED, NULL);
        return;
    }
    op = read_u32_le(&request->payload[4]);
    period_ticks = read_u32_le(&request->payload[8]);
    flags = read_u32_le(&request->payload[12]);
    target_endpoint = (micros_endpoint_t)read_u32_le(&request->payload[16]);
    if (op < MICROS_PERF_CTL_START || op > MICROS_PERF_CTL_INJECT_FAULT) {
        format_reply(response, MICROS_SCHED_MESSAGE_PERF_CONTROL, MICROS_SCHED_RESULT_MALFORMED, NULL);
        return;
    }
    if (backend->perf_control == NULL) {
        format_reply(response, MICROS_SCHED_MESSAGE_PERF_CONTROL, MICROS_SCHED_RESULT_STATE, NULL);
        return;
    }
    status = backend->perf_control(
        backend->context, op, period_ticks, flags, target_endpoint
    );
    if (status != MICROS_SYSCALL_ABI_OK) {
        format_reply(
            response, MICROS_SCHED_MESSAGE_PERF_CONTROL, map_kernel_result(status), NULL
        );
        return;
    }
    format_reply(response, MICROS_SCHED_MESSAGE_PERF_CONTROL, MICROS_SCHED_RESULT_OK, NULL);
}

static void handle_perf_drain(
    const struct micros_sched_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t max_samples;
    micros_grant_t grant;
    uint32_t size;
    int64_t status;

    if (!sched_bytes_are_zero(&request->payload[16], 32U)) {
        format_reply(response, MICROS_SCHED_MESSAGE_PERF_DRAIN, MICROS_SCHED_RESULT_MALFORMED, NULL);
        return;
    }
    max_samples = read_u32_le(&request->payload[4]);
    grant = (micros_grant_t)read_u32_le(&request->payload[8]);
    size = read_u32_le(&request->payload[12]);
    if (
        max_samples == 0U
        || max_samples > MICROS_PERF_DRAIN_MAX
        || grant == 0U
        || grant == MICROS_GRANT_NONE
        || size != MICROS_PERF_SAMPLE_BATCH_SIZE
    ) {
        format_reply(response, MICROS_SCHED_MESSAGE_PERF_DRAIN, MICROS_SCHED_RESULT_MALFORMED, NULL);
        return;
    }
    if (backend->perf_drain == NULL || backend->grant_copy_to == NULL) {
        format_reply(response, MICROS_SCHED_MESSAGE_PERF_DRAIN, MICROS_SCHED_RESULT_STATE, NULL);
        return;
    }
    status = backend->perf_drain(backend->context, &sched_perf_buf.batch, max_samples);
    if (status != MICROS_SYSCALL_ABI_OK) {
        format_reply(
            response, MICROS_SCHED_MESSAGE_PERF_DRAIN, map_kernel_result(status), NULL
        );
        return;
    }
    status = backend->grant_copy_to(
        backend->context, request->source, grant,
        &sched_perf_buf.batch, sizeof(sched_perf_buf.batch)
    );
    if (status != MICROS_SYSCALL_ABI_OK) {
        format_reply(response, MICROS_SCHED_MESSAGE_PERF_DRAIN, MICROS_SCHED_RESULT_STATE, NULL);
        return;
    }
    format_reply(response, MICROS_SCHED_MESSAGE_PERF_DRAIN, MICROS_SCHED_RESULT_OK, NULL);
    write_u32_le(&response->payload[16], sched_perf_buf.batch.count);
    write_u32_le(&response->payload[20], sched_perf_buf.batch.remaining);
}

void micros_sched_handle_request(
    struct micros_sched_state *state,
    const struct micros_sched_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t version;

    if (
        state == NULL
        || !state->initialized
        || backend == NULL
        || backend->set_policy == NULL
        || request == NULL
        || response == NULL
    ) {
        if (response != NULL) {
            format_reply(
                response,
                request == NULL ? 0 : request->type,
                MICROS_SCHED_RESULT_STATE,
                NULL
            );
        }
        return;
    }
    if (!unpack_canonical_endpoint(request->source, NULL)) {
        format_reply(
            response,
            request->type,
            MICROS_SCHED_RESULT_CALLER,
            NULL
        );
        return;
    }
    version = read_u32_le(&request->payload[0]);
    if (version != MICROS_SCHED_PROTOCOL_VERSION) {
        format_reply(
            response,
            request->type,
            MICROS_SCHED_RESULT_BAD_VERSION,
            NULL
        );
        return;
    }

    switch (request->type) {
    case MICROS_SCHED_MESSAGE_START:
        handle_start(state, backend, request, response);
        break;
    case MICROS_SCHED_MESSAGE_STOP:
        handle_stop(state, backend, request, response);
        break;
    case MICROS_SCHED_MESSAGE_SET_NICE:
        handle_set_nice(state, backend, request, response);
        break;
    case MICROS_SCHED_MESSAGE_QUERY:
        handle_query(state, request, response);
        break;
    case MICROS_SCHED_MESSAGE_QUERY_LOAD:
        handle_query_load(backend, request, response);
        break;
    case MICROS_SCHED_MESSAGE_PERF_QUERY:
        handle_perf_query(backend, request, response);
        break;
    case MICROS_SCHED_MESSAGE_PERF_CONTROL:
        handle_perf_control(backend, request, response);
        break;
    case MICROS_SCHED_MESSAGE_PERF_DRAIN:
        handle_perf_drain(backend, request, response);
        break;
    case MICROS_SCHED_MESSAGE_LOCKSTAT:
        handle_lockstat_query(backend, request, response);
        break;
    default:
        format_reply(
            response,
            request->type,
            MICROS_SCHED_RESULT_BAD_TYPE,
            NULL
        );
        break;
    }
}

void micros_sched_handle_no_quantum(
    struct micros_sched_state *state,
    const struct micros_sched_backend *backend,
    const struct micros_sched_quantum_event *event
)
{
    uint16_t slot_index;
    struct micros_sched_slot *slot;
    uint8_t next_priority;
    int64_t kernel_result;

    if (
        state == NULL
        || !state->initialized
        || backend == NULL
        || backend->set_policy == NULL
        || event == NULL
        || event->version != MICROS_SCHED_CONTROL_VERSION
        || event->size != MICROS_SCHED_QUANTUM_EVENT_SIZE
        || !unpack_canonical_endpoint(event->endpoint, &slot_index)
    ) {
        return;
    }
    slot = &state->slots[slot_index];
    if (!slot->active || slot->endpoint != event->endpoint) {
        return;
    }

    next_priority = slot->current_priority < MICROS_SCHED_USER_PRIORITY_MAX
        ? (uint8_t)(slot->current_priority + 1)
        : slot->current_priority;
    kernel_result = backend->set_policy(
        backend->context,
        slot->endpoint,
        next_priority,
        slot->quantum_ticks,
        0
    );
    if (kernel_result == MICROS_SYSCALL_ABI_OK) {
        slot->current_priority = next_priority;
        ++slot->no_quantum_count;
    } else if (
        kernel_result == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || kernel_result == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING
    ) {
        remove_slot(state, slot_index);
    }
}

void micros_sched_balance_queues(
    struct micros_sched_state *state,
    const struct micros_sched_backend *backend
)
{
    uint16_t index = 0;

    if (
        state == NULL
        || !state->initialized
        || backend == NULL
        || backend->set_policy == NULL
    ) {
        return;
    }
    while (index < state->active_count) {
        uint16_t slot_index = state->active_slots[index];
        struct micros_sched_slot *slot = &state->slots[slot_index];

        if (!slot->active) {
            ++index;
            continue;
        }
        if (slot->current_priority > slot->max_priority) {
            uint8_t boosted = (uint8_t)(slot->current_priority - 1);
            int64_t kernel_result = backend->set_policy(
                backend->context,
                slot->endpoint,
                boosted,
                slot->quantum_ticks,
                0
            );

            if (kernel_result == MICROS_SYSCALL_ABI_OK) {
                slot->current_priority = boosted;
                ++slot->balance_boost_count;
                ++index;
            } else if (
                kernel_result == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
                || kernel_result == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING
            ) {
                /* Swap-remove replaces active_slots[index]; inspect swapped item next */
                remove_slot(state, slot_index);
            } else {
                ++index;
            }
        } else {
            ++index;
        }
    }
}

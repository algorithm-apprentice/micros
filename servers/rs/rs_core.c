#include "servers/rs/rs_core.h"

#include "micros/device_control.h"
#include "micros/ds.h"

enum {
    RS_HASH_EMPTY = -1,
};

static void rs_clear_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t i;

    for (i = 0; i < size; ++i) {
        bytes[i] = 0;
    }
}

static bool rs_bytes_are_zero(const uint8_t *bytes, size_t size)
{
    size_t i;

    for (i = 0; i < size; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

static uint32_t rs_read_u32_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

static uint64_t rs_read_u64_le(const uint8_t *bytes)
{
    return (uint64_t)rs_read_u32_le(bytes)
        | ((uint64_t)rs_read_u32_le(bytes + 4) << 32);
}

static void rs_write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void rs_write_u64_le(uint8_t *bytes, uint64_t value)
{
    rs_write_u32_le(bytes, (uint32_t)value);
    rs_write_u32_le(bytes + 4, (uint32_t)(value >> 32));
}

static bool rs_unpack_canonical_endpoint(
    micros_endpoint_t endpoint,
    uint16_t *slot_out
)
{
    const uint32_t slot_mask =
        (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;
    uint32_t slot;
    uint32_t gen;

    if (endpoint == MICROS_ENDPOINT_NONE || endpoint == MICROS_ENDPOINT_ANY) {
        return false;
    }
    slot = endpoint & slot_mask;
    gen = endpoint >> MICROS_ENDPOINT_SLOT_BITS;
    if (
        slot >= MICROS_PROCESS_CAPACITY
        || gen == 0
        || gen > MICROS_ENDPOINT_GENERATION_MAX
    ) {
        return false;
    }
    if (slot_out != NULL) {
        *slot_out = (uint16_t)slot;
    }
    return true;
}

static bool rs_label_char_valid(uint8_t ch)
{
    return (ch >= 'a' && ch <= 'z')
        || (ch >= 'A' && ch <= 'Z')
        || (ch >= '0' && ch <= '9')
        || ch == '.'
        || ch == '_'
        || ch == '-';
}

static bool rs_label_is_valid(
    const uint8_t *label,
    size_t length,
    bool allow_wildcard
)
{
    size_t i;

    if (length == 0 || length > MICROS_RS_LABEL_MAX_LENGTH) {
        return false;
    }
    if (allow_wildcard && length == 1 && label[0] == '*') {
        return true;
    }
    for (i = 0; i < length; ++i) {
        if (!rs_label_char_valid(label[i])) {
            return false;
        }
    }
    return true;
}

static bool rs_labels_equal(
    const char *a,
    size_t a_len,
    const char *b,
    size_t b_len
)
{
    size_t i;

    if (a_len != b_len) {
        return false;
    }
    for (i = 0; i < a_len; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static uint32_t rs_hash_label(const char *label, size_t length)
{
    uint32_t hash = UINT32_C(2166136261);
    size_t i;

    for (i = 0; i < length; ++i) {
        hash ^= (uint8_t)label[i];
        hash *= UINT32_C(16777619);
    }
    return hash;
}

static size_t rs_build_prefixed_key(
    const char *prefix,
    size_t prefix_len,
    const char *label,
    size_t label_len,
    char out[MICROS_DS_KEY_BUFFER_SIZE]
)
{
    size_t i;

    for (i = 0; i < prefix_len; ++i) {
        out[i] = prefix[i];
    }
    for (i = 0; i < label_len; ++i) {
        out[prefix_len + i] = label[i];
    }
    out[prefix_len + label_len] = '\0';
    return prefix_len + label_len;
}

static int16_t rs_find_service_by_label(
    const struct micros_rs_state *state,
    const char *label,
    size_t length
)
{
    uint32_t mask = MICROS_RS_HASH_CAPACITY - 1;
    uint32_t idx = rs_hash_label(label, length) & mask;
    size_t probe;

    for (probe = 0; probe < MICROS_RS_HASH_CAPACITY; ++probe) {
        int16_t entry = state->hash_table[(idx + probe) & mask];

        if (entry == RS_HASH_EMPTY) {
            return -1;
        }
        if (entry >= 0 && entry < MICROS_RS_SERVICE_CAPACITY) {
            const struct micros_rs_service *svc = &state->services[entry];

            if (
                svc->in_use
                && rs_labels_equal(svc->label, svc->label_length, label, length)
            ) {
                return entry;
            }
        }
    }
    return -1;
}

static void rs_hash_insert(
    struct micros_rs_state *state,
    const char *label,
    size_t length,
    int16_t slot_index
)
{
    uint32_t mask = MICROS_RS_HASH_CAPACITY - 1;
    uint32_t idx = rs_hash_label(label, length) & mask;
    size_t probe;

    for (probe = 0; probe < MICROS_RS_HASH_CAPACITY; ++probe) {
        uint32_t pos = (idx + probe) & mask;

        if (state->hash_table[pos] == RS_HASH_EMPTY) {
            state->hash_table[pos] = slot_index;
            return;
        }
    }
}

static int16_t rs_find_service_by_endpoint(
    const struct micros_rs_state *state,
    micros_endpoint_t endpoint
)
{
    uint16_t proc_slot;
    int16_t svc_idx;

    if (!rs_unpack_canonical_endpoint(endpoint, &proc_slot)) {
        return -1;
    }
    svc_idx = state->endpoint_index[proc_slot];
    if (svc_idx < 0 || svc_idx >= MICROS_RS_SERVICE_CAPACITY) {
        return -1;
    }
    if (
        !state->services[svc_idx].in_use
        || state->services[svc_idx].endpoint != endpoint
    ) {
        return -1;
    }
    return svc_idx;
}

static void rs_bind_endpoint(
    struct micros_rs_state *state,
    int16_t svc_idx,
    micros_endpoint_t endpoint
)
{
    uint16_t proc_slot;

    if (rs_unpack_canonical_endpoint(endpoint, &proc_slot)) {
        state->endpoint_index[proc_slot] = svc_idx;
    }
    state->services[svc_idx].endpoint = endpoint;
}

static void rs_unbind_endpoint(
    struct micros_rs_state *state,
    int16_t svc_idx
)
{
    uint16_t proc_slot;
    micros_endpoint_t current = state->services[svc_idx].endpoint;

    if (
        rs_unpack_canonical_endpoint(current, &proc_slot)
        && state->endpoint_index[proc_slot] == svc_idx
    ) {
        state->endpoint_index[proc_slot] = -1;
    }
    state->services[svc_idx].endpoint = MICROS_ENDPOINT_NONE;
}

static bool rs_endpoint_is_bound(
    const struct micros_rs_state *state,
    micros_endpoint_t endpoint,
    int16_t ignore_svc_idx
)
{
    uint16_t proc_slot;
    int16_t existing;

    if (!rs_unpack_canonical_endpoint(endpoint, &proc_slot)) {
        return false;
    }
    existing = state->endpoint_index[proc_slot];
    return existing >= 0
        && existing != ignore_svc_idx
        && state->services[existing].in_use
        && state->services[existing].endpoint != MICROS_ENDPOINT_NONE;
}

static void rs_active_add(struct micros_rs_state *state, uint16_t svc_idx)
{
    struct micros_rs_service *svc = &state->services[svc_idx];

    if (svc->in_active_list || state->active_count >= MICROS_RS_SERVICE_CAPACITY) {
        return;
    }
    svc->in_active_list = true;
    svc->active_pos = state->active_count;
    state->active_services[state->active_count] = svc_idx;
    ++state->active_count;
}

static void rs_active_remove(struct micros_rs_state *state, uint16_t svc_idx)
{
    struct micros_rs_service *svc = &state->services[svc_idx];
    uint16_t pos;
    uint16_t last_pos;
    uint16_t swapped_idx;

    if (!svc->in_active_list || state->active_count == 0) {
        return;
    }
    pos = svc->active_pos;
    last_pos = (uint16_t)(state->active_count - 1);
    if (pos != last_pos) {
        swapped_idx = state->active_services[last_pos];
        state->active_services[pos] = swapped_idx;
        state->services[swapped_idx].active_pos = pos;
    }
    state->active_services[last_pos] = 0;
    --state->active_count;
    svc->in_active_list = false;
    svc->active_pos = 0;
}

static void rs_purge_dependency_subscriber(
    struct micros_rs_state *state,
    micros_endpoint_t subscriber
)
{
    uint16_t i = 0;

    if (subscriber == MICROS_ENDPOINT_NONE) {
        return;
    }
    while (i < state->dependency_count) {
        if (state->dependencies[i].subscriber == subscriber) {
            uint16_t last = (uint16_t)(state->dependency_count - 1);

            if (i != last) {
                state->dependencies[i] = state->dependencies[last];
            }
            rs_clear_bytes(&state->dependencies[last], sizeof(state->dependencies[last]));
            state->dependency_count = last;
            continue;
        }
        ++i;
    }
}

static uint32_t rs_notify_dependencies(
    const struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const char *label,
    size_t label_len,
    uint64_t event_mask
)
{
    uint32_t notified = 0;
    size_t i;

    for (i = 0; i < state->dependency_count; ++i) {
        const struct micros_rs_dependency *dep = &state->dependencies[i];

        if (
            dep->wildcard
            || rs_labels_equal(dep->label, dep->label_length, label, label_len)
        ) {
            if (backend->notify_dependency != NULL) {
                backend->notify_dependency(
                    backend->context,
                    dep->subscriber,
                    event_mask
                );
            }
            ++notified;
        }
    }
    return notified;
}

static uint32_t rs_count_dependencies(
    const struct micros_rs_state *state,
    const char *label,
    size_t label_len
)
{
    uint32_t count = 0;
    size_t i;

    for (i = 0; i < state->dependency_count; ++i) {
        const struct micros_rs_dependency *dep = &state->dependencies[i];

        if (
            dep->wildcard
            || rs_labels_equal(dep->label, dep->label_length, label, label_len)
        ) {
            ++count;
        }
    }
    return count;
}

static void rs_format_reply(
    struct micros_ipc_message *response,
    uint32_t request_type,
    enum micros_rs_result result,
    const struct micros_rs_service *svc,
    uint32_t aux0
)
{
    rs_clear_bytes(response, sizeof(*response));
    response->type = MICROS_RS_MESSAGE_RESULT;
    rs_write_u32_le(&response->payload[0], MICROS_RS_PROTOCOL_VERSION);
    rs_write_u32_le(&response->payload[4], request_type);
    rs_write_u32_le(&response->payload[8], (uint32_t)(int32_t)result);
    if (svc != NULL) {
        response->payload[12] = svc->state;
        response->payload[13] = svc->state_policy;
        response->payload[14] = svc->restart_count;
        response->payload[15] = svc->missed_heartbeats;
        rs_write_u32_le(&response->payload[16], svc->endpoint);
        rs_write_u32_le(&response->payload[20], svc->instance_id);
        rs_write_u64_le(&response->payload[24], svc->checkpoint);
    }
    rs_write_u32_le(&response->payload[32], aux0);
}

static bool rs_copy_validated_label(
    const struct micros_rs_backend *backend,
    micros_endpoint_t caller,
    micros_grant_t grant,
    uint32_t length,
    bool allow_wildcard,
    char label_out[MICROS_RS_LABEL_BUFFER_SIZE],
    enum micros_rs_result *error_out
)
{
    if (length == 0 || length > MICROS_RS_LABEL_MAX_LENGTH || grant == MICROS_GRANT_NONE) {
        *error_out = MICROS_RS_RESULT_MALFORMED;
        return false;
    }
    rs_clear_bytes(label_out, MICROS_RS_LABEL_BUFFER_SIZE);
    if (
        !backend->copy_label_from_caller(
            backend->context,
            caller,
            grant,
            (uint8_t *)label_out,
            length
        )
    ) {
        *error_out = MICROS_RS_RESULT_GRANT;
        return false;
    }
    if (!rs_label_is_valid((const uint8_t *)label_out, length, allow_wildcard)) {
        *error_out = MICROS_RS_RESULT_MALFORMED;
        return false;
    }
    return true;
}

static void rs_cleanup_dead_instance(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    int16_t svc_idx
)
{
    struct micros_rs_service *svc = &state->services[svc_idx];
    micros_endpoint_t old_ep = svc->endpoint;
    char key_buf[MICROS_DS_KEY_BUFFER_SIZE];
    size_t key_len;

    if (old_ep != MICROS_ENDPOINT_NONE) {
        if (svc->has_hw_policy && backend->hw_policy_revoke != NULL) {
            backend->hw_policy_revoke(backend->context, old_ep, &svc->hw_policy);
        }
        if (svc->sched_max_prio != 0 && backend->sched_stop != NULL) {
            (void)backend->sched_stop(backend->context, old_ep);
        }
        if (backend->ds_purge_owner != NULL) {
            (void)backend->ds_purge_owner(backend->context, old_ep);
        }
        rs_purge_dependency_subscriber(state, old_ep);
        svc->last_crashed_endpoint = old_ep;
        rs_unbind_endpoint(state, svc_idx);
    }
    if (svc->state_policy == MICROS_RS_POLICY_DISCARD) {
        if (svc->has_checkpoint && backend->ds_unpublish != NULL) {
            key_len = rs_build_prefixed_key(
                "state.",
                6,
                svc->label,
                svc->label_length,
                key_buf
            );
            (void)backend->ds_unpublish(backend->context, key_buf, key_len);
        }
        svc->checkpoint = 0;
        svc->has_checkpoint = false;
    }
}

static void rs_transition_to_failed(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    uint16_t svc_idx
)
{
    struct micros_rs_service *svc = &state->services[svc_idx];
    char key_buf[MICROS_DS_KEY_BUFFER_SIZE];
    size_t key_len;

    if (backend->ds_unpublish != NULL) {
        key_len = rs_build_prefixed_key(
            "service.",
            8,
            svc->label,
            svc->label_length,
            key_buf
        );
        (void)backend->ds_unpublish(backend->context, key_buf, key_len);
        if (svc->has_checkpoint) {
            key_len = rs_build_prefixed_key(
                "state.",
                6,
                svc->label,
                svc->label_length,
                key_buf
            );
            (void)backend->ds_unpublish(backend->context, key_buf, key_len);
        }
    }
    svc->state = MICROS_RS_STATE_FAILED;
    svc->missed_heartbeats = 0;
    svc->checkpoint = 0;
    svc->has_checkpoint = false;
    svc->has_hw_policy = false;
    rs_clear_bytes(&svc->hw_policy, sizeof(svc->hw_policy));
    rs_active_remove(state, svc_idx);
    (void)rs_notify_dependencies(
        state,
        backend,
        svc->label,
        svc->label_length,
        MICROS_RS_EVENT_FAILED
    );
}

bool micros_rs_state_initialize(
    struct micros_rs_state *state,
    micros_endpoint_t self_endpoint,
    micros_endpoint_t admin_endpoint
)
{
    size_t i;

    if (
        state == NULL
        || !rs_unpack_canonical_endpoint(self_endpoint, NULL)
        || !rs_unpack_canonical_endpoint(admin_endpoint, NULL)
        || self_endpoint == admin_endpoint
    ) {
        return false;
    }
    rs_clear_bytes(state, sizeof(*state));
    state->initialized = true;
    state->self_endpoint = self_endpoint;
    state->admin_endpoint = admin_endpoint;
    for (i = 0; i < MICROS_RS_HASH_CAPACITY; ++i) {
        state->hash_table[i] = RS_HASH_EMPTY;
    }
    for (i = 0; i < MICROS_PROCESS_CAPACITY; ++i) {
        state->endpoint_index[i] = -1;
    }
    return true;
}

static bool rs_publish_and_sched_start(
    const struct micros_rs_backend *backend,
    const char *label,
    size_t label_len,
    micros_endpoint_t endpoint,
    uint8_t sched_max_prio,
    uint8_t sched_init_prio,
    uint64_t sched_quantum
)
{
    char key_buf[MICROS_DS_KEY_BUFFER_SIZE];
    size_t key_len;
    bool published_service = false;

    key_len = rs_build_prefixed_key("service.", 8, label, label_len, key_buf);
    if (backend->ds_publish_endpoint != NULL) {
        if (
            !backend->ds_publish_endpoint(
                backend->context,
                key_buf,
                key_len,
                endpoint,
                endpoint,
                true
            )
        ) {
            return false;
        }
        published_service = true;
    }
    if (sched_max_prio != 0 && backend->sched_start != NULL) {
        if (
            !backend->sched_start(
                backend->context,
                endpoint,
                sched_max_prio,
                sched_init_prio,
                sched_quantum
            )
        ) {
            if (published_service && backend->ds_unpublish != NULL) {
                (void)backend->ds_unpublish(backend->context, key_buf, key_len);
            }
            return false;
        }
    }
    return true;
}

static bool rs_hw_policy_is_valid(const struct micros_rs_hw_policy *hw)
{
    if (hw == NULL || hw->reserved != 0U) {
        return false;
    }
    if (hw->mmio_base == 0U && hw->max_dma_pages == 0U && hw->irq_mask == 0U) {
        return false;
    }
    if (hw->max_dma_pages > MICROS_DEVICE_MAX_DMA_PAGES_PER_ENDPOINT) {
        return false;
    }
    if (hw->mmio_base != 0U) {
        if (
            hw->mmio_length == 0U
            || (hw->mmio_base & 4095U) != 0U
            || (hw->mmio_length & 4095U) != 0U
            || hw->mmio_base > UINT64_MAX - hw->mmio_length
        ) {
            return false;
        }
        if (
            hw->quiesce_offset != MICROS_DEVICE_QUIESCE_NONE
            && ((hw->quiesce_offset & 3U) != 0U
                || (uint64_t)hw->quiesce_offset + 4U > hw->mmio_length)
        ) {
            return false;
        }
    } else if (
        hw->mmio_length != 0U
        || (hw->quiesce_offset != 0U && hw->quiesce_offset != MICROS_DEVICE_QUIESCE_NONE)
        || hw->quiesce_value != 0U
    ) {
        return false;
    }
    return true;
}

static void rs_handle_up(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t up_flags;
    bool auto_ready;
    bool has_hw_policy;
    micros_grant_t label_grant;
    uint32_t label_len;
    micros_grant_t hw_grant = MICROS_GRANT_NONE;
    uint32_t hw_len = 0U;
    struct micros_rs_hw_policy hw_policy;
    micros_endpoint_t initial_ep;
    uint8_t state_policy;
    uint8_t max_restarts;
    uint8_t sched_max_prio;
    uint8_t sched_init_prio;
    uint64_t sched_quantum;
    uint32_t heartbeat_limit;
    char label[MICROS_RS_LABEL_BUFFER_SIZE];
    enum micros_rs_result err = MICROS_RS_RESULT_OK;
    int16_t svc_idx;
    struct micros_rs_service *svc;
    size_t i;

    if (request->source != state->admin_endpoint) {
        rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_ACCESS, NULL, 0);
        return;
    }
    up_flags = rs_read_u32_le(&request->payload[4]);
    has_hw_policy = (up_flags & MICROS_RS_UP_FLAG_HW_POLICY) != 0U;
    if (
        (up_flags & ~(MICROS_RS_UP_FLAG_ADMIN_READY | MICROS_RS_UP_FLAG_HW_POLICY)) != 0U
        || (!has_hw_policy && !rs_bytes_are_zero(&request->payload[36], 12))
        || (has_hw_policy && !rs_bytes_are_zero(&request->payload[44], 4))
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    auto_ready = (up_flags & MICROS_RS_UP_FLAG_ADMIN_READY) != 0;
    label_grant = (micros_grant_t)rs_read_u32_le(&request->payload[8]);
    label_len = rs_read_u32_le(&request->payload[12]);
    initial_ep = (micros_endpoint_t)rs_read_u32_le(&request->payload[16]);
    state_policy = request->payload[20];
    max_restarts = request->payload[21];
    sched_max_prio = request->payload[22];
    sched_init_prio = request->payload[23];
    sched_quantum = rs_read_u64_le(&request->payload[24]);
    heartbeat_limit = rs_read_u32_le(&request->payload[32]);
    rs_clear_bytes(&hw_policy, sizeof(hw_policy));
    if (has_hw_policy) {
        hw_grant = (micros_grant_t)rs_read_u32_le(&request->payload[36]);
        hw_len = rs_read_u32_le(&request->payload[40]);
        if (hw_grant == MICROS_GRANT_NONE || hw_len != sizeof(hw_policy)) {
            rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_MALFORMED, NULL, 0);
            return;
        }
    }

    if (
        !rs_unpack_canonical_endpoint(initial_ep, NULL)
        || initial_ep == state->self_endpoint
        || initial_ep == state->admin_endpoint
        || (
            state_policy != MICROS_RS_POLICY_DISCARD
            && state_policy != MICROS_RS_POLICY_PRESERVE
        )
        || max_restarts > MICROS_RS_MAX_RESTARTS_LIMIT
        || heartbeat_limit > MICROS_RS_HEARTBEAT_LIMIT_MAX
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    if (sched_max_prio == 0) {
        if (sched_init_prio != 0 || sched_quantum != 0) {
            rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_MALFORMED, NULL, 0);
            return;
        }
    } else if (
        sched_max_prio < MICROS_SCHED_USER_PRIORITY_MIN
        || sched_max_prio > MICROS_SCHED_USER_PRIORITY_MAX
        || sched_init_prio < sched_max_prio
        || sched_init_prio > MICROS_SCHED_USER_PRIORITY_MAX
        || sched_quantum < MICROS_SCHED_QUANTUM_TICKS_MIN
        || sched_quantum > MICROS_SCHED_QUANTUM_TICKS_MAX
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    if (
        !rs_copy_validated_label(
            backend,
            request->source,
            label_grant,
            label_len,
            false,
            label,
            &err
        )
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_UP, err, NULL, 0);
        return;
    }

    if (has_hw_policy) {
        if (
            !backend->copy_label_from_caller(
                backend->context,
                request->source,
                hw_grant,
                (uint8_t *)&hw_policy,
                sizeof(hw_policy)
            )
        ) {
            rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_GRANT, NULL, 0);
            return;
        }
        if (!rs_hw_policy_is_valid(&hw_policy)) {
            rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_MALFORMED, NULL, 0);
            return;
        }
    }

    svc_idx = rs_find_service_by_label(state, label, label_len);
    if (svc_idx >= 0) {
        svc = &state->services[svc_idx];
        if (
            svc->state != MICROS_RS_STATE_STOPPED
            && svc->state != MICROS_RS_STATE_FAILED
        ) {
            rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_EXISTS, svc, 0);
            return;
        }
        if (rs_endpoint_is_bound(state, initial_ep, svc_idx)) {
            rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_EXISTS, NULL, 0);
            return;
        }
    } else {
        if (rs_endpoint_is_bound(state, initial_ep, -1)) {
            rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_EXISTS, NULL, 0);
            return;
        }
        if (state->service_count >= MICROS_RS_SERVICE_CAPACITY) {
            rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_NO_SPACE, NULL, 0);
            return;
        }
    }

    if (has_hw_policy && backend->hw_policy_apply != NULL) {
        if (!backend->hw_policy_apply(backend->context, initial_ep, &hw_policy)) {
            rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_BACKEND, NULL, 0);
            return;
        }
    }

    if (
        auto_ready
        && !rs_publish_and_sched_start(
            backend,
            label,
            label_len,
            initial_ep,
            sched_max_prio,
            sched_init_prio,
            sched_quantum
        )
    ) {
        if (has_hw_policy && backend->hw_policy_revoke != NULL) {
            backend->hw_policy_revoke(backend->context, initial_ep, &hw_policy);
        }
        rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_BACKEND, NULL, 0);
        return;
    }

    if (svc_idx >= 0) {
        svc = &state->services[svc_idx];
        if (svc->has_checkpoint && backend->ds_unpublish != NULL) {
            char key_buf[MICROS_DS_KEY_BUFFER_SIZE];
            size_t key_len = rs_build_prefixed_key(
                "state.",
                6,
                svc->label,
                svc->label_length,
                key_buf
            );

            (void)backend->ds_unpublish(backend->context, key_buf, key_len);
        }
    } else {
        svc_idx = (int16_t)state->service_count;
        svc = &state->services[svc_idx];
        rs_clear_bytes(svc, sizeof(*svc));
        svc->in_use = true;
        svc->endpoint = MICROS_ENDPOINT_NONE;
        svc->last_crashed_endpoint = MICROS_ENDPOINT_NONE;
        svc->label_length = (uint8_t)label_len;
        for (i = 0; i < label_len; ++i) {
            svc->label[i] = label[i];
        }
        rs_hash_insert(state, svc->label, svc->label_length, svc_idx);
        ++state->service_count;
    }

    svc->auto_ready = auto_ready;
    svc->has_hw_policy = has_hw_policy;
    svc->hw_policy = hw_policy;
    svc->state = auto_ready ? MICROS_RS_STATE_RUNNING : MICROS_RS_STATE_STARTING;
    svc->state_policy = state_policy;
    svc->max_restarts = max_restarts;
    svc->restart_count = 0;
    svc->sched_max_prio = sched_max_prio;
    svc->sched_init_prio = sched_init_prio;
    svc->sched_quantum = sched_quantum;
    svc->heartbeat_limit = (uint8_t)heartbeat_limit;
    svc->missed_heartbeats = 0;
    svc->checkpoint = 0;
    svc->has_checkpoint = false;
    svc->last_crashed_endpoint = MICROS_ENDPOINT_NONE;
    ++svc->instance_id;
    rs_bind_endpoint(state, svc_idx, initial_ep);
    rs_active_add(state, (uint16_t)svc_idx);
    if (auto_ready) {
        (void)rs_notify_dependencies(
            state,
            backend,
            svc->label,
            svc->label_length,
            MICROS_RS_EVENT_UP
        );
    }
    rs_format_reply(response, MICROS_RS_MESSAGE_UP, MICROS_RS_RESULT_OK, svc, 0);
}

static void rs_handle_ready(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t instance_id;
    uint32_t init_status;
    uint64_t initial_checkpoint;
    int16_t svc_idx;
    struct micros_rs_service *svc;
    char key_buf[MICROS_DS_KEY_BUFFER_SIZE];
    size_t key_len;
    bool is_restart;
    uint64_t next_checkpoint;
    bool next_has_checkpoint;

    if (
        rs_read_u32_le(&request->payload[4]) != 0
        || !rs_bytes_are_zero(&request->payload[24], 24)
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_READY, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    instance_id = rs_read_u32_le(&request->payload[8]);
    init_status = rs_read_u32_le(&request->payload[12]);
    initial_checkpoint = rs_read_u64_le(&request->payload[16]);

    svc_idx = rs_find_service_by_endpoint(state, request->source);
    if (svc_idx < 0) {
        rs_format_reply(response, MICROS_RS_MESSAGE_READY, MICROS_RS_RESULT_NOT_FOUND, NULL, 0);
        return;
    }
    svc = &state->services[svc_idx];
    if (
        svc->state != MICROS_RS_STATE_STARTING
        && svc->state != MICROS_RS_STATE_RESTARTING
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_READY, MICROS_RS_RESULT_STATE, svc, 0);
        return;
    }
    if (instance_id != svc->instance_id) {
        rs_format_reply(response, MICROS_RS_MESSAGE_READY, MICROS_RS_RESULT_STALE, svc, 0);
        return;
    }
    if (init_status != 0) {
        rs_format_reply(response, MICROS_RS_MESSAGE_READY, MICROS_RS_RESULT_STATE, svc, 0);
        return;
    }

    is_restart = svc->state == MICROS_RS_STATE_RESTARTING;
    if (
        is_restart
        && svc->state_policy == MICROS_RS_POLICY_PRESERVE
        && svc->has_checkpoint
    ) {
        next_checkpoint = svc->checkpoint;
        next_has_checkpoint = true;
    } else {
        next_checkpoint = initial_checkpoint;
        next_has_checkpoint = initial_checkpoint != 0;
    }

    bool published_service = false;
    bool published_new_state = false;
    bool reuse_preserved_state =
        is_restart
        && svc->state_policy == MICROS_RS_POLICY_PRESERVE
        && svc->has_checkpoint;

    key_len = rs_build_prefixed_key(
        "service.",
        8,
        svc->label,
        svc->label_length,
        key_buf
    );
    if (backend->ds_publish_endpoint != NULL) {
        if (
            !backend->ds_publish_endpoint(
                backend->context,
                key_buf,
                key_len,
                svc->endpoint,
                svc->endpoint,
                true
            )
        ) {
            rs_format_reply(response, MICROS_RS_MESSAGE_READY, MICROS_RS_RESULT_BACKEND, svc, 0);
            return;
        }
        published_service = true;
    }
    if (next_has_checkpoint && !reuse_preserved_state && backend->ds_publish_u64 != NULL) {
        key_len = rs_build_prefixed_key(
            "state.",
            6,
            svc->label,
            svc->label_length,
            key_buf
        );
        if (
            !backend->ds_publish_u64(
                backend->context,
                key_buf,
                key_len,
                next_checkpoint
            )
        ) {
            if (published_service && backend->ds_unpublish != NULL) {
                key_len = rs_build_prefixed_key(
                    "service.",
                    8,
                    svc->label,
                    svc->label_length,
                    key_buf
                );
                (void)backend->ds_unpublish(backend->context, key_buf, key_len);
            }
            rs_format_reply(response, MICROS_RS_MESSAGE_READY, MICROS_RS_RESULT_BACKEND, svc, 0);
            return;
        }
        published_new_state = true;
    }
    if (svc->sched_max_prio != 0 && backend->sched_start != NULL) {
        if (
            !backend->sched_start(
                backend->context,
                svc->endpoint,
                svc->sched_max_prio,
                svc->sched_init_prio,
                svc->sched_quantum
            )
        ) {
            if (backend->ds_unpublish != NULL) {
                if (published_service) {
                    key_len = rs_build_prefixed_key(
                        "service.",
                        8,
                        svc->label,
                        svc->label_length,
                        key_buf
                    );
                    (void)backend->ds_unpublish(backend->context, key_buf, key_len);
                }
                if (published_new_state) {
                    key_len = rs_build_prefixed_key(
                        "state.",
                        6,
                        svc->label,
                        svc->label_length,
                        key_buf
                    );
                    (void)backend->ds_unpublish(backend->context, key_buf, key_len);
                }
            }
            rs_format_reply(response, MICROS_RS_MESSAGE_READY, MICROS_RS_RESULT_BACKEND, svc, 0);
            return;
        }
    }

    svc->checkpoint = next_checkpoint;
    svc->has_checkpoint = next_has_checkpoint;
    svc->state = MICROS_RS_STATE_RUNNING;
    svc->missed_heartbeats = 0;
    svc->last_crashed_endpoint = MICROS_ENDPOINT_NONE;
    (void)rs_notify_dependencies(
        state,
        backend,
        svc->label,
        svc->label_length,
        is_restart ? MICROS_RS_EVENT_RESTART : MICROS_RS_EVENT_UP
    );
    rs_format_reply(
        response,
        MICROS_RS_MESSAGE_READY,
        MICROS_RS_RESULT_OK,
        svc,
        is_restart ? 1u : 0u
    );
}

static void rs_handle_heartbeat(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t flags;
    uint32_t instance_id;
    uint64_t checkpoint_value;
    int16_t svc_idx;
    struct micros_rs_service *svc;

    if (
        rs_read_u32_le(&request->payload[12]) != 0
        || !rs_bytes_are_zero(&request->payload[24], 24)
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_HEARTBEAT, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    flags = rs_read_u32_le(&request->payload[4]);
    instance_id = rs_read_u32_le(&request->payload[8]);
    checkpoint_value = rs_read_u64_le(&request->payload[16]);
    if ((flags & ~MICROS_RS_HEARTBEAT_FLAG_CHECKPOINT) != 0) {
        rs_format_reply(response, MICROS_RS_MESSAGE_HEARTBEAT, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }

    svc_idx = rs_find_service_by_endpoint(state, request->source);
    if (svc_idx < 0) {
        rs_format_reply(response, MICROS_RS_MESSAGE_HEARTBEAT, MICROS_RS_RESULT_NOT_FOUND, NULL, 0);
        return;
    }
    svc = &state->services[svc_idx];
    if (svc->state != MICROS_RS_STATE_RUNNING) {
        rs_format_reply(response, MICROS_RS_MESSAGE_HEARTBEAT, MICROS_RS_RESULT_STATE, svc, 0);
        return;
    }
    if (instance_id != svc->instance_id) {
        rs_format_reply(response, MICROS_RS_MESSAGE_HEARTBEAT, MICROS_RS_RESULT_STALE, svc, 0);
        return;
    }
    if ((flags & MICROS_RS_HEARTBEAT_FLAG_CHECKPOINT) != 0) {
        char key_buf[MICROS_DS_KEY_BUFFER_SIZE];
        size_t key_len = rs_build_prefixed_key(
            "state.",
            6,
            svc->label,
            svc->label_length,
            key_buf
        );

        if (
            backend->ds_publish_u64 != NULL
            && !backend->ds_publish_u64(
                backend->context,
                key_buf,
                key_len,
                checkpoint_value
            )
        ) {
            rs_format_reply(response, MICROS_RS_MESSAGE_HEARTBEAT, MICROS_RS_RESULT_BACKEND, svc, 0);
            return;
        }
        svc->checkpoint = checkpoint_value;
        svc->has_checkpoint = true;
    }
    svc->missed_heartbeats = 0;
    rs_format_reply(response, MICROS_RS_MESSAGE_HEARTBEAT, MICROS_RS_RESULT_OK, svc, 0);
}

static void rs_handle_crash_report(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t reason;
    micros_grant_t label_grant;
    uint32_t label_len;
    micros_endpoint_t crashed_ep;
    micros_endpoint_t replacement_ep;
    char label[MICROS_RS_LABEL_BUFFER_SIZE];
    enum micros_rs_result err = MICROS_RS_RESULT_OK;
    int16_t svc_idx;
    struct micros_rs_service *svc;
    bool already_tripped_by_watchdog = false;

    if (request->source != state->admin_endpoint) {
        rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_ACCESS, NULL, 0);
        return;
    }
    if (!rs_bytes_are_zero(&request->payload[24], 24)) {
        rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    reason = rs_read_u32_le(&request->payload[4]);
    label_grant = (micros_grant_t)rs_read_u32_le(&request->payload[8]);
    label_len = rs_read_u32_le(&request->payload[12]);
    crashed_ep = (micros_endpoint_t)rs_read_u32_le(&request->payload[16]);
    replacement_ep = (micros_endpoint_t)rs_read_u32_le(&request->payload[20]);

    if (
        (
            reason != MICROS_RS_CRASH_FAULT
            && reason != MICROS_RS_CRASH_HANG
            && reason != MICROS_RS_CRASH_MANUAL
        )
        || !rs_unpack_canonical_endpoint(crashed_ep, NULL)
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    if (replacement_ep != MICROS_ENDPOINT_NONE) {
        if (
            !rs_unpack_canonical_endpoint(replacement_ep, NULL)
            || replacement_ep == state->self_endpoint
            || replacement_ep == state->admin_endpoint
            || replacement_ep == crashed_ep
        ) {
            rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_MALFORMED, NULL, 0);
            return;
        }
    }
    if (
        !rs_copy_validated_label(
            backend,
            request->source,
            label_grant,
            label_len,
            false,
            label,
            &err
        )
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, err, NULL, 0);
        return;
    }

    svc_idx = rs_find_service_by_label(state, label, label_len);
    if (svc_idx < 0) {
        rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_NOT_FOUND, NULL, 0);
        return;
    }
    svc = &state->services[svc_idx];
    if (
        svc->state != MICROS_RS_STATE_STARTING
        && svc->state != MICROS_RS_STATE_RUNNING
        && svc->state != MICROS_RS_STATE_RESTARTING
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_STATE, svc, 0);
        return;
    }
    if (
        svc->state == MICROS_RS_STATE_RESTARTING
        && svc->endpoint == MICROS_ENDPOINT_NONE
    ) {
        if (svc->last_crashed_endpoint != crashed_ep) {
            rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_STALE, svc, 0);
            return;
        }
        if (replacement_ep == MICROS_ENDPOINT_NONE) {
            rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_STATE, svc, 0);
            return;
        }
        already_tripped_by_watchdog = true;
    } else if (svc->endpoint != crashed_ep) {
        rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_STALE, svc, 0);
        return;
    }
    if (
        replacement_ep != MICROS_ENDPOINT_NONE
        && rs_endpoint_is_bound(state, replacement_ep, svc_idx)
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_EXISTS, svc, 0);
        return;
    }

    if (!already_tripped_by_watchdog) {
        rs_cleanup_dead_instance(state, backend, svc_idx);
        ++svc->restart_count;
    }

    if (svc->restart_count > svc->max_restarts) {
        rs_transition_to_failed(state, backend, (uint16_t)svc_idx);
        rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_OK, svc, 0);
        return;
    }

    svc->state = MICROS_RS_STATE_RESTARTING;
    svc->missed_heartbeats = 0;
    if (!already_tripped_by_watchdog) {
        ++svc->instance_id;
    }
    if (replacement_ep != MICROS_ENDPOINT_NONE) {
        if (svc->has_hw_policy && backend->hw_policy_apply != NULL) {
            if (!backend->hw_policy_apply(backend->context, replacement_ep, &svc->hw_policy)) {
                rs_format_reply(
                    response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_BACKEND, svc, 0
                );
                return;
            }
        }
        if (svc->auto_ready) {
            if (
                !rs_publish_and_sched_start(
                    backend,
                    svc->label,
                    svc->label_length,
                    replacement_ep,
                    svc->sched_max_prio,
                    svc->sched_init_prio,
                    svc->sched_quantum
                )
            ) {
                if (svc->has_hw_policy && backend->hw_policy_revoke != NULL) {
                    backend->hw_policy_revoke(backend->context, replacement_ep, &svc->hw_policy);
                }
                rs_format_reply(
                    response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_BACKEND, svc, 0
                );
                return;
            }
            rs_bind_endpoint(state, svc_idx, replacement_ep);
            svc->state = MICROS_RS_STATE_RUNNING;
            svc->last_crashed_endpoint = MICROS_ENDPOINT_NONE;
            (void)rs_notify_dependencies(
                state,
                backend,
                svc->label,
                svc->label_length,
                MICROS_RS_EVENT_RESTART
            );
            rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_OK, svc, 1u);
            return;
        }
        rs_bind_endpoint(state, svc_idx, replacement_ep);
    }
    rs_format_reply(response, MICROS_RS_MESSAGE_CRASH_REPORT, MICROS_RS_RESULT_OK, svc, 0);
}

static void rs_handle_heartbeat_tick(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t ticks;
    uint32_t triggered = 0;
    uint16_t index = 0;

    if (request->source != state->admin_endpoint) {
        rs_format_reply(response, MICROS_RS_MESSAGE_HEARTBEAT_TICK, MICROS_RS_RESULT_ACCESS, NULL, 0);
        return;
    }
    if (
        rs_read_u32_le(&request->payload[4]) != 0
        || !rs_bytes_are_zero(&request->payload[12], 36)
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_HEARTBEAT_TICK, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    ticks = rs_read_u32_le(&request->payload[8]);
    if (ticks == 0 || ticks > MICROS_RS_HEARTBEAT_LIMIT_MAX) {
        rs_format_reply(response, MICROS_RS_MESSAGE_HEARTBEAT_TICK, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }

    while (index < state->active_count) {
        uint16_t svc_idx = state->active_services[index];
        struct micros_rs_service *svc = &state->services[svc_idx];

        if (svc->state != MICROS_RS_STATE_RUNNING || svc->heartbeat_limit == 0) {
            ++index;
            continue;
        }
        if ((uint32_t)svc->missed_heartbeats + ticks >= (uint32_t)svc->heartbeat_limit) {
            svc->missed_heartbeats = svc->heartbeat_limit;
            rs_cleanup_dead_instance(state, backend, (int16_t)svc_idx);
            ++svc->restart_count;
            ++triggered;
            if (svc->restart_count > svc->max_restarts) {
                rs_transition_to_failed(state, backend, svc_idx);
                /* Swap-remove placed a new element at index; re-evaluate index */
                continue;
            }
            svc->state = MICROS_RS_STATE_RESTARTING;
            ++svc->instance_id;
            ++index;
        } else {
            svc->missed_heartbeats = (uint8_t)(svc->missed_heartbeats + ticks);
            ++index;
        }
    }

    rs_format_reply(response, MICROS_RS_MESSAGE_HEARTBEAT_TICK, MICROS_RS_RESULT_OK, NULL, triggered);
}

static void rs_stop_service_slot(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    uint16_t svc_idx
)
{
    struct micros_rs_service *svc = &state->services[svc_idx];
    char key_buf[MICROS_DS_KEY_BUFFER_SIZE];
    size_t key_len;

    if (svc->endpoint != MICROS_ENDPOINT_NONE) {
        if (svc->has_hw_policy && backend->hw_policy_revoke != NULL) {
            backend->hw_policy_revoke(backend->context, svc->endpoint, &svc->hw_policy);
        }
        if (svc->sched_max_prio != 0 && backend->sched_stop != NULL) {
            (void)backend->sched_stop(backend->context, svc->endpoint);
        }
        if (backend->ds_purge_owner != NULL) {
            (void)backend->ds_purge_owner(backend->context, svc->endpoint);
        }
        rs_purge_dependency_subscriber(state, svc->endpoint);
        rs_unbind_endpoint(state, (int16_t)svc_idx);
    }
    if (backend->ds_unpublish != NULL) {
        key_len = rs_build_prefixed_key(
            "service.",
            8,
            svc->label,
            svc->label_length,
            key_buf
        );
        (void)backend->ds_unpublish(backend->context, key_buf, key_len);
        if (svc->has_checkpoint) {
            key_len = rs_build_prefixed_key(
                "state.",
                6,
                svc->label,
                svc->label_length,
                key_buf
            );
            (void)backend->ds_unpublish(backend->context, key_buf, key_len);
        }
    }
    svc->state = MICROS_RS_STATE_STOPPED;
    svc->missed_heartbeats = 0;
    svc->checkpoint = 0;
    svc->has_checkpoint = false;
    svc->has_hw_policy = false;
    rs_clear_bytes(&svc->hw_policy, sizeof(svc->hw_policy));
    svc->last_crashed_endpoint = MICROS_ENDPOINT_NONE;
    rs_active_remove(state, svc_idx);
    (void)rs_notify_dependencies(
        state,
        backend,
        svc->label,
        svc->label_length,
        MICROS_RS_EVENT_DOWN
    );
}

static bool rs_service_has_active_dependent(
    const struct micros_rs_state *state,
    uint16_t target_idx
)
{
    const struct micros_rs_service *target = &state->services[target_idx];

    for (uint16_t d = 0; d < state->dependency_count; ++d) {
        const struct micros_rs_dependency *dep = &state->dependencies[d];
        int16_t sub_idx;

        if (!dep->in_use) {
            continue;
        }
        if (
            !dep->wildcard
            && !rs_labels_equal(dep->label, dep->label_length, target->label, target->label_length)
        ) {
            continue;
        }
        sub_idx = rs_find_service_by_endpoint(state, dep->subscriber);
        if (
            sub_idx >= 0
            && (uint16_t)sub_idx != target_idx
            && state->services[sub_idx].in_active_list
        ) {
            return true;
        }
    }
    return false;
}

static void rs_handle_shutdown(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t stopped_count = 0;

    if (request->source != state->admin_endpoint) {
        rs_format_reply(response, MICROS_RS_MESSAGE_SHUTDOWN, MICROS_RS_RESULT_ACCESS, NULL, 0);
        return;
    }
    if (!rs_bytes_are_zero(&request->payload[4], 44)) {
        rs_format_reply(response, MICROS_RS_MESSAGE_SHUTDOWN, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    state->shutting_down = true;
    while (state->active_count > 0) {
        uint16_t victim = state->active_services[state->active_count - 1];

        for (uint16_t k = state->active_count; k > 0; --k) {
            uint16_t cand = state->active_services[k - 1];

            if (!rs_service_has_active_dependent(state, cand)) {
                victim = cand;
                break;
            }
        }
        rs_stop_service_slot(state, backend, victim);
        ++stopped_count;
    }
    rs_format_reply(
        response,
        MICROS_RS_MESSAGE_SHUTDOWN,
        MICROS_RS_RESULT_OK,
        NULL,
        stopped_count
    );
}

static void rs_handle_down(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    micros_grant_t label_grant;
    uint32_t label_len;
    char label[MICROS_RS_LABEL_BUFFER_SIZE];
    enum micros_rs_result err = MICROS_RS_RESULT_OK;
    int16_t svc_idx;
    struct micros_rs_service *svc;

    if (request->source != state->admin_endpoint) {
        rs_format_reply(response, MICROS_RS_MESSAGE_DOWN, MICROS_RS_RESULT_ACCESS, NULL, 0);
        return;
    }
    if (
        rs_read_u32_le(&request->payload[4]) != 0
        || !rs_bytes_are_zero(&request->payload[16], 32)
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_DOWN, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    label_grant = (micros_grant_t)rs_read_u32_le(&request->payload[8]);
    label_len = rs_read_u32_le(&request->payload[12]);
    if (
        !rs_copy_validated_label(
            backend,
            request->source,
            label_grant,
            label_len,
            false,
            label,
            &err
        )
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_DOWN, err, NULL, 0);
        return;
    }

    svc_idx = rs_find_service_by_label(state, label, label_len);
    if (svc_idx < 0) {
        rs_format_reply(response, MICROS_RS_MESSAGE_DOWN, MICROS_RS_RESULT_NOT_FOUND, NULL, 0);
        return;
    }
    svc = &state->services[svc_idx];
    if (svc->state == MICROS_RS_STATE_STOPPED) {
        rs_format_reply(response, MICROS_RS_MESSAGE_DOWN, MICROS_RS_RESULT_STATE, svc, 0);
        return;
    }
    rs_stop_service_slot(state, backend, (uint16_t)svc_idx);
    rs_format_reply(response, MICROS_RS_MESSAGE_DOWN, MICROS_RS_RESULT_OK, svc, 0);
}

static void rs_handle_subscribe_dep(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    micros_grant_t label_grant;
    uint32_t label_len;
    char label[MICROS_RS_LABEL_BUFFER_SIZE];
    enum micros_rs_result err = MICROS_RS_RESULT_OK;
    bool wildcard;
    size_t i;

    if (
        rs_read_u32_le(&request->payload[4]) != 0
        || !rs_bytes_are_zero(&request->payload[16], 32)
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_SUBSCRIBE_DEP, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    label_grant = (micros_grant_t)rs_read_u32_le(&request->payload[8]);
    label_len = rs_read_u32_le(&request->payload[12]);
    if (
        !rs_copy_validated_label(
            backend,
            request->source,
            label_grant,
            label_len,
            true,
            label,
            &err
        )
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_SUBSCRIBE_DEP, err, NULL, 0);
        return;
    }
    wildcard = (label_len == 1 && label[0] == '*');

    for (i = 0; i < state->dependency_count; ++i) {
        const struct micros_rs_dependency *dep = &state->dependencies[i];

        if (
            dep->subscriber == request->source
            && dep->wildcard == wildcard
            && (
                wildcard
                || rs_labels_equal(dep->label, dep->label_length, label, label_len)
            )
        ) {
            rs_format_reply(
                response,
                MICROS_RS_MESSAGE_SUBSCRIBE_DEP,
                MICROS_RS_RESULT_OK,
                NULL,
                (uint32_t)state->dependency_count
            );
            return;
        }
    }
    if (state->dependency_count >= MICROS_RS_DEPENDENCY_CAPACITY) {
        rs_format_reply(response, MICROS_RS_MESSAGE_SUBSCRIBE_DEP, MICROS_RS_RESULT_NO_SPACE, NULL, 0);
        return;
    }
    {
        struct micros_rs_dependency *dep = &state->dependencies[state->dependency_count];

        rs_clear_bytes(dep, sizeof(*dep));
        dep->in_use = true;
        dep->wildcard = wildcard;
        dep->label_length = (uint8_t)label_len;
        dep->subscriber = request->source;
        for (i = 0; i < label_len; ++i) {
            dep->label[i] = label[i];
        }
        ++state->dependency_count;
    }
    rs_format_reply(
        response,
        MICROS_RS_MESSAGE_SUBSCRIBE_DEP,
        MICROS_RS_RESULT_OK,
        NULL,
        (uint32_t)state->dependency_count
    );
}

static void rs_handle_query(
    const struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    micros_grant_t label_grant;
    uint32_t label_len;
    char label[MICROS_RS_LABEL_BUFFER_SIZE];
    enum micros_rs_result err = MICROS_RS_RESULT_OK;
    int16_t svc_idx;

    if (
        rs_read_u32_le(&request->payload[4]) != 0
        || !rs_bytes_are_zero(&request->payload[16], 32)
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_QUERY, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    label_grant = (micros_grant_t)rs_read_u32_le(&request->payload[8]);
    label_len = rs_read_u32_le(&request->payload[12]);
    if (
        !rs_copy_validated_label(
            backend,
            request->source,
            label_grant,
            label_len,
            false,
            label,
            &err
        )
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_QUERY, err, NULL, 0);
        return;
    }
    svc_idx = rs_find_service_by_label(state, label, label_len);
    if (svc_idx < 0) {
        rs_format_reply(response, MICROS_RS_MESSAGE_QUERY, MICROS_RS_RESULT_NOT_FOUND, NULL, 0);
        return;
    }
    rs_format_reply(
        response,
        MICROS_RS_MESSAGE_QUERY,
        MICROS_RS_RESULT_OK,
        &state->services[svc_idx],
        rs_count_dependencies(state, label, label_len)
    );
}

static void rs_handle_list(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    micros_grant_t grant;
    uint32_t buffer_size;
    uint32_t capacity;
    uint32_t count = 0;
    struct micros_rs_service_info *records = state->list_scratch;

    if (
        rs_read_u32_le(&request->payload[4]) != 0
        || !rs_bytes_are_zero(&request->payload[16], 32)
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_LIST, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    grant = (micros_grant_t)rs_read_u32_le(&request->payload[8]);
    buffer_size = rs_read_u32_le(&request->payload[12]);
    if (
        grant == 0
        || grant == MICROS_GRANT_NONE
        || buffer_size < MICROS_RS_SERVICE_INFO_SIZE
        || (buffer_size % MICROS_RS_SERVICE_INFO_SIZE) != 0
        || buffer_size > MICROS_RS_SERVICE_CAPACITY * MICROS_RS_SERVICE_INFO_SIZE
    ) {
        rs_format_reply(response, MICROS_RS_MESSAGE_LIST, MICROS_RS_RESULT_MALFORMED, NULL, 0);
        return;
    }
    if (backend->copy_to_caller == NULL) {
        rs_format_reply(response, MICROS_RS_MESSAGE_LIST, MICROS_RS_RESULT_BACKEND, NULL, 0);
        return;
    }
    capacity = buffer_size / MICROS_RS_SERVICE_INFO_SIZE;
    rs_clear_bytes(records, sizeof(state->list_scratch));
    for (uint16_t i = 0; i < state->service_count && count < capacity; ++i) {
        const struct micros_rs_service *svc = &state->services[i];
        struct micros_rs_service_info *dst;

        if (!svc->in_use) {
            continue;
        }
        dst = &records[count++];
        dst->version = MICROS_RS_SERVICE_INFO_VERSION;
        dst->size = MICROS_RS_SERVICE_INFO_SIZE;
        dst->endpoint = svc->endpoint;
        dst->instance_id = svc->instance_id;
        dst->state = svc->state;
        dst->restart_count = svc->restart_count;
        dst->max_restarts = svc->max_restarts;
        dst->sched_init_prio = svc->sched_init_prio;
        dst->sched_max_prio = svc->sched_max_prio;
        dst->label_length = svc->label_length;
        dst->sched_quantum = svc->sched_quantum;
        for (uint8_t k = 0; k < svc->label_length && k < MICROS_RS_LABEL_MAX_LENGTH; ++k) {
            dst->label[k] = svc->label[k];
        }
    }
    if (
        count > 0
        && !backend->copy_to_caller(
            backend->context,
            request->source,
            grant,
            records,
            (size_t)count * sizeof(records[0])
        )
    ) {
        rs_clear_bytes(records, sizeof(state->list_scratch));
        rs_format_reply(response, MICROS_RS_MESSAGE_LIST, MICROS_RS_RESULT_GRANT, NULL, 0);
        return;
    }
    rs_clear_bytes(records, sizeof(state->list_scratch));
    rs_format_reply(response, MICROS_RS_MESSAGE_LIST, MICROS_RS_RESULT_OK, NULL, count);
}

void micros_rs_handle_request(
    struct micros_rs_state *state,
    const struct micros_rs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    uint32_t version;

    if (
        state == NULL
        || !state->initialized
        || backend == NULL
        || backend->copy_label_from_caller == NULL
        || request == NULL
        || response == NULL
    ) {
        if (response != NULL) {
            rs_format_reply(
                response,
                request == NULL ? 0 : request->type,
                MICROS_RS_RESULT_STATE,
                NULL,
                0
            );
        }
        return;
    }
    if (
        !rs_unpack_canonical_endpoint(request->source, NULL)
        || request->source == state->self_endpoint
    ) {
        rs_format_reply(response, request->type, MICROS_RS_RESULT_CALLER, NULL, 0);
        return;
    }
    version = rs_read_u32_le(&request->payload[0]);
    if (version != MICROS_RS_PROTOCOL_VERSION) {
        rs_format_reply(response, request->type, MICROS_RS_RESULT_BAD_VERSION, NULL, 0);
        return;
    }

    switch (request->type) {
    case MICROS_RS_MESSAGE_UP:
        if (state->shutting_down) {
            rs_format_reply(response, request->type, MICROS_RS_RESULT_STATE, NULL, 0);
            break;
        }
        rs_handle_up(state, backend, request, response);
        break;
    case MICROS_RS_MESSAGE_READY:
        if (state->shutting_down) {
            rs_format_reply(response, request->type, MICROS_RS_RESULT_STATE, NULL, 0);
            break;
        }
        rs_handle_ready(state, backend, request, response);
        break;
    case MICROS_RS_MESSAGE_HEARTBEAT:
        if (state->shutting_down) {
            rs_format_reply(response, request->type, MICROS_RS_RESULT_STATE, NULL, 0);
            break;
        }
        rs_handle_heartbeat(state, backend, request, response);
        break;
    case MICROS_RS_MESSAGE_CRASH_REPORT:
        if (state->shutting_down) {
            rs_format_reply(response, request->type, MICROS_RS_RESULT_STATE, NULL, 0);
            break;
        }
        rs_handle_crash_report(state, backend, request, response);
        break;
    case MICROS_RS_MESSAGE_HEARTBEAT_TICK:
        if (state->shutting_down) {
            rs_format_reply(response, request->type, MICROS_RS_RESULT_STATE, NULL, 0);
            break;
        }
        rs_handle_heartbeat_tick(state, backend, request, response);
        break;
    case MICROS_RS_MESSAGE_DOWN:
        rs_handle_down(state, backend, request, response);
        break;
    case MICROS_RS_MESSAGE_SUBSCRIBE_DEP:
        rs_handle_subscribe_dep(state, backend, request, response);
        break;
    case MICROS_RS_MESSAGE_QUERY:
        rs_handle_query(state, backend, request, response);
        break;
    case MICROS_RS_MESSAGE_LIST:
        rs_handle_list(state, backend, request, response);
        break;
    case MICROS_RS_MESSAGE_SHUTDOWN:
        rs_handle_shutdown(state, backend, request, response);
        break;
    default:
        rs_format_reply(response, request->type, MICROS_RS_RESULT_BAD_TYPE, NULL, 0);
        break;
    }
}

#include "servers/ds/ds_internal.h"

static bool validate_entry_fields(
    const struct micros_ds_state *state,
    const struct micros_ds_entry *entry
)
{
    if (
        !ds_key_is_valid(entry->key, entry->key_length)
        || !ds_bytes_are_zero(
            &entry->key[entry->key_length],
            MICROS_DS_KEY_BUFFER_SIZE - entry->key_length
        )
        || (entry->flags & ~MICROS_DS_STORED_FLAG_MASK) != 0
        || !ds_endpoint_is_canonical(entry->owner)
        || entry->owner == state->self_endpoint
        || entry->revision == 0
        || entry->revision >= state->next_revision
        || entry->free_next != DS_INDEX_NONE
        || entry->hash_bucket != ds_hash_key(entry->key, entry->key_length)
    ) {
        return false;
    }
    switch (entry->type) {
    case MICROS_DS_TYPE_ENDPOINT:
        return entry->value_length == 0
            && entry->scalar_value <= UINT32_MAX
            && ds_endpoint_is_canonical((uint32_t)entry->scalar_value)
            && ds_bytes_are_zero(entry->value, sizeof(entry->value));
    case MICROS_DS_TYPE_U32:
        return entry->value_length == 0
            && entry->scalar_value <= UINT32_MAX
            && ds_bytes_are_zero(entry->value, sizeof(entry->value));
    case MICROS_DS_TYPE_U64:
        return entry->value_length == 0
            && ds_bytes_are_zero(entry->value, sizeof(entry->value));
    case MICROS_DS_TYPE_MEM:
        return entry->value_length != 0
            && entry->value_length <= MICROS_DS_VALUE_SIZE_MAX
            && entry->scalar_value == 0
            && ds_bytes_are_zero(
                &entry->value[entry->value_length],
                MICROS_DS_VALUE_SIZE_MAX - entry->value_length
            );
    default:
        return false;
    }
}

static bool validate_entries_and_indexes(
    const struct micros_ds_state *state
)
{
    bool seen_free[MICROS_DS_ENTRY_CAPACITY];
    bool seen_hash[MICROS_DS_ENTRY_CAPACITY];
    bool seen_owner[MICROS_DS_ENTRY_CAPACITY];
    uint32_t active_count = 0;
    uint32_t free_count = 0;
    uint32_t hash_count = 0;
    uint32_t owner_count = 0;
    uint16_t cursor;
    size_t index;

    ds_clear_bytes(seen_free, sizeof(seen_free));
    ds_clear_bytes(seen_hash, sizeof(seen_hash));
    ds_clear_bytes(seen_owner, sizeof(seen_owner));

    for (index = 0; index < MICROS_DS_ENTRY_CAPACITY; ++index) {
        const struct micros_ds_entry *entry = &state->entries[index];

        if (entry->active) {
            if (!validate_entry_fields(state, entry)) {
                return false;
            }
            ++active_count;
        } else if (
            entry->hash_bucket != DS_INDEX_NONE
            || entry->hash_next != DS_INDEX_NONE
            || entry->owner_prev != DS_INDEX_NONE
            || entry->owner_next != DS_INDEX_NONE
        ) {
            return false;
        }
    }
    if (active_count != state->active_entry_count) {
        return false;
    }

    cursor = state->free_entry_head;
    while (cursor != DS_INDEX_NONE) {
        if (
            cursor >= MICROS_DS_ENTRY_CAPACITY
            || state->entries[cursor].active
            || seen_free[cursor]
        ) {
            return false;
        }
        seen_free[cursor] = true;
        ++free_count;
        cursor = state->entries[cursor].free_next;
    }
    if (free_count + active_count != MICROS_DS_ENTRY_CAPACITY) {
        return false;
    }

    for (index = 0; index < MICROS_DS_HASH_BUCKET_COUNT; ++index) {
        cursor = state->hash_buckets[index];
        while (cursor != DS_INDEX_NONE) {
            uint16_t other;

            if (
                cursor >= MICROS_DS_ENTRY_CAPACITY
                || !state->entries[cursor].active
                || seen_hash[cursor]
                || state->entries[cursor].hash_bucket != index
            ) {
                return false;
            }
            seen_hash[cursor] = true;
            ++hash_count;
            other = state->entries[cursor].hash_next;
            while (other != DS_INDEX_NONE) {
                if (
                    other >= MICROS_DS_ENTRY_CAPACITY
                    || (
                        state->entries[other].key_length
                            == state->entries[cursor].key_length
                        && ds_bytes_equal(
                            state->entries[other].key,
                            state->entries[cursor].key,
                            state->entries[cursor].key_length
                        )
                    )
                ) {
                    return false;
                }
                other = state->entries[other].hash_next;
            }
            cursor = state->entries[cursor].hash_next;
        }
    }
    if (hash_count != active_count) {
        return false;
    }

    for (index = 0; index < MICROS_PROCESS_CAPACITY; ++index) {
        uint16_t prev = DS_INDEX_NONE;

        cursor = state->owner_heads[index];
        while (cursor != DS_INDEX_NONE) {
            const struct micros_ds_entry *entry;

            if (
                cursor >= MICROS_DS_ENTRY_CAPACITY
                || !state->entries[cursor].active
                || seen_owner[cursor]
            ) {
                return false;
            }
            entry = &state->entries[cursor];
            if (
                ds_endpoint_slot(entry->owner) != index
                || entry->owner_prev != prev
            ) {
                return false;
            }
            seen_owner[cursor] = true;
            ++owner_count;
            prev = cursor;
            cursor = entry->owner_next;
        }
    }
    return owner_count == active_count;
}

static bool validate_subscribers(const struct micros_ds_state *state)
{
    bool seen[MICROS_DS_SUBSCRIBER_CAPACITY];
    uint16_t active_slots = 0;
    size_t index;

    if (state->active_subscriber_count > MICROS_DS_SUBSCRIBER_CAPACITY) {
        return false;
    }
    ds_clear_bytes(seen, sizeof(seen));

    for (index = 0; index < state->active_subscriber_count; ++index) {
        uint16_t slot = state->active_subscribers[index];
        const struct micros_ds_subscriber *sub;
        uint16_t sub_count = 0;
        size_t s;
        uint16_t pos;

        if (slot >= MICROS_DS_SUBSCRIBER_CAPACITY || seen[slot]) {
            return false;
        }
        seen[slot] = true;
        sub = &state->subscribers[slot];
        if (
            !sub->active
            || sub->active_position != index
            || !ds_endpoint_is_canonical(sub->endpoint)
            || sub->endpoint == state->self_endpoint
            || sub->subscription_count == 0
            || sub->subscription_count > MICROS_DS_SUBSCRIPTIONS_PER_CLIENT
            || sub->event_head >= MICROS_DS_SUBSCRIBER_EVENT_CAPACITY
            || sub->event_count > MICROS_DS_SUBSCRIBER_EVENT_CAPACITY
        ) {
            return false;
        }
        for (pos = 0; pos < index; ++pos) {
            if (
                state->subscribers[state->active_subscribers[pos]].endpoint
                == sub->endpoint
            ) {
                return false;
            }
        }
        for (s = 0; s < MICROS_DS_SUBSCRIPTIONS_PER_CLIENT; ++s) {
            const struct micros_ds_subscription *item =
                &sub->subscriptions[s];

            if (!item->active) {
                continue;
            }
            if (
                item->pattern_length > MICROS_DS_KEY_MAX
                || (!item->prefix && item->pattern_length == 0)
                || (item->flags & ~MICROS_DS_SUB_FLAG_MASK) != 0
                || item->generation == 0
                || item->generation > DS_SUB_GENERATION_MAX
                || item->subscription_id
                    != ((item->generation << 8) | (uint32_t)s)
            ) {
                return false;
            }
            ++sub_count;
        }
        if (sub_count != sub->subscription_count) {
            return false;
        }
        for (s = 0; s < sub->event_count; ++s) {
            uint16_t ev_index = (uint16_t)(
                (sub->event_head + s) % MICROS_DS_SUBSCRIBER_EVENT_CAPACITY
            );
            const struct micros_ds_event *ev = &sub->events[ev_index];

            if (
                !ds_key_is_valid(ev->key, ev->key_length)
                || ev->event_kind < MICROS_DS_EVENT_PUBLISHED
                || ev->event_kind > MICROS_DS_EVENT_UNPUBLISHED
                || ev->revision == 0
                || ev->revision >= state->next_revision
            ) {
                return false;
            }
        }
    }
    for (
        index = state->active_subscriber_count;
        index < MICROS_DS_SUBSCRIBER_CAPACITY;
        ++index
    ) {
        if (state->active_subscribers[index] != DS_INDEX_NONE) {
            return false;
        }
    }
    for (index = 0; index < MICROS_DS_SUBSCRIBER_CAPACITY; ++index) {
        if (state->subscribers[index].active) {
            if (!seen[index]) {
                return false;
            }
            ++active_slots;
        }
    }
    return active_slots == state->active_subscriber_count;
}

enum micros_ds_model_error micros_ds_validate(
    const struct micros_ds_state *state
)
{
    if (state == NULL) {
        return MICROS_DS_MODEL_ERROR_ARGUMENT;
    }
    if (state->initialization_magic != DS_STATE_MAGIC) {
        return MICROS_DS_MODEL_ERROR_STATE;
    }
    if (
        !ds_endpoint_is_canonical(state->self_endpoint)
        || !ds_endpoint_is_canonical(state->controller_endpoint)
        || state->self_endpoint == state->controller_endpoint
        || state->next_revision == 0
        || state->next_subscription_generation == 0
        || state->next_subscription_generation > DS_SUB_GENERATION_MAX
        || !validate_entries_and_indexes(state)
        || !validate_subscribers(state)
    ) {
        return MICROS_DS_MODEL_ERROR_INVARIANT;
    }
    return MICROS_DS_MODEL_OK;
}

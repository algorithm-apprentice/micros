#include "servers/ds/ds_internal.h"

bool ds_entry_visible_to(
    const struct micros_ds_state *state,
    uint32_t entry_flags,
    micros_endpoint_t entry_owner,
    micros_endpoint_t viewer
)
{
    return (entry_flags & MICROS_DS_FLAG_PUBLIC) != 0
        || entry_owner == viewer
        || viewer == state->controller_endpoint;
}

bool ds_subscription_matches_key(
    const struct micros_ds_subscription *subscription,
    const uint8_t *key,
    uint8_t key_length
)
{
    if (!subscription->active) {
        return false;
    }
    if (subscription->prefix) {
        if (key_length < subscription->pattern_length) {
            return false;
        }
        return ds_bytes_equal(
            subscription->pattern,
            key,
            subscription->pattern_length
        );
    }
    return key_length == subscription->pattern_length
        && ds_bytes_equal(subscription->pattern, key, key_length);
}

static struct micros_ds_subscriber *find_subscriber(
    struct micros_ds_state *state,
    micros_endpoint_t endpoint
)
{
    uint16_t position;

    for (position = 0; position < state->active_subscriber_count; ++position) {
        uint16_t slot = state->active_subscribers[position];
        struct micros_ds_subscriber *subscriber = &state->subscribers[slot];

        if (subscriber->endpoint == endpoint) {
            return subscriber;
        }
    }
    return NULL;
}

static struct micros_ds_subscriber *allocate_subscriber(
    struct micros_ds_state *state,
    micros_endpoint_t endpoint
)
{
    uint16_t slot;

    if (state->active_subscriber_count >= MICROS_DS_SUBSCRIBER_CAPACITY) {
        return NULL;
    }
    for (slot = 0; slot < MICROS_DS_SUBSCRIBER_CAPACITY; ++slot) {
        if (!state->subscribers[slot].active) {
            struct micros_ds_subscriber *subscriber =
                &state->subscribers[slot];

            ds_clear_bytes(subscriber, sizeof(*subscriber));
            subscriber->active = true;
            subscriber->endpoint = endpoint;
            subscriber->active_position = state->active_subscriber_count;
            state->active_subscribers[state->active_subscriber_count] = slot;
            ++state->active_subscriber_count;
            return subscriber;
        }
    }
    return NULL;
}

static void release_subscriber(
    struct micros_ds_state *state,
    struct micros_ds_subscriber *subscriber
)
{
    uint16_t position = subscriber->active_position;
    uint16_t last_position = (uint16_t)(state->active_subscriber_count - 1);

    if (position != last_position) {
        uint16_t moved_slot = state->active_subscribers[last_position];

        state->active_subscribers[position] = moved_slot;
        state->subscribers[moved_slot].active_position = position;
    }
    state->active_subscribers[last_position] = DS_INDEX_NONE;
    --state->active_subscriber_count;
    ds_clear_bytes(subscriber, sizeof(*subscriber));
}

static bool subscriber_enqueue_event(
    struct micros_ds_subscriber *subscriber,
    const uint8_t *key,
    uint8_t key_length,
    uint32_t event_kind,
    uint32_t entry_type,
    micros_endpoint_t owner,
    uint64_t revision
)
{
    uint16_t offset;
    uint16_t tail;
    struct micros_ds_event *slot;

    for (offset = 0; offset < subscriber->event_count; ++offset) {
        uint16_t index = (uint16_t)(
            (subscriber->event_head + offset)
            % MICROS_DS_SUBSCRIBER_EVENT_CAPACITY
        );
        struct micros_ds_event *existing = &subscriber->events[index];

        if (
            existing->key_length == key_length
            && ds_bytes_equal(existing->key, key, key_length)
        ) {
            existing->event_kind = event_kind;
            existing->entry_type = entry_type;
            existing->owner = owner;
            existing->revision = revision;
            return true;
        }
    }
    if (subscriber->event_count >= MICROS_DS_SUBSCRIBER_EVENT_CAPACITY) {
        subscriber->overflow = true;
        return false;
    }
    tail = (uint16_t)(
        (subscriber->event_head + subscriber->event_count)
        % MICROS_DS_SUBSCRIBER_EVENT_CAPACITY
    );
    slot = &subscriber->events[tail];
    ds_clear_bytes(slot, sizeof(*slot));
    slot->key_length = key_length;
    slot->event_kind = event_kind;
    slot->entry_type = entry_type;
    slot->owner = owner;
    slot->revision = revision;
    ds_copy_bytes(slot->key, key, key_length);
    ++subscriber->event_count;
    return true;
}

enum micros_ds_model_error ds_subscribers_notify_change(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const uint8_t *key,
    uint8_t key_length,
    uint32_t old_type,
    uint32_t new_type,
    micros_endpoint_t old_owner,
    bool was_public,
    micros_endpoint_t new_owner,
    bool is_public,
    bool exists_now,
    uint32_t event_kind,
    uint64_t revision
)
{
    uint16_t position;

    for (position = 0; position < state->active_subscriber_count; ++position) {
        uint16_t slot = state->active_subscribers[position];
        struct micros_ds_subscriber *subscriber = &state->subscribers[slot];
        bool matched = false;
        bool want_notify = false;
        bool visible_before;
        bool visible_after;
        uint32_t delivered_kind;
        uint32_t delivered_type;
        micros_endpoint_t delivered_owner;
        size_t index;

        for (index = 0; index < MICROS_DS_SUBSCRIPTIONS_PER_CLIENT; ++index) {
            const struct micros_ds_subscription *sub =
                &subscriber->subscriptions[index];

            if (ds_subscription_matches_key(sub, key, key_length)) {
                matched = true;
                if ((sub->flags & MICROS_DS_SUB_NOTIFY) != 0) {
                    want_notify = true;
                }
            }
        }
        if (!matched) {
            continue;
        }
        visible_before = old_owner != MICROS_ENDPOINT_NONE
            && ds_entry_visible_to(
                state,
                was_public ? MICROS_DS_FLAG_PUBLIC : 0,
                old_owner,
                subscriber->endpoint
            );
        visible_after = exists_now
            && ds_entry_visible_to(
                state,
                is_public ? MICROS_DS_FLAG_PUBLIC : 0,
                new_owner,
                subscriber->endpoint
            );
        if (!visible_before && !visible_after) {
            continue;
        }
        if (visible_after) {
            delivered_kind = visible_before
                ? event_kind
                : MICROS_DS_EVENT_PUBLISHED;
            delivered_type = new_type;
            delivered_owner = new_owner;
        } else {
            delivered_kind = MICROS_DS_EVENT_UNPUBLISHED;
            delivered_type = old_type;
            delivered_owner = old_owner;
        }
        (void)subscriber_enqueue_event(
            subscriber,
            key,
            key_length,
            delivered_kind,
            delivered_type,
            delivered_owner,
            revision
        );
        if (
            want_notify
            && !subscriber->notified
            && io != NULL
            && io->notify != NULL
        ) {
            enum micros_ds_io_result notify_result =
                io->notify(io->context, subscriber->endpoint);

            if (notify_result == MICROS_DS_IO_INVARIANT) {
                return MICROS_DS_MODEL_ERROR_INVARIANT;
            }
            if (notify_result == MICROS_DS_IO_OK) {
                subscriber->notified = true;
            }
        }
    }
    return MICROS_DS_MODEL_OK;
}

uint32_t ds_subscriber_purge_endpoint(
    struct micros_ds_state *state,
    micros_endpoint_t endpoint
)
{
    struct micros_ds_subscriber *subscriber = find_subscriber(state, endpoint);
    uint32_t removed;

    if (subscriber == NULL) {
        return 0;
    }
    removed = subscriber->subscription_count;
    release_subscriber(state, subscriber);
    return removed;
}

enum micros_ds_model_error ds_handle_subscribe(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const struct ds_request *request,
    struct ds_reply_fields *reply
)
{
    enum micros_ds_io_result io_result;
    bool prefix = false;
    uint8_t literal_length = 0;
    struct micros_ds_subscriber *subscriber;
    bool allocated_subscriber = false;
    struct micros_ds_subscription *chosen = NULL;
    size_t chosen_slot = 0;
    size_t index;
    uint32_t initial_queued = 0;

    ds_clear_bytes(state->scratch_key, sizeof(state->scratch_key));
    io_result = io->copy(
        io->context,
        MICROS_DS_COPY_FROM_CALLER,
        request->source,
        request->key_grant,
        state->scratch_key,
        request->key_length
    );
    if (io_result == MICROS_DS_IO_INVARIANT) {
        return MICROS_DS_MODEL_ERROR_INVARIANT;
    }
    if (io_result != MICROS_DS_IO_OK) {
        reply->result = MICROS_DS_RESULT_GRANT;
        return MICROS_DS_MODEL_OK;
    }
    if (
        !ds_pattern_is_valid(
            state->scratch_key,
            request->key_length,
            &prefix,
            &literal_length
        )
    ) {
        reply->result = MICROS_DS_RESULT_MALFORMED;
        return MICROS_DS_MODEL_OK;
    }

    subscriber = find_subscriber(state, request->source);
    if (subscriber != NULL) {
        for (index = 0; index < MICROS_DS_SUBSCRIPTIONS_PER_CLIENT; ++index) {
            const struct micros_ds_subscription *existing =
                &subscriber->subscriptions[index];

            if (
                existing->active
                && existing->prefix == prefix
                && existing->pattern_length == literal_length
                && ds_bytes_equal(
                    existing->pattern,
                    state->scratch_key,
                    literal_length
                )
            ) {
                reply->result = MICROS_DS_RESULT_EXISTS;
                return MICROS_DS_MODEL_OK;
            }
        }
        if (
            subscriber->subscription_count
            >= MICROS_DS_SUBSCRIPTIONS_PER_CLIENT
        ) {
            reply->result = MICROS_DS_RESULT_NO_SPACE;
            return MICROS_DS_MODEL_OK;
        }
    } else {
        subscriber = allocate_subscriber(state, request->source);
        if (subscriber == NULL) {
            reply->result = MICROS_DS_RESULT_NO_SPACE;
            return MICROS_DS_MODEL_OK;
        }
        allocated_subscriber = true;
    }

    for (index = 0; index < MICROS_DS_SUBSCRIPTIONS_PER_CLIENT; ++index) {
        if (!subscriber->subscriptions[index].active) {
            chosen = &subscriber->subscriptions[index];
            chosen_slot = index;
            break;
        }
    }
    if (chosen == NULL) {
        if (allocated_subscriber) {
            release_subscriber(state, subscriber);
        }
        return MICROS_DS_MODEL_ERROR_INVARIANT;
    }

    ds_clear_bytes(chosen, sizeof(*chosen));
    chosen->active = true;
    chosen->prefix = prefix;
    chosen->pattern_length = literal_length;
    chosen->flags = request->flags;
    chosen->generation = state->next_subscription_generation;
    state->next_subscription_generation =
        state->next_subscription_generation == DS_SUB_GENERATION_MAX
            ? 1
            : state->next_subscription_generation + 1;
    chosen->subscription_id =
        (chosen->generation << 8) | (uint32_t)chosen_slot;
    ds_copy_bytes(chosen->pattern, state->scratch_key, literal_length);
    ++subscriber->subscription_count;

    if ((request->flags & MICROS_DS_SUB_INITIAL) != 0) {
        if (!chosen->prefix) {
            uint16_t found = ds_lookup_entry(
                state,
                chosen->pattern,
                chosen->pattern_length,
                NULL
            );

            if (found != DS_INDEX_NONE) {
                const struct micros_ds_entry *entry = &state->entries[found];

                if (
                    ds_entry_visible_to(
                        state,
                        entry->flags,
                        entry->owner,
                        subscriber->endpoint
                    )
                    && subscriber_enqueue_event(
                        subscriber,
                        entry->key,
                        entry->key_length,
                        MICROS_DS_EVENT_PUBLISHED,
                        entry->type,
                        entry->owner,
                        entry->revision
                    )
                ) {
                    ++initial_queued;
                }
            }
        } else {
            for (index = 0; index < MICROS_DS_ENTRY_CAPACITY; ++index) {
                const struct micros_ds_entry *entry = &state->entries[index];

                if (
                    entry->active
                    && ds_entry_visible_to(
                        state,
                        entry->flags,
                        entry->owner,
                        subscriber->endpoint
                    )
                    && ds_subscription_matches_key(
                        chosen,
                        entry->key,
                        entry->key_length
                    )
                ) {
                    if (
                        subscriber_enqueue_event(
                            subscriber,
                            entry->key,
                            entry->key_length,
                            MICROS_DS_EVENT_PUBLISHED,
                            entry->type,
                            entry->owner,
                            entry->revision
                        )
                    ) {
                        ++initial_queued;
                    }
                }
            }
        }
    }

    reply->result = MICROS_DS_RESULT_OK;
    reply->aux0 = chosen->subscription_id;
    reply->aux1 = initial_queued;
    return MICROS_DS_MODEL_OK;
}

enum micros_ds_model_error ds_handle_unsubscribe(
    struct micros_ds_state *state,
    const struct ds_request *request,
    struct ds_reply_fields *reply
)
{
    struct micros_ds_subscriber *subscriber;
    uint32_t slot = request->subscription_id & UINT32_C(0xff);
    struct micros_ds_subscription *subscription;

    subscriber = find_subscriber(state, request->source);
    if (
        subscriber == NULL
        || slot >= MICROS_DS_SUBSCRIPTIONS_PER_CLIENT
    ) {
        reply->result = MICROS_DS_RESULT_NOT_FOUND;
        return MICROS_DS_MODEL_OK;
    }
    subscription = &subscriber->subscriptions[slot];
    if (
        !subscription->active
        || subscription->subscription_id != request->subscription_id
    ) {
        reply->result = MICROS_DS_RESULT_NOT_FOUND;
        return MICROS_DS_MODEL_OK;
    }
    ds_clear_bytes(subscription, sizeof(*subscription));
    --subscriber->subscription_count;
    if (subscriber->subscription_count == 0) {
        release_subscriber(state, subscriber);
    }
    reply->result = MICROS_DS_RESULT_OK;
    return MICROS_DS_MODEL_OK;
}

enum micros_ds_model_error ds_handle_check(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const struct ds_request *request,
    struct ds_reply_fields *reply
)
{
    struct micros_ds_subscriber *subscriber;
    struct micros_ds_event *head;
    enum micros_ds_io_result io_result;
    bool overflow;

    subscriber = find_subscriber(state, request->source);
    if (subscriber == NULL || subscriber->event_count == 0) {
        overflow = false;
        if (subscriber != NULL) {
            overflow = subscriber->overflow;
            subscriber->overflow = false;
            subscriber->notified = false;
        }
        reply->result = MICROS_DS_RESULT_EMPTY;
        reply->aux3 = overflow ? MICROS_DS_CHECK_FLAG_OVERFLOW : 0;
        return MICROS_DS_MODEL_OK;
    }

    head = &subscriber->events[subscriber->event_head];
    if (request->key_length < head->key_length) {
        reply->result = MICROS_DS_RESULT_TOO_BIG;
        reply->aux2 = head->key_length;
        return MICROS_DS_MODEL_OK;
    }
    io_result = io->copy(
        io->context,
        MICROS_DS_COPY_TO_CALLER,
        request->source,
        request->key_grant,
        head->key,
        head->key_length
    );
    if (io_result == MICROS_DS_IO_INVARIANT) {
        return MICROS_DS_MODEL_ERROR_INVARIANT;
    }
    if (io_result != MICROS_DS_IO_OK) {
        reply->result = MICROS_DS_RESULT_GRANT;
        return MICROS_DS_MODEL_OK;
    }

    reply->result = MICROS_DS_RESULT_OK;
    reply->aux0 = head->event_kind;
    reply->aux1 = head->entry_type;
    reply->aux2 = head->key_length;
    reply->owner = head->owner;
    reply->revision = head->revision;

    ds_clear_bytes(head, sizeof(*head));
    subscriber->event_head = (uint16_t)(
        (subscriber->event_head + 1) % MICROS_DS_SUBSCRIBER_EVENT_CAPACITY
    );
    --subscriber->event_count;
    overflow = subscriber->overflow;
    subscriber->overflow = false;
    if (subscriber->event_count == 0) {
        subscriber->notified = false;
    }
    reply->aux3 =
        ((uint32_t)subscriber->event_count & MICROS_DS_CHECK_REMAINING_MASK)
        | (overflow ? MICROS_DS_CHECK_FLAG_OVERFLOW : 0);
    return MICROS_DS_MODEL_OK;
}

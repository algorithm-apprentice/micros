#include "servers/ds/ds_internal.h"

enum micros_ds_model_error micros_ds_initialize(
    struct micros_ds_state *state,
    micros_endpoint_t self_endpoint,
    micros_endpoint_t controller_endpoint
)
{
    uint16_t index;

    if (
        state == NULL
        || !ds_endpoint_is_canonical(self_endpoint)
        || !ds_endpoint_is_canonical(controller_endpoint)
        || self_endpoint == controller_endpoint
    ) {
        return MICROS_DS_MODEL_ERROR_ARGUMENT;
    }
    ds_clear_bytes(state, sizeof(*state));
    state->initialization_magic = DS_STATE_MAGIC;
    state->self_endpoint = self_endpoint;
    state->controller_endpoint = controller_endpoint;
    state->next_revision = 1;
    state->next_subscription_generation = 1;
    state->free_entry_head = 0;

    for (index = 0; index < MICROS_DS_HASH_BUCKET_COUNT; ++index) {
        state->hash_buckets[index] = DS_INDEX_NONE;
    }
    for (index = 0; index < MICROS_PROCESS_CAPACITY; ++index) {
        state->owner_heads[index] = DS_INDEX_NONE;
    }
    for (index = 0; index < MICROS_DS_SUBSCRIBER_CAPACITY; ++index) {
        state->active_subscribers[index] = DS_INDEX_NONE;
    }
    for (index = 0; index < MICROS_DS_ENTRY_CAPACITY; ++index) {
        state->entries[index].hash_bucket = DS_INDEX_NONE;
        state->entries[index].hash_next = DS_INDEX_NONE;
        state->entries[index].owner_prev = DS_INDEX_NONE;
        state->entries[index].owner_next = DS_INDEX_NONE;
        state->entries[index].free_next =
            index + 1 < MICROS_DS_ENTRY_CAPACITY
                ? (uint16_t)(index + 1)
                : DS_INDEX_NONE;
    }
    return MICROS_DS_MODEL_OK;
}

uint16_t ds_lookup_entry(
    const struct micros_ds_state *state,
    const uint8_t *key,
    uint8_t key_length,
    uint16_t *bucket_out
)
{
    uint16_t bucket = ds_hash_key(key, key_length);
    uint16_t cursor = state->hash_buckets[bucket];

    if (bucket_out != NULL) {
        *bucket_out = bucket;
    }
    while (cursor != DS_INDEX_NONE) {
        const struct micros_ds_entry *entry = &state->entries[cursor];

        if (
            entry->key_length == key_length
            && ds_bytes_equal(entry->key, key, key_length)
        ) {
            return cursor;
        }
        cursor = entry->hash_next;
    }
    return DS_INDEX_NONE;
}

static void owner_list_insert(
    struct micros_ds_state *state,
    uint16_t entry_index,
    micros_endpoint_t owner
)
{
    uint16_t slot = ds_endpoint_slot(owner);
    uint16_t old_head = state->owner_heads[slot];
    struct micros_ds_entry *entry = &state->entries[entry_index];

    entry->owner_prev = DS_INDEX_NONE;
    entry->owner_next = old_head;
    if (old_head != DS_INDEX_NONE) {
        state->entries[old_head].owner_prev = entry_index;
    }
    state->owner_heads[slot] = entry_index;
}

static void owner_list_unlink(
    struct micros_ds_state *state,
    uint16_t entry_index
)
{
    struct micros_ds_entry *entry = &state->entries[entry_index];
    uint16_t slot = ds_endpoint_slot(entry->owner);

    if (entry->owner_prev != DS_INDEX_NONE) {
        state->entries[entry->owner_prev].owner_next = entry->owner_next;
    } else {
        state->owner_heads[slot] = entry->owner_next;
    }
    if (entry->owner_next != DS_INDEX_NONE) {
        state->entries[entry->owner_next].owner_prev = entry->owner_prev;
    }
    entry->owner_prev = DS_INDEX_NONE;
    entry->owner_next = DS_INDEX_NONE;
}

static void hash_bucket_unlink(
    struct micros_ds_state *state,
    uint16_t entry_index
)
{
    struct micros_ds_entry *entry = &state->entries[entry_index];
    uint16_t bucket = entry->hash_bucket;
    uint16_t *link = &state->hash_buckets[bucket];

    while (*link != DS_INDEX_NONE) {
        if (*link == entry_index) {
            *link = entry->hash_next;
            entry->hash_next = DS_INDEX_NONE;
            entry->hash_bucket = DS_INDEX_NONE;
            return;
        }
        link = &state->entries[*link].hash_next;
    }
}

static void release_entry(
    struct micros_ds_state *state,
    uint16_t entry_index
)
{
    struct micros_ds_entry *entry = &state->entries[entry_index];

    hash_bucket_unlink(state, entry_index);
    owner_list_unlink(state, entry_index);
    ds_clear_bytes(entry, sizeof(*entry));
    entry->hash_bucket = DS_INDEX_NONE;
    entry->hash_next = DS_INDEX_NONE;
    entry->owner_prev = DS_INDEX_NONE;
    entry->owner_next = DS_INDEX_NONE;
    entry->free_next = state->free_entry_head;
    state->free_entry_head = entry_index;
    --state->active_entry_count;
}

static enum micros_ds_model_error copy_key_from_caller(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const struct ds_request *request,
    enum micros_ds_result *rejection
)
{
    enum micros_ds_io_result io_result;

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
        *rejection = MICROS_DS_RESULT_GRANT;
        return MICROS_DS_MODEL_OK;
    }
    if (!ds_key_is_valid(state->scratch_key, request->key_length)) {
        *rejection = MICROS_DS_RESULT_MALFORMED;
        return MICROS_DS_MODEL_OK;
    }
    *rejection = MICROS_DS_RESULT_OK;
    return MICROS_DS_MODEL_OK;
}

static enum micros_ds_model_error handle_publish(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const struct ds_request *request,
    struct ds_reply_fields *reply
)
{
    enum micros_ds_model_error error;
    enum micros_ds_result key_status = MICROS_DS_RESULT_OK;
    bool replace_owner = (request->flags & MICROS_DS_FLAG_REPLACE_OWNER) != 0;
    bool overwrite = (request->flags & MICROS_DS_FLAG_OVERWRITE) != 0;
    micros_endpoint_t new_owner;
    uint16_t bucket = 0;
    uint16_t existing_index;
    struct micros_ds_entry *entry;
    micros_endpoint_t old_owner = MICROS_ENDPOINT_NONE;
    uint32_t old_type = MICROS_DS_TYPE_NONE;
    bool was_public = false;
    bool is_public = (request->flags & MICROS_DS_FLAG_PUBLIC) != 0;
    uint32_t event_kind;

    if (replace_owner) {
        if (request->source != state->controller_endpoint) {
            reply->result = MICROS_DS_RESULT_ACCESS;
            return MICROS_DS_MODEL_OK;
        }
        if (request->target_owner == state->self_endpoint) {
            reply->result = MICROS_DS_RESULT_MALFORMED;
            return MICROS_DS_MODEL_OK;
        }
        new_owner = request->target_owner;
    } else {
        new_owner = request->source;
    }

    error = copy_key_from_caller(state, io, request, &key_status);
    if (error != MICROS_DS_MODEL_OK || key_status != MICROS_DS_RESULT_OK) {
        reply->result = key_status;
        return error;
    }

    existing_index = ds_lookup_entry(
        state,
        state->scratch_key,
        (uint8_t)request->key_length,
        &bucket
    );
    if (existing_index != DS_INDEX_NONE) {
        entry = &state->entries[existing_index];
        if (!replace_owner) {
            if (entry->owner != request->source) {
                reply->result = MICROS_DS_RESULT_ACCESS;
                return MICROS_DS_MODEL_OK;
            }
            if (!overwrite) {
                reply->result = MICROS_DS_RESULT_EXISTS;
                return MICROS_DS_MODEL_OK;
            }
        }
    } else if (state->free_entry_head == DS_INDEX_NONE) {
        reply->result = MICROS_DS_RESULT_NO_SPACE;
        return MICROS_DS_MODEL_OK;
    }

    if (request->entry_type == MICROS_DS_TYPE_MEM) {
        enum micros_ds_io_result io_result;

        ds_clear_bytes(state->scratch_value, sizeof(state->scratch_value));
        io_result = io->copy(
            io->context,
            MICROS_DS_COPY_FROM_CALLER,
            request->source,
            request->value_grant,
            state->scratch_value,
            request->value_length
        );
        if (io_result == MICROS_DS_IO_INVARIANT) {
            return MICROS_DS_MODEL_ERROR_INVARIANT;
        }
        if (io_result != MICROS_DS_IO_OK) {
            reply->result = MICROS_DS_RESULT_GRANT;
            return MICROS_DS_MODEL_OK;
        }
    }

    if (state->next_revision == UINT64_MAX) {
        return MICROS_DS_MODEL_ERROR_INVARIANT;
    }
    if (existing_index == DS_INDEX_NONE) {
        uint16_t allocated = state->free_entry_head;

        entry = &state->entries[allocated];
        state->free_entry_head = entry->free_next;
        ds_clear_bytes(entry, sizeof(*entry));
        entry->active = true;
        entry->key_length = (uint8_t)request->key_length;
        ds_copy_bytes(entry->key, state->scratch_key, request->key_length);
        entry->owner = new_owner;
        entry->hash_bucket = bucket;
        entry->hash_next = state->hash_buckets[bucket];
        state->hash_buckets[bucket] = allocated;
        entry->free_next = DS_INDEX_NONE;
        owner_list_insert(state, allocated, new_owner);
        ++state->active_entry_count;
        event_kind = MICROS_DS_EVENT_PUBLISHED;
    } else {
        entry = &state->entries[existing_index];
        old_owner = entry->owner;
        old_type = entry->type;
        was_public = (entry->flags & MICROS_DS_FLAG_PUBLIC) != 0;
        if (old_owner != new_owner) {
            owner_list_unlink(state, existing_index);
            entry->owner = new_owner;
            owner_list_insert(state, existing_index, new_owner);
            event_kind = MICROS_DS_EVENT_OWNER_REPLACED;
        } else {
            event_kind = MICROS_DS_EVENT_UPDATED;
        }
    }

    entry->type = request->entry_type;
    entry->flags = request->flags & MICROS_DS_STORED_FLAG_MASK;
    entry->revision = state->next_revision++;
    if (request->entry_type == MICROS_DS_TYPE_MEM) {
        entry->scalar_value = 0;
        entry->value_length = (uint16_t)request->value_length;
        ds_clear_bytes(entry->value, sizeof(entry->value));
        ds_copy_bytes(entry->value, state->scratch_value, request->value_length);
    } else {
        entry->scalar_value = request->scalar_value;
        entry->value_length = 0;
        ds_clear_bytes(entry->value, sizeof(entry->value));
    }

    error = ds_subscribers_notify_change(
        state,
        io,
        entry->key,
        entry->key_length,
        old_type,
        entry->type,
        old_owner,
        was_public,
        entry->owner,
        is_public,
        true,
        event_kind,
        entry->revision
    );
    if (error != MICROS_DS_MODEL_OK) {
        return error;
    }

    reply->result = MICROS_DS_RESULT_OK;
    reply->aux0 = entry->type;
    reply->aux1 = entry->flags;
    reply->owner = entry->owner;
    reply->revision = entry->revision;
    return MICROS_DS_MODEL_OK;
}

static enum micros_ds_model_error handle_retrieve(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const struct ds_request *request,
    struct ds_reply_fields *reply
)
{
    enum micros_ds_model_error error;
    enum micros_ds_result key_status = MICROS_DS_RESULT_OK;
    uint16_t entry_index;
    struct micros_ds_entry *entry;

    error = copy_key_from_caller(state, io, request, &key_status);
    if (error != MICROS_DS_MODEL_OK || key_status != MICROS_DS_RESULT_OK) {
        reply->result = key_status;
        return error;
    }

    entry_index = ds_lookup_entry(
        state,
        state->scratch_key,
        (uint8_t)request->key_length,
        NULL
    );
    if (entry_index == DS_INDEX_NONE) {
        reply->result = MICROS_DS_RESULT_NOT_FOUND;
        return MICROS_DS_MODEL_OK;
    }
    entry = &state->entries[entry_index];
    if (
        !ds_entry_visible_to(
            state,
            entry->flags,
            entry->owner,
            request->source
        )
    ) {
        reply->result = MICROS_DS_RESULT_ACCESS;
        return MICROS_DS_MODEL_OK;
    }

    if (entry->type == MICROS_DS_TYPE_MEM) {
        enum micros_ds_io_result io_result;

        if (
            request->value_grant == MICROS_GRANT_NONE
            || request->value_length < entry->value_length
        ) {
            reply->result = MICROS_DS_RESULT_TOO_BIG;
            reply->aux0 = entry->type;
            reply->aux1 = entry->flags;
            reply->aux2 = entry->value_length;
            reply->owner = entry->owner;
            reply->revision = entry->revision;
            return MICROS_DS_MODEL_OK;
        }
        io_result = io->copy(
            io->context,
            MICROS_DS_COPY_TO_CALLER,
            request->source,
            request->value_grant,
            entry->value,
            entry->value_length
        );
        if (io_result == MICROS_DS_IO_INVARIANT) {
            return MICROS_DS_MODEL_ERROR_INVARIANT;
        }
        if (io_result != MICROS_DS_IO_OK) {
            reply->result = MICROS_DS_RESULT_GRANT;
            return MICROS_DS_MODEL_OK;
        }
    }

    reply->result = MICROS_DS_RESULT_OK;
    reply->aux0 = entry->type;
    reply->aux1 = entry->flags;
    reply->aux2 = entry->value_length;
    reply->owner = entry->owner;
    reply->revision = entry->revision;
    reply->scalar_value = entry->scalar_value;
    return MICROS_DS_MODEL_OK;
}

static enum micros_ds_model_error handle_unpublish(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const struct ds_request *request,
    struct ds_reply_fields *reply
)
{
    enum micros_ds_model_error error;
    enum micros_ds_result key_status = MICROS_DS_RESULT_OK;
    bool replace_owner = (request->flags & MICROS_DS_FLAG_REPLACE_OWNER) != 0;
    uint16_t entry_index;
    struct micros_ds_entry *entry;
    uint8_t key_copy[MICROS_DS_KEY_BUFFER_SIZE];
    uint8_t key_length;
    uint32_t entry_type;
    micros_endpoint_t old_owner;
    bool was_public;
    uint64_t revision;

    if (replace_owner && request->source != state->controller_endpoint) {
        reply->result = MICROS_DS_RESULT_ACCESS;
        return MICROS_DS_MODEL_OK;
    }

    error = copy_key_from_caller(state, io, request, &key_status);
    if (error != MICROS_DS_MODEL_OK || key_status != MICROS_DS_RESULT_OK) {
        reply->result = key_status;
        return error;
    }

    entry_index = ds_lookup_entry(
        state,
        state->scratch_key,
        (uint8_t)request->key_length,
        NULL
    );
    if (entry_index == DS_INDEX_NONE) {
        reply->result = MICROS_DS_RESULT_NOT_FOUND;
        return MICROS_DS_MODEL_OK;
    }
    entry = &state->entries[entry_index];
    if (!replace_owner && entry->owner != request->source) {
        reply->result = MICROS_DS_RESULT_ACCESS;
        return MICROS_DS_MODEL_OK;
    }

    if (state->next_revision == UINT64_MAX) {
        return MICROS_DS_MODEL_ERROR_INVARIANT;
    }
    key_length = entry->key_length;
    ds_clear_bytes(key_copy, sizeof(key_copy));
    ds_copy_bytes(key_copy, entry->key, key_length);
    entry_type = entry->type;
    old_owner = entry->owner;
    was_public = (entry->flags & MICROS_DS_FLAG_PUBLIC) != 0;
    revision = state->next_revision++;

    release_entry(state, entry_index);
    error = ds_subscribers_notify_change(
        state,
        io,
        key_copy,
        key_length,
        entry_type,
        MICROS_DS_TYPE_NONE,
        old_owner,
        was_public,
        MICROS_ENDPOINT_NONE,
        false,
        false,
        MICROS_DS_EVENT_UNPUBLISHED,
        revision
    );
    if (error != MICROS_DS_MODEL_OK) {
        return error;
    }

    reply->result = MICROS_DS_RESULT_OK;
    reply->revision = revision;
    return MICROS_DS_MODEL_OK;
}

static enum micros_ds_model_error handle_purge_owner(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const struct ds_request *request,
    struct ds_reply_fields *reply
)
{
    uint16_t slot;
    uint16_t cursor;
    uint32_t removed_entries = 0;
    uint32_t removed_subscriptions;
    uint64_t purge_revision = 0;

    if (request->target_owner == state->self_endpoint) {
        reply->result = MICROS_DS_RESULT_MALFORMED;
        return MICROS_DS_MODEL_OK;
    }
    if (
        request->source != request->target_owner
        && request->source != state->controller_endpoint
    ) {
        reply->result = MICROS_DS_RESULT_ACCESS;
        return MICROS_DS_MODEL_OK;
    }
    if (state->next_revision == UINT64_MAX) {
        return MICROS_DS_MODEL_ERROR_INVARIANT;
    }

    removed_subscriptions = ds_subscriber_purge_endpoint(
        state,
        request->target_owner
    );

    slot = ds_endpoint_slot(request->target_owner);
    cursor = state->owner_heads[slot];
    while (cursor != DS_INDEX_NONE) {
        struct micros_ds_entry *entry = &state->entries[cursor];
        uint16_t next = entry->owner_next;

        if (entry->owner == request->target_owner) {
            uint8_t key_copy[MICROS_DS_KEY_BUFFER_SIZE];
            uint8_t key_length = entry->key_length;
            uint32_t entry_type = entry->type;
            bool was_public = (entry->flags & MICROS_DS_FLAG_PUBLIC) != 0;
            enum micros_ds_model_error notify_error;

            if (purge_revision == 0) {
                purge_revision = state->next_revision++;
            }
            ds_clear_bytes(key_copy, sizeof(key_copy));
            ds_copy_bytes(key_copy, entry->key, key_length);
            release_entry(state, cursor);
            ++removed_entries;
            notify_error = ds_subscribers_notify_change(
                state,
                io,
                key_copy,
                key_length,
                entry_type,
                MICROS_DS_TYPE_NONE,
                request->target_owner,
                was_public,
                MICROS_ENDPOINT_NONE,
                false,
                false,
                MICROS_DS_EVENT_UNPUBLISHED,
                purge_revision
            );
            if (notify_error != MICROS_DS_MODEL_OK) {
                return notify_error;
            }
        }
        cursor = next;
    }

    reply->result = MICROS_DS_RESULT_OK;
    reply->aux0 = removed_entries;
    reply->aux1 = removed_subscriptions;
    reply->revision = purge_revision;
    return MICROS_DS_MODEL_OK;
}

enum micros_ds_model_error micros_ds_handle_message(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *reply
)
{
    struct ds_request decoded;
    struct ds_reply_fields fields;
    enum micros_ds_result rejection = MICROS_DS_RESULT_OK;
    enum micros_ds_model_error error = MICROS_DS_MODEL_OK;

    if (
        state == NULL
        || io == NULL
        || io->copy == NULL
        || request == NULL
        || reply == NULL
    ) {
        return MICROS_DS_MODEL_ERROR_ARGUMENT;
    }
    if (state->initialization_magic != DS_STATE_MAGIC) {
        return MICROS_DS_MODEL_ERROR_STATE;
    }

    ds_clear_bytes(&fields, sizeof(fields));
    fields.request_type = request->type;

    if (
        !ds_endpoint_is_canonical(request->source)
        || request->source == state->self_endpoint
    ) {
        fields.result = MICROS_DS_RESULT_CALLER;
        ds_encode_reply(state->self_endpoint, &fields, reply);
        return MICROS_DS_MODEL_OK;
    }

    if (!ds_decode_request(request, &decoded, &rejection)) {
        fields.result = rejection;
        ds_encode_reply(state->self_endpoint, &fields, reply);
        return MICROS_DS_MODEL_OK;
    }

    switch (decoded.type) {
    case MICROS_DS_MESSAGE_PUBLISH:
        error = handle_publish(state, io, &decoded, &fields);
        break;
    case MICROS_DS_MESSAGE_RETRIEVE:
        error = handle_retrieve(state, io, &decoded, &fields);
        break;
    case MICROS_DS_MESSAGE_UNPUBLISH:
        error = handle_unpublish(state, io, &decoded, &fields);
        break;
    case MICROS_DS_MESSAGE_SUBSCRIBE:
        error = ds_handle_subscribe(state, io, &decoded, &fields);
        break;
    case MICROS_DS_MESSAGE_UNSUBSCRIBE:
        error = ds_handle_unsubscribe(state, &decoded, &fields);
        break;
    case MICROS_DS_MESSAGE_CHECK:
        error = ds_handle_check(state, io, &decoded, &fields);
        break;
    case MICROS_DS_MESSAGE_PURGE_OWNER:
        error = handle_purge_owner(state, io, &decoded, &fields);
        break;
    default:
        return MICROS_DS_MODEL_ERROR_INVARIANT;
    }
    if (error != MICROS_DS_MODEL_OK) {
        return error;
    }
    ds_clear_bytes(state->scratch_key, sizeof(state->scratch_key));
    ds_clear_bytes(state->scratch_value, sizeof(state->scratch_value));
    ds_encode_reply(state->self_endpoint, &fields, reply);
    return MICROS_DS_MODEL_OK;
}

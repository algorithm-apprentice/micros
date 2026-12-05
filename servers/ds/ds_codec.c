#include "servers/ds/ds_internal.h"

void ds_clear_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t index;

    for (index = 0; index < size; ++index) {
        bytes[index] = 0;
    }
}

void ds_copy_bytes(void *destination, const void *source, size_t size)
{
    uint8_t *dst = destination;
    const uint8_t *src = source;
    size_t index;

    for (index = 0; index < size; ++index) {
        dst[index] = src[index];
    }
}

bool ds_bytes_equal(const uint8_t *left, const uint8_t *right, size_t size)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (left[index] != right[index]) {
            return false;
        }
    }
    return true;
}

bool ds_bytes_are_zero(const uint8_t *bytes, size_t size)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
    }
    return true;
}

uint32_t ds_read_u32_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

uint64_t ds_read_u64_le(const uint8_t *bytes)
{
    return (uint64_t)ds_read_u32_le(bytes)
        | ((uint64_t)ds_read_u32_le(bytes + 4) << 32);
}

void ds_write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

void ds_write_u64_le(uint8_t *bytes, uint64_t value)
{
    ds_write_u32_le(bytes, (uint32_t)value);
    ds_write_u32_le(bytes + 4, (uint32_t)(value >> 32));
}

bool ds_endpoint_is_canonical(micros_endpoint_t endpoint)
{
    const uint32_t slot_mask =
        (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;
    uint32_t generation;

    if (
        endpoint == MICROS_ENDPOINT_NONE
        || endpoint == MICROS_ENDPOINT_ANY
        || (endpoint & slot_mask) >= MICROS_PROCESS_CAPACITY
    ) {
        return false;
    }
    generation = endpoint >> MICROS_ENDPOINT_SLOT_BITS;
    return generation != 0 && generation <= MICROS_ENDPOINT_GENERATION_MAX;
}

uint16_t ds_endpoint_slot(micros_endpoint_t endpoint)
{
    const uint32_t slot_mask =
        (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;

    return (uint16_t)(endpoint & slot_mask);
}

static bool key_byte_is_valid(uint8_t byte)
{
    return (byte >= (uint8_t)'a' && byte <= (uint8_t)'z')
        || (byte >= (uint8_t)'A' && byte <= (uint8_t)'Z')
        || (byte >= (uint8_t)'0' && byte <= (uint8_t)'9')
        || byte == (uint8_t)'.'
        || byte == (uint8_t)'_'
        || byte == (uint8_t)'-';
}

bool ds_key_is_valid(const uint8_t *key, size_t length)
{
    size_t index;

    if (key == NULL || length == 0 || length > MICROS_DS_KEY_MAX) {
        return false;
    }
    for (index = 0; index < length; ++index) {
        if (!key_byte_is_valid(key[index])) {
            return false;
        }
    }
    return true;
}

bool ds_pattern_is_valid(
    const uint8_t *pattern,
    size_t length,
    bool *prefix,
    uint8_t *literal_length
)
{
    size_t check_length;
    size_t index;

    if (
        pattern == NULL
        || prefix == NULL
        || literal_length == NULL
        || length == 0
        || length > MICROS_DS_KEY_MAX
    ) {
        return false;
    }
    if (pattern[length - 1] == (uint8_t)'*') {
        *prefix = true;
        check_length = length - 1;
    } else {
        *prefix = false;
        check_length = length;
    }
    for (index = 0; index < check_length; ++index) {
        if (!key_byte_is_valid(pattern[index])) {
            return false;
        }
    }
    *literal_length = (uint8_t)check_length;
    return true;
}

uint16_t ds_hash_key(const uint8_t *key, size_t length)
{
    uint64_t hash = DS_FNV_OFFSET;
    size_t index;

    for (index = 0; index < length; ++index) {
        hash ^= (uint64_t)key[index];
        hash *= DS_FNV_PRIME;
    }
    return (uint16_t)(hash & (MICROS_DS_HASH_BUCKET_COUNT - 1));
}

static bool decode_publish(
    const struct micros_ipc_message *message,
    struct ds_request *request
)
{
    request->entry_type = ds_read_u32_le(&message->payload[4]);
    request->flags = ds_read_u32_le(&message->payload[8]);
    request->key_grant = ds_read_u32_le(&message->payload[12]);
    request->key_length = ds_read_u32_le(&message->payload[16]);
    request->value_grant = ds_read_u32_le(&message->payload[20]);
    request->value_length = ds_read_u32_le(&message->payload[24]);
    request->target_owner = ds_read_u32_le(&message->payload[28]);
    request->scalar_value = ds_read_u64_le(&message->payload[32]);

    if (
        !ds_bytes_are_zero(&message->payload[40], 8)
        || (request->flags & ~MICROS_DS_PUBLISH_FLAG_MASK) != 0
        || request->key_grant == MICROS_GRANT_NONE
        || request->key_length == 0
        || request->key_length > MICROS_DS_KEY_MAX
    ) {
        return false;
    }
    switch (request->entry_type) {
    case MICROS_DS_TYPE_ENDPOINT:
        if (
            request->value_grant != MICROS_GRANT_NONE
            || request->value_length != 0
            || request->scalar_value > UINT32_MAX
            || !ds_endpoint_is_canonical((uint32_t)request->scalar_value)
        ) {
            return false;
        }
        break;
    case MICROS_DS_TYPE_U32:
        if (
            request->value_grant != MICROS_GRANT_NONE
            || request->value_length != 0
            || request->scalar_value > UINT32_MAX
        ) {
            return false;
        }
        break;
    case MICROS_DS_TYPE_U64:
        if (
            request->value_grant != MICROS_GRANT_NONE
            || request->value_length != 0
        ) {
            return false;
        }
        break;
    case MICROS_DS_TYPE_MEM:
        if (
            request->value_grant == MICROS_GRANT_NONE
            || request->value_length == 0
            || request->value_length > MICROS_DS_VALUE_SIZE_MAX
            || request->scalar_value != 0
        ) {
            return false;
        }
        break;
    default:
        return false;
    }
    if ((request->flags & MICROS_DS_FLAG_REPLACE_OWNER) != 0) {
        if (!ds_endpoint_is_canonical(request->target_owner)) {
            return false;
        }
    } else if (
        request->target_owner != MICROS_ENDPOINT_NONE
        && request->target_owner != request->source
    ) {
        return false;
    }
    return true;
}

static bool decode_retrieve(
    const struct micros_ipc_message *message,
    struct ds_request *request
)
{
    request->flags = ds_read_u32_le(&message->payload[4]);
    request->key_grant = ds_read_u32_le(&message->payload[8]);
    request->key_length = ds_read_u32_le(&message->payload[12]);
    request->value_grant = ds_read_u32_le(&message->payload[16]);
    request->value_length = ds_read_u32_le(&message->payload[20]);

    if (
        request->flags != 0
        || request->key_grant == MICROS_GRANT_NONE
        || request->key_length == 0
        || request->key_length > MICROS_DS_KEY_MAX
        || !ds_bytes_are_zero(&message->payload[24], 24)
    ) {
        return false;
    }
    if (request->value_grant == MICROS_GRANT_NONE) {
        return request->value_length == 0;
    }
    return request->value_length != 0
        && request->value_length <= MICROS_DS_VALUE_SIZE_MAX;
}

static bool decode_unpublish(
    const struct micros_ipc_message *message,
    struct ds_request *request
)
{
    request->flags = ds_read_u32_le(&message->payload[4]);
    request->key_grant = ds_read_u32_le(&message->payload[8]);
    request->key_length = ds_read_u32_le(&message->payload[12]);

    return (request->flags & ~MICROS_DS_FLAG_REPLACE_OWNER) == 0
        && request->key_grant != MICROS_GRANT_NONE
        && request->key_length != 0
        && request->key_length <= MICROS_DS_KEY_MAX
        && ds_bytes_are_zero(&message->payload[16], 32);
}

static bool decode_subscribe(
    const struct micros_ipc_message *message,
    struct ds_request *request
)
{
    request->flags = ds_read_u32_le(&message->payload[4]);
    request->key_grant = ds_read_u32_le(&message->payload[8]);
    request->key_length = ds_read_u32_le(&message->payload[12]);

    return (request->flags & ~MICROS_DS_SUB_FLAG_MASK) == 0
        && request->key_grant != MICROS_GRANT_NONE
        && request->key_length != 0
        && request->key_length <= MICROS_DS_KEY_MAX
        && ds_bytes_are_zero(&message->payload[16], 32);
}

static bool decode_unsubscribe(
    const struct micros_ipc_message *message,
    struct ds_request *request
)
{
    request->flags = ds_read_u32_le(&message->payload[4]);
    request->subscription_id = ds_read_u32_le(&message->payload[8]);

    return request->flags == 0
        && request->subscription_id != 0
        && ds_bytes_are_zero(&message->payload[12], 36);
}

static bool decode_check(
    const struct micros_ipc_message *message,
    struct ds_request *request
)
{
    request->flags = ds_read_u32_le(&message->payload[4]);
    request->key_grant = ds_read_u32_le(&message->payload[8]);
    request->key_length = ds_read_u32_le(&message->payload[12]);

    return request->flags == 0
        && request->key_grant != MICROS_GRANT_NONE
        && request->key_length != 0
        && request->key_length <= MICROS_DS_KEY_BUFFER_SIZE
        && ds_bytes_are_zero(&message->payload[16], 32);
}

static bool decode_purge_owner(
    const struct micros_ipc_message *message,
    struct ds_request *request
)
{
    request->flags = ds_read_u32_le(&message->payload[4]);
    request->target_owner = ds_read_u32_le(&message->payload[8]);

    return request->flags == 0
        && ds_endpoint_is_canonical(request->target_owner)
        && ds_bytes_are_zero(&message->payload[12], 36);
}

bool ds_decode_request(
    const struct micros_ipc_message *message,
    struct ds_request *request,
    enum micros_ds_result *rejection
)
{
    uint32_t version;
    bool valid;

    ds_clear_bytes(request, sizeof(*request));
    request->type = message->type;
    request->source = message->source;

    switch (message->type) {
    case MICROS_DS_MESSAGE_PUBLISH:
    case MICROS_DS_MESSAGE_RETRIEVE:
    case MICROS_DS_MESSAGE_UNPUBLISH:
    case MICROS_DS_MESSAGE_SUBSCRIBE:
    case MICROS_DS_MESSAGE_UNSUBSCRIBE:
    case MICROS_DS_MESSAGE_CHECK:
    case MICROS_DS_MESSAGE_PURGE_OWNER:
        break;
    default:
        *rejection = MICROS_DS_RESULT_BAD_TYPE;
        return false;
    }

    version = ds_read_u32_le(&message->payload[0]);
    if (version != MICROS_DS_PROTOCOL_VERSION) {
        *rejection = MICROS_DS_RESULT_BAD_VERSION;
        return false;
    }

    switch (message->type) {
    case MICROS_DS_MESSAGE_PUBLISH:
        valid = decode_publish(message, request);
        break;
    case MICROS_DS_MESSAGE_RETRIEVE:
        valid = decode_retrieve(message, request);
        break;
    case MICROS_DS_MESSAGE_UNPUBLISH:
        valid = decode_unpublish(message, request);
        break;
    case MICROS_DS_MESSAGE_SUBSCRIBE:
        valid = decode_subscribe(message, request);
        break;
    case MICROS_DS_MESSAGE_UNSUBSCRIBE:
        valid = decode_unsubscribe(message, request);
        break;
    case MICROS_DS_MESSAGE_CHECK:
        valid = decode_check(message, request);
        break;
    case MICROS_DS_MESSAGE_PURGE_OWNER:
        valid = decode_purge_owner(message, request);
        break;
    default:
        valid = false;
        break;
    }

    if (!valid) {
        *rejection = MICROS_DS_RESULT_MALFORMED;
        return false;
    }
    return true;
}

void ds_encode_reply(
    micros_endpoint_t self_endpoint,
    const struct ds_reply_fields *fields,
    struct micros_ipc_message *reply
)
{
    ds_clear_bytes(reply, sizeof(*reply));
    reply->source = self_endpoint;
    reply->type = MICROS_DS_MESSAGE_RESULT;
    ds_write_u32_le(&reply->payload[0], MICROS_DS_PROTOCOL_VERSION);
    ds_write_u32_le(&reply->payload[4], fields->request_type);
    ds_write_u32_le(&reply->payload[8], (uint32_t)(int32_t)fields->result);
    ds_write_u32_le(&reply->payload[12], fields->aux0);
    ds_write_u32_le(&reply->payload[16], fields->aux1);
    ds_write_u32_le(&reply->payload[20], fields->aux2);
    ds_write_u32_le(&reply->payload[24], fields->owner);
    ds_write_u32_le(&reply->payload[28], fields->aux3);
    ds_write_u64_le(&reply->payload[32], fields->revision);
    ds_write_u64_le(&reply->payload[40], fields->scalar_value);
}

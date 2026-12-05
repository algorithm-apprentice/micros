#ifndef MICROS_SERVERS_DS_INTERNAL_H
#define MICROS_SERVERS_DS_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "servers/ds/ds_core.h"

#define DS_STATE_MAGIC UINT64_C(0x4d4943524f534453)
#define DS_INDEX_NONE UINT16_MAX
#define DS_FNV_OFFSET UINT64_C(14695981039346656037)
#define DS_FNV_PRIME UINT64_C(1099511628211)
#define DS_SUB_GENERATION_MAX UINT32_C(0x00ffffff)

struct ds_request {
    uint32_t type;
    micros_endpoint_t source;
    uint32_t entry_type;
    uint32_t flags;
    micros_grant_t key_grant;
    uint32_t key_length;
    micros_grant_t value_grant;
    uint32_t value_length;
    micros_endpoint_t target_owner;
    uint32_t subscription_id;
    uint64_t scalar_value;
};

struct ds_reply_fields {
    uint32_t request_type;
    enum micros_ds_result result;
    uint32_t aux0;
    uint32_t aux1;
    uint32_t aux2;
    micros_endpoint_t owner;
    uint32_t aux3;
    uint64_t revision;
    uint64_t scalar_value;
};

void ds_clear_bytes(void *storage, size_t size);
void ds_copy_bytes(void *destination, const void *source, size_t size);
bool ds_bytes_equal(const uint8_t *left, const uint8_t *right, size_t size);
bool ds_bytes_are_zero(const uint8_t *bytes, size_t size);

uint32_t ds_read_u32_le(const uint8_t *bytes);
uint64_t ds_read_u64_le(const uint8_t *bytes);
void ds_write_u32_le(uint8_t *bytes, uint32_t value);
void ds_write_u64_le(uint8_t *bytes, uint64_t value);

bool ds_endpoint_is_canonical(micros_endpoint_t endpoint);
uint16_t ds_endpoint_slot(micros_endpoint_t endpoint);
bool ds_key_is_valid(const uint8_t *key, size_t length);
bool ds_pattern_is_valid(
    const uint8_t *pattern,
    size_t length,
    bool *prefix,
    uint8_t *literal_length
);
uint16_t ds_hash_key(const uint8_t *key, size_t length);

bool ds_decode_request(
    const struct micros_ipc_message *message,
    struct ds_request *request,
    enum micros_ds_result *rejection
);
void ds_encode_reply(
    micros_endpoint_t self_endpoint,
    const struct ds_reply_fields *fields,
    struct micros_ipc_message *reply
);

bool ds_entry_visible_to(
    const struct micros_ds_state *state,
    uint32_t entry_flags,
    micros_endpoint_t entry_owner,
    micros_endpoint_t viewer
);

bool ds_subscription_matches_key(
    const struct micros_ds_subscription *subscription,
    const uint8_t *key,
    uint8_t key_length
);

uint16_t ds_lookup_entry(
    const struct micros_ds_state *state,
    const uint8_t *key,
    uint8_t key_length,
    uint16_t *bucket_out
);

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
);

uint32_t ds_subscriber_purge_endpoint(
    struct micros_ds_state *state,
    micros_endpoint_t endpoint
);

enum micros_ds_model_error ds_handle_subscribe(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const struct ds_request *request,
    struct ds_reply_fields *reply
);

enum micros_ds_model_error ds_handle_unsubscribe(
    struct micros_ds_state *state,
    const struct ds_request *request,
    struct ds_reply_fields *reply
);

enum micros_ds_model_error ds_handle_check(
    struct micros_ds_state *state,
    const struct micros_ds_io *io,
    const struct ds_request *request,
    struct ds_reply_fields *reply
);

#endif

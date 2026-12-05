#ifndef MICROS_TESTS_QEMU_DS_SERVICE_CLIENT_H
#define MICROS_TESTS_QEMU_DS_SERVICE_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/ds.h"
#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/runtime.h"

struct ds_test_client {
    micros_endpoint_t ds_endpoint;
    uint8_t key_page[MICROS_DS_KEY_BUFFER_SIZE];
    uint8_t value_page[MICROS_DS_VALUE_SIZE_MAX];
};

struct ds_test_reply {
    enum micros_ds_result result;
    uint32_t aux0;
    uint32_t aux1;
    uint32_t aux2;
    micros_endpoint_t owner;
    uint32_t aux3;
    uint64_t revision;
    uint64_t scalar_value;
};

void ds_test_clear(void *storage, size_t size);
void ds_test_copy(void *dst, const void *src, size_t size);
bool ds_test_bytes_equal(const uint8_t *a, const uint8_t *b, size_t size);
bool ds_test_bytes_zero(const uint8_t *bytes, size_t size);
size_t ds_test_strlen(const char *text);

uint32_t ds_test_read_u32(const uint8_t *bytes);
uint64_t ds_test_read_u64(const uint8_t *bytes);
void ds_test_write_u32(uint8_t *bytes, uint32_t value);
void ds_test_write_u64(uint8_t *bytes, uint64_t value);

bool ds_test_send_ready(uint32_t expected_service_id);

bool ds_test_publish(
    struct ds_test_client *client,
    const char *key,
    uint32_t entry_type,
    uint32_t flags,
    micros_endpoint_t target_owner,
    uint64_t scalar_value,
    const uint8_t *mem_value,
    size_t mem_length,
    struct ds_test_reply *reply
);

bool ds_test_retrieve(
    struct ds_test_client *client,
    const char *key,
    size_t value_capacity,
    struct ds_test_reply *reply
);

bool ds_test_unpublish(
    struct ds_test_client *client,
    const char *key,
    uint32_t flags,
    struct ds_test_reply *reply
);

bool ds_test_subscribe(
    struct ds_test_client *client,
    const char *pattern,
    uint32_t flags,
    struct ds_test_reply *reply
);

bool ds_test_unsubscribe(
    struct ds_test_client *client,
    uint32_t subscription_id,
    struct ds_test_reply *reply
);

bool ds_test_check(
    struct ds_test_client *client,
    size_t key_capacity,
    struct ds_test_reply *reply
);

bool ds_test_purge_owner(
    struct ds_test_client *client,
    micros_endpoint_t target_owner,
    struct ds_test_reply *reply
);

bool ds_test_wait_notify(struct ds_test_client *client);

#endif

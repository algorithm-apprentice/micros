#ifndef MICROS_LIB_APPLICATION_CLIENT_INTERNAL_H
#define MICROS_LIB_APPLICATION_CLIENT_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/runtime.h"

void application_client_clear(void *storage, size_t size);
void application_client_copy(
    void *destination,
    const void *source,
    size_t size
);
bool application_client_bytes_zero(
    const uint8_t *bytes,
    size_t size
);
uint32_t application_client_read_u32(const uint8_t *bytes);
uint64_t application_client_read_u64(const uint8_t *bytes);
void application_client_write_u32(uint8_t *bytes, uint32_t value);
void application_client_write_u64(uint8_t *bytes, uint64_t value);

static inline uint32_t application_client_payload_read_u32(
    const struct micros_ipc_message *message, size_t offset
)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#if defined(__has_builtin)
#if __has_builtin(__builtin_assume_aligned)
    if ((offset & 3U) == 0) {
        uint32_t value;

        __builtin_memcpy(
            &value, __builtin_assume_aligned(&message->payload[offset], 4), sizeof(value)
        );
        return value;
    }
#endif
#endif
#endif
    return application_client_read_u32(&message->payload[offset]);
}

static inline uint64_t application_client_payload_read_u64(
    const struct micros_ipc_message *message, size_t offset
)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#if defined(__has_builtin)
#if __has_builtin(__builtin_assume_aligned)
    if ((offset & 7U) == 0) {
        uint64_t value;

        __builtin_memcpy(
            &value, __builtin_assume_aligned(&message->payload[offset], 8), sizeof(value)
        );
        return value;
    }
#endif
#endif
#endif
    return application_client_read_u64(&message->payload[offset]);
}

static inline void application_client_payload_write_u32(
    struct micros_ipc_message *message, size_t offset, uint32_t value
)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#if defined(__has_builtin)
#if __has_builtin(__builtin_assume_aligned)
    if ((offset & 3U) == 0) {
        __builtin_memcpy(
            __builtin_assume_aligned(&message->payload[offset], 4), &value, sizeof(value)
        );
        return;
    }
#endif
#endif
#endif
    application_client_write_u32(&message->payload[offset], value);
}

static inline void application_client_payload_write_u64(
    struct micros_ipc_message *message, size_t offset, uint64_t value
)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#if defined(__has_builtin)
#if __has_builtin(__builtin_assume_aligned)
    if ((offset & 7U) == 0) {
        __builtin_memcpy(
            __builtin_assume_aligned(&message->payload[offset], 8), &value, sizeof(value)
        );
        return;
    }
#endif
#endif
#endif
    application_client_write_u64(&message->payload[offset], value);
}
bool application_client_string_size(
    const char *string,
    size_t maximum,
    size_t *size
);
static inline void application_client_pin_buffer(
    uintptr_t base,
    size_t length,
    uint32_t permissions
)
{
    size_t offset = 0U;

    if (base == 0U || length == 0U) {
        return;
    }
    while (offset < length) {
        volatile uint8_t *p = (volatile uint8_t *)(base + offset);

        if ((permissions & MICROS_GRANT_PERMISSION_WRITE) != 0U) {
            *p = *p;
        } else {
            (void)*p;
        }
        if (length - offset <= 4096U) {
            break;
        }
        offset += 4096U;
    }
    {
        volatile uint8_t *last = (volatile uint8_t *)(base + length - 1U);

        if ((permissions & MICROS_GRANT_PERMISSION_WRITE) != 0U) {
            *last = *last;
        } else {
            (void)*last;
        }
    }
}

micros_runtime_result_t application_client_runtime_call(
    micros_endpoint_t endpoint,
    struct micros_ipc_message *message
);
enum micros_application_client_error application_client_pm_call(
    struct micros_ipc_message *message
);
enum micros_application_client_error application_client_vfs_call(
    struct micros_ipc_message *message,
    uint32_t request_type,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error application_client_write_staged(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t page_offset,
    size_t count,
    struct micros_application_vfs_result *result
);

#endif

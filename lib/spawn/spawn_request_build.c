#include "lib/spawn/spawn_request.h"

#include <stdbool.h>

static void spawn_request_build_write_u16(
    uint8_t *bytes,
    uint16_t value
)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

static void spawn_request_build_write_u32(
    uint8_t *bytes,
    uint32_t value
)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void spawn_request_build_clear(
    uint8_t *bytes,
    size_t size
)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        bytes[index] = 0;
    }
}

static bool spawn_request_build_string_size(
    const char *string,
    bool require_nonempty,
    bool environment,
    uint16_t *size
)
{
    bool found_separator = false;
    size_t index;

    if (string == NULL || size == NULL) {
        return false;
    }
    for (index = 0; index < MICROS_SPAWN_STRING_SIZE_MAX; ++index) {
        uint8_t byte = (uint8_t)string[index];

        if (byte == 0) {
            if (
                (require_nonempty && index == 0)
                || (environment && !found_separator)
            ) {
                return false;
            }
            *size = (uint16_t)(index + 1);
            return true;
        }
        if (environment && !found_separator && byte == '=') {
            if (index == 0) {
                return false;
            }
            found_separator = true;
        }
    }
    return false;
}

static bool spawn_request_build_actions_valid(
    const struct micros_spawn_descriptor_action *actions,
    size_t count
)
{
    bool destinations[MICROS_SPAWN_DESCRIPTOR_CAPACITY] = {false};
    size_t index;

    if (
        count > MICROS_SPAWN_DESCRIPTOR_ACTION_CAPACITY
        || (count != 0 && actions == NULL)
    ) {
        return false;
    }
    for (index = 0; index < count; ++index) {
        const struct micros_spawn_descriptor_action *action =
            &actions[index];

        if (
            action->source >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
            || action->destination >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
            || action->operation != MICROS_SPAWN_DESCRIPTOR_DUPLICATE
            || destinations[action->destination]
        ) {
            return false;
        }
        destinations[action->destination] = true;
    }
    return true;
}

static void spawn_request_build_reference(
    uint8_t *bytes,
    size_t reference_offset,
    size_t string_offset,
    uint16_t string_size
)
{
    spawn_request_build_write_u16(
        &bytes[reference_offset],
        (uint16_t)string_offset
    );
    spawn_request_build_write_u16(
        &bytes[reference_offset + 2],
        string_size
    );
}

static void spawn_request_build_append(
    uint8_t *bytes,
    size_t reference_offset,
    size_t *cursor,
    const char *string,
    uint16_t string_size
)
{
    size_t index;

    spawn_request_build_reference(
        bytes,
        reference_offset,
        *cursor,
        string_size
    );
    for (index = 0; index < string_size; ++index) {
        bytes[*cursor + index] = (uint8_t)string[index];
    }
    *cursor += string_size;
}

static bool spawn_request_ranges_overlap(
    const void *left,
    size_t left_size,
    const void *right,
    size_t right_size
)
{
    uintptr_t a_start = (uintptr_t)left;
    uintptr_t b_start = (uintptr_t)right;

    if (left_size == 0 || right_size == 0) {
        return false;
    }
    if (a_start <= b_start) {
        return (size_t)(b_start - a_start) < left_size;
    }
    return (size_t)(a_start - b_start) < right_size;
}

enum micros_spawn_request_build_error micros_spawn_request_build(
    uint8_t *bytes,
    size_t capacity,
    const char *path,
    const char *const arguments[],
    size_t argument_count,
    const char *const environment[],
    size_t environment_count,
    const struct micros_spawn_descriptor_action *descriptor_actions,
    size_t descriptor_action_count,
    size_t *byte_count
)
{
    uint16_t path_size;
    uint16_t argument_sizes[MICROS_SPAWN_ARGUMENT_CAPACITY];
    uint16_t environment_sizes[MICROS_SPAWN_ENVIRONMENT_CAPACITY];
    size_t total = MICROS_SPAWN_REQUEST_HEADER_SIZE;
    size_t cursor;
    size_t index;

    if (
        bytes == NULL
        || byte_count == NULL
        || argument_count == 0
        || argument_count > MICROS_SPAWN_ARGUMENT_CAPACITY
        || arguments == NULL
        || environment_count > MICROS_SPAWN_ENVIRONMENT_CAPACITY
        || (environment_count != 0 && environment == NULL)
        || !spawn_request_build_actions_valid(
            descriptor_actions,
            descriptor_action_count
        )
        || !spawn_request_build_string_size(
            path,
            true,
            false,
            &path_size
        )
    ) {
        return MICROS_SPAWN_REQUEST_BUILD_ERROR_ARGUMENT;
    }
    total += path_size;
    for (index = 0; index < argument_count; ++index) {
        if (!spawn_request_build_string_size(
            arguments[index],
            index == 0,
            false,
            &argument_sizes[index]
        )) {
            return MICROS_SPAWN_REQUEST_BUILD_ERROR_ARGUMENT;
        }
        total += argument_sizes[index];
    }
    for (index = 0; index < environment_count; ++index) {
        if (!spawn_request_build_string_size(
            environment[index],
            false,
            true,
            &environment_sizes[index]
        )) {
            return MICROS_SPAWN_REQUEST_BUILD_ERROR_ARGUMENT;
        }
        total += environment_sizes[index];
    }
    if (
        total > MICROS_SPAWN_REQUEST_SIZE_MAX
        || total > capacity
    ) {
        return MICROS_SPAWN_REQUEST_BUILD_ERROR_TOO_BIG;
    }
    if (
        spawn_request_ranges_overlap(bytes, total, path, path_size)
        || (
            descriptor_action_count != 0
            && spawn_request_ranges_overlap(
                bytes,
                total,
                descriptor_actions,
                descriptor_action_count * sizeof(descriptor_actions[0])
            )
        )
    ) {
        return MICROS_SPAWN_REQUEST_BUILD_ERROR_ARGUMENT;
    }
    for (index = 0; index < argument_count; ++index) {
        if (
            spawn_request_ranges_overlap(
                bytes,
                total,
                arguments[index],
                argument_sizes[index]
            )
        ) {
            return MICROS_SPAWN_REQUEST_BUILD_ERROR_ARGUMENT;
        }
    }
    for (index = 0; index < environment_count; ++index) {
        if (
            spawn_request_ranges_overlap(
                bytes,
                total,
                environment[index],
                environment_sizes[index]
            )
        ) {
            return MICROS_SPAWN_REQUEST_BUILD_ERROR_ARGUMENT;
        }
    }

    spawn_request_build_clear(bytes, total);
    spawn_request_build_write_u32(
        &bytes[0],
        MICROS_SPAWN_REQUEST_VERSION
    );
    spawn_request_build_write_u32(
        &bytes[4],
        MICROS_SPAWN_REQUEST_HEADER_SIZE
    );
    spawn_request_build_write_u32(&bytes[8], (uint32_t)total);
    spawn_request_build_write_u16(
        &bytes[MICROS_SPAWN_ARGUMENT_COUNT_OFFSET],
        (uint16_t)argument_count
    );
    spawn_request_build_write_u16(
        &bytes[MICROS_SPAWN_ENVIRONMENT_COUNT_OFFSET],
        (uint16_t)environment_count
    );
    spawn_request_build_write_u16(
        &bytes[MICROS_SPAWN_DESCRIPTOR_ACTION_COUNT_OFFSET],
        (uint16_t)descriptor_action_count
    );

    cursor = MICROS_SPAWN_REQUEST_HEADER_SIZE;
    spawn_request_build_append(
        bytes,
        MICROS_SPAWN_PATH_REFERENCE_OFFSET,
        &cursor,
        path,
        path_size
    );
    for (index = 0; index < argument_count; ++index) {
        spawn_request_build_append(
            bytes,
            MICROS_SPAWN_ARGUMENT_REFERENCES_OFFSET
                + index * MICROS_SPAWN_STRING_REFERENCE_SIZE,
            &cursor,
            arguments[index],
            argument_sizes[index]
        );
    }
    for (index = 0; index < environment_count; ++index) {
        spawn_request_build_append(
            bytes,
            MICROS_SPAWN_ENVIRONMENT_REFERENCES_OFFSET
                + index * MICROS_SPAWN_STRING_REFERENCE_SIZE,
            &cursor,
            environment[index],
            environment_sizes[index]
        );
    }
    for (index = 0; index < descriptor_action_count; ++index) {
        size_t offset = MICROS_SPAWN_DESCRIPTOR_ACTIONS_OFFSET
            + index * MICROS_SPAWN_DESCRIPTOR_ACTION_SIZE;

        spawn_request_build_write_u16(
            &bytes[offset],
            descriptor_actions[index].source
        );
        spawn_request_build_write_u16(
            &bytes[offset + 2],
            descriptor_actions[index].destination
        );
        spawn_request_build_write_u32(
            &bytes[offset + 4],
            descriptor_actions[index].operation
        );
    }
    *byte_count = total;
    return MICROS_SPAWN_REQUEST_BUILD_OK;
}

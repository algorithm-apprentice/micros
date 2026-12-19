#ifndef MICROS_LIB_SPAWN_REQUEST_H
#define MICROS_LIB_SPAWN_REQUEST_H

#include <stddef.h>
#include <stdint.h>

#include "micros/spawn.h"

enum spawn_request_error {
    SPAWN_REQUEST_OK = 0,
    SPAWN_REQUEST_ERROR_ARGUMENT,
    SPAWN_REQUEST_ERROR_MALFORMED,
};

enum spawn_request_build_error {
    SPAWN_REQUEST_BUILD_OK = 0,
    SPAWN_REQUEST_BUILD_ERROR_ARGUMENT,
    SPAWN_REQUEST_BUILD_ERROR_TOO_BIG,
};

enum spawn_stack_layout_error {
    SPAWN_STACK_LAYOUT_OK = 0,
    SPAWN_STACK_LAYOUT_ERROR_ARGUMENT,
    SPAWN_STACK_LAYOUT_ERROR_TOO_BIG,
};

struct spawn_string_reference {
    uint16_t offset;
    uint16_t size;
};

struct micros_spawn_request {
    uint32_t total_size;
    uint16_t argument_count;
    uint16_t environment_count;
    uint16_t descriptor_action_count;
    uint16_t reserved;
    struct spawn_string_reference path;
    struct spawn_string_reference
        arguments[SPAWN_ARGUMENT_CAPACITY];
    struct spawn_string_reference
        environment[SPAWN_ENVIRONMENT_CAPACITY];
    struct spawn_descriptor_action
        descriptor_actions[SPAWN_DESCRIPTOR_ACTION_CAPACITY];
};

struct micros_spawn_stack_layout {
    uint32_t frame_size;
    uint32_t occupied_size;
    uint32_t environment_offset;
    uint32_t auxiliary_offset;
    uint32_t strings_offset;
};

enum spawn_request_build_error micros_spawn_request_build(
    uint8_t *bytes,
    size_t capacity,
    const char *path,
    const char *const arguments[],
    size_t argument_count,
    const char *const environment[],
    size_t environment_count,
    const struct spawn_descriptor_action *descriptor_actions,
    size_t descriptor_action_count,
    size_t *byte_count
);

enum spawn_request_error spawn_request_decode(
    const uint8_t *bytes,
    size_t byte_count,
    struct micros_spawn_request *request
);

enum spawn_stack_layout_error
spawn_stack_layout_plan(
    const struct micros_spawn_request *request,
    struct micros_spawn_stack_layout *layout
);

#endif

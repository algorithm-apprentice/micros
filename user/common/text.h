#ifndef MICROS_USER_COMMON_TEXT_H
#define MICROS_USER_COMMON_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"

bool micros_text_length(
    const char *text,
    size_t maximum,
    size_t *length
);
bool micros_text_equal(
    const char *left,
    const char *right
);
bool micros_text_bytes_equal(
    const uint8_t *left,
    const uint8_t *right,
    size_t size
);
bool micros_text_append_bytes(
    uint8_t *buffer,
    size_t capacity,
    size_t *length,
    const uint8_t *bytes,
    size_t byte_count
);
bool micros_text_append_string(
    uint8_t *buffer,
    size_t capacity,
    size_t *length,
    const char *text
);
bool micros_text_append_u64(
    uint8_t *buffer,
    size_t capacity,
    size_t *length,
    uint64_t value
);
int micros_text_compare(
    const uint8_t *left,
    size_t left_length,
    const uint8_t *right,
    size_t right_length
);
bool micros_user_endpoint_is_concrete(
    micros_endpoint_t endpoint
);
bool micros_user_arguments_valid(
    int argc,
    char *argv[],
    const char *name
);
bool micros_user_command_arguments_valid(
    int argc,
    char *argv[],
    const char *name
);
bool micros_user_environment_valid(
    char *envp[],
    const char *expected
);
bool micros_user_runtime_metadata_valid(bool init);

#endif

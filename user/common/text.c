#include "user/common/text.h"

#include "micros/application_runtime.h"
#include "micros/kernel_objects.h"
#include "micros/spawn.h"

bool micros_text_length(
    const char *text,
    size_t maximum,
    size_t *length
)
{
    size_t index;

    if (text == NULL || length == NULL) {
        return false;
    }
    for (index = 0; index < maximum; ++index) {
        if (text[index] == '\0') {
            *length = index;
            return true;
        }
    }
    return false;
}

bool micros_text_equal(
    const char *left,
    const char *right
)
{
    size_t index = 0;

    if (left == NULL || right == NULL) {
        return false;
    }
    for (;;) {
        if (left[index] != right[index]) {
            return false;
        }
        if (left[index] == '\0') {
            return true;
        }
        ++index;
    }
}

bool micros_text_bytes_equal(
    const uint8_t *left,
    const uint8_t *right,
    size_t size
)
{
    size_t index;

    if (left == NULL || right == NULL) {
        return false;
    }
    for (index = 0; index < size; ++index) {
        if (left[index] != right[index]) {
            return false;
        }
    }
    return true;
}

bool micros_text_append_bytes(
    uint8_t *buffer,
    size_t capacity,
    size_t *length,
    const uint8_t *bytes,
    size_t byte_count
)
{
    size_t index;

    if (
        buffer == NULL
        || length == NULL
        || (byte_count != 0 && bytes == NULL)
        || *length > capacity
        || byte_count > capacity - *length
    ) {
        return false;
    }
    for (index = 0; index < byte_count; ++index) {
        buffer[*length + index] = bytes[index];
    }
    *length += byte_count;
    return true;
}

bool micros_text_append_string(
    uint8_t *buffer,
    size_t capacity,
    size_t *length,
    const char *text
)
{
    size_t text_length;

    return micros_text_length(text, capacity, &text_length)
        && micros_text_append_bytes(
            buffer,
            capacity,
            length,
            (const uint8_t *)text,
            text_length
        );
}

bool micros_text_append_u64(
    uint8_t *buffer,
    size_t capacity,
    size_t *length,
    uint64_t value
)
{
    uint8_t digits[20];
    size_t count = 0;

    if (buffer == NULL || length == NULL) {
        return false;
    }
    do {
        digits[count++] = (uint8_t)('0' + value % 10);
        value /= 10;
    } while (value != 0);
    if (*length > capacity || count > capacity - *length) {
        return false;
    }
    while (count != 0) {
        buffer[(*length)++] = digits[--count];
    }
    return true;
}

int micros_text_compare(
    const uint8_t *left,
    size_t left_length,
    const uint8_t *right,
    size_t right_length
)
{
    size_t shared = left_length < right_length
        ? left_length : right_length;
    size_t index;

    for (index = 0; index < shared; ++index) {
        if (left[index] != right[index]) {
            return left[index] < right[index] ? -1 : 1;
        }
    }
    if (left_length == right_length) {
        return 0;
    }
    return left_length < right_length ? -1 : 1;
}

bool micros_user_endpoint_is_concrete(
    micros_endpoint_t endpoint
)
{
    uint32_t slot_mask =
        (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;
    uint32_t generation = endpoint >> MICROS_ENDPOINT_SLOT_BITS;

    return endpoint != MICROS_ENDPOINT_NONE
        && endpoint != MICROS_ENDPOINT_ANY
        && (endpoint & slot_mask) < MICROS_PROCESS_CAPACITY
        && generation != 0
        && generation <= MICROS_ENDPOINT_GENERATION_MAX;
}

static bool user_arguments_shape_valid(
    int argc,
    char *argv[],
    const char *name
)
{
    int index;

    if (
        argc < 1
        || argc > MICROS_SPAWN_ARGUMENT_CAPACITY
        || argv == NULL
        || argv[argc] != NULL
        || name == NULL
    ) {
        return false;
    }
    for (index = 0; index < argc; ++index) {
        size_t length;

        if (
            argv[index] == NULL
            || !micros_text_length(
                argv[index],
                MICROS_SPAWN_STRING_SIZE_MAX,
                &length
            )
            || (index == 0 && length == 0)
        ) {
            return false;
        }
    }
    return true;
}

bool micros_user_arguments_valid(
    int argc,
    char *argv[],
    const char *name
)
{
    return user_arguments_shape_valid(argc, argv, name)
        && micros_text_equal(argv[0], name);
}

bool micros_user_command_arguments_valid(
    int argc,
    char *argv[],
    const char *name
)
{
    const char *base;
    size_t index;

    if (!user_arguments_shape_valid(argc, argv, name)) {
        return false;
    }
    base = argv[0];
    for (index = 0; argv[0][index] != '\0'; ++index) {
        if (argv[0][index] == '/') {
            base = &argv[0][index + 1];
        }
    }
    return micros_text_equal(base, name);
}

bool micros_user_environment_valid(
    char *envp[],
    const char *expected
)
{
    size_t length;

    return envp != NULL
        && envp[0] != NULL
        && envp[1] == NULL
        && micros_text_length(
            envp[0],
            MICROS_SPAWN_STRING_SIZE_MAX,
            &length
        )
        && micros_text_equal(envp[0], expected);
}

bool micros_user_runtime_metadata_valid(bool init)
{
    return (
            init
                ? micros_application_pid == 1
                : micros_application_pid > 1
        )
        && micros_application_page_size
            == MICROS_APPLICATION_STACK_PAGE_SIZE
        && micros_user_endpoint_is_concrete(
            micros_application_pm_endpoint
        )
        && micros_user_endpoint_is_concrete(
            micros_application_vfs_endpoint
        )
        && micros_application_pm_endpoint
            != micros_application_vfs_endpoint;
}

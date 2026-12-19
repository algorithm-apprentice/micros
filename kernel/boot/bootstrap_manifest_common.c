#include "kernel/boot/bootstrap_manifest_internal.h"
#include "lib/runtime/memory.h"

void bootstrap_manifest_copy_bytes(
    void *destination,
    const void *source,
    size_t size
)
{
    (void)micros_runtime_memcpy(destination, source, size);
}

void bootstrap_manifest_clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

bool bootstrap_manifest_bytes_are_zero(const void *storage, size_t size)
{
    const unsigned char *bytes = storage;
    size_t i = 0U;

#if defined(__has_builtin) && __has_builtin(__builtin_memcpy_inline) \
    && __has_builtin(__builtin_assume_aligned)
    if (((uintptr_t)bytes & 7U) == 0U) {
        while (size - i >= 8U) {
            uint64_t word;

            __builtin_memcpy_inline(
                &word,
                (const uint64_t *)__builtin_assume_aligned(bytes + i, 8U),
                8U
            );
            if (word != 0U) {
                return false;
            }
            i += 8U;
        }
    }
#endif
    for (; i < size; ++i) {
        if (bytes[i] != 0U) {
            return false;
        }
    }
    return true;
}

bool bootstrap_manifest_pointer_is_aligned(
    const void *pointer,
    size_t alignment
)
{
    return (uintptr_t)pointer % alignment == 0;
}

bool bootstrap_manifest_fixed_name_is_canonical(
    const char name[MICROS_BOOTSTRAP_NAME_SIZE]
)
{
    bool found_nul = false;
    size_t index;

    if (name[0] == '\0') {
        return false;
    }
    for (index = 0; index < MICROS_BOOTSTRAP_NAME_SIZE; ++index) {
        if (name[index] == '\0') {
            found_nul = true;
        } else if (found_nul) {
            return false;
        }
    }
    return found_nul;
}

bool bootstrap_manifest_fixed_names_equal(
    const char left[MICROS_BOOTSTRAP_NAME_SIZE],
    const char right[MICROS_BOOTSTRAP_NAME_SIZE]
)
{
    size_t index;

    for (index = 0; index < MICROS_BOOTSTRAP_NAME_SIZE; ++index) {
        if (left[index] != right[index]) {
            return false;
        }
    }
    return true;
}

bool bootstrap_manifest_fixed_name_matches_literal(
    const char name[MICROS_BOOTSTRAP_NAME_SIZE],
    const char *literal
)
{
    size_t index = 0;

    while (literal[index] != '\0') {
        if (
            index >= MICROS_BOOTSTRAP_NAME_SIZE
            || name[index] != literal[index]
        ) {
            return false;
        }
        ++index;
    }
    for (; index < MICROS_BOOTSTRAP_NAME_SIZE; ++index) {
        if (name[index] != '\0') {
            return false;
        }
    }
    return true;
}

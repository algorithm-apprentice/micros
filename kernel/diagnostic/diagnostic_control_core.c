#include "kernel/diagnostic/diagnostic_control_core.h"

#include "lib/runtime/memory.h"
#include "micros/kernel_memory_map.h"
#include "micros/sv39.h"
#include "micros/tty.h"
#include "micros/user_address_space.h"

static bool snapshot_range_valid(uint64_t address, uint64_t length)
{
    return (
        length == MICROS_DIAGNOSTIC_SNAPSHOT_SIZE
        && address >= MICROS_USER_IMAGE_BASE
        && (address % MICROS_SV39_PAGE_SIZE) == 0U
        && address <= MICROS_TTY_UART_VIRTUAL_BASE - MICROS_DIAGNOSTIC_SNAPSHOT_SIZE
    );
}

static bool translated_pages_valid(const uint64_t pages[3])
{
    for (unsigned i = 0U; i < 3U; ++i) {
        if (
            pages[i] == 0U
            || (pages[i] % MICROS_SV39_PAGE_SIZE) != 0U
            || pages[i] > UINT64_MAX - (MICROS_SV39_PAGE_SIZE - 1U)
        ) {
            return false;
        }
        for (unsigned prev = 0U; prev < i; ++prev) {
            if (pages[i] == pages[prev]) {
                return false;
            }
        }
    }
    return true;
}

enum micros_diagnostic_control_result micros_diagnostic_register(
    struct micros_diagnostic_reader *reader,
    struct micros_process_handle process,
    uint64_t virtual_base,
    uint64_t length
)
{
    uint64_t pages[3] = {0};

    if (reader->registered) {
        return MICROS_DIAGNOSTIC_CONTROL_STATE;
    }
    if (!snapshot_range_valid(virtual_base, length)) {
        return MICROS_DIAGNOSTIC_CONTROL_ARGUMENT;
    }
    for (unsigned i = 0U; i < 3U; ++i) {
        uint32_t permissions;
        size_t contiguous;
        enum micros_user_address_space_error error = micros_user_address_space_translate(
            process,
            virtual_base + (uint64_t)i * MICROS_SV39_PAGE_SIZE,
            &pages[i],
            &permissions,
            &contiguous
        );

        if (
            error == MICROS_USER_ADDRESS_SPACE_ERROR_NOT_MAPPED
            || error == MICROS_USER_ADDRESS_SPACE_ERROR_PERMISSION
        ) {
            return MICROS_DIAGNOSTIC_CONTROL_MEMORY_FAULT;
        }
        if (error != MICROS_USER_ADDRESS_SPACE_OK) {
            return MICROS_DIAGNOSTIC_CONTROL_INVARIANT;
        }
        if ((permissions & MICROS_SV39_PERMISSION_WRITE) == 0U) {
            return MICROS_DIAGNOSTIC_CONTROL_MEMORY_FAULT;
        }
        if (contiguous < MICROS_SV39_PAGE_SIZE) {
            return MICROS_DIAGNOSTIC_CONTROL_INVARIANT;
        }
    }
    if (!translated_pages_valid(pages)) {
        return MICROS_DIAGNOSTIC_CONTROL_INVARIANT;
    }
    reader->registered = true;
    reader->process = process;
    reader->virtual_base = virtual_base;
    reader->pages[0] = pages[0];
    reader->pages[1] = pages[1];
    reader->pages[2] = pages[2];
    return MICROS_DIAGNOSTIC_CONTROL_OK;
}

enum micros_diagnostic_control_result micros_diagnostic_prepare_read(
    const struct micros_diagnostic_reader *reader,
    const struct micros_diagnostic_history *history,
    uint32_t previous,
    struct micros_diagnostic_span *span
)
{
    if (!reader->registered) {
        return MICROS_DIAGNOSTIC_CONTROL_STATE;
    }
    return micros_diagnostic_span(history, previous, span)
        ? MICROS_DIAGNOSTIC_CONTROL_OK
        : MICROS_DIAGNOSTIC_CONTROL_ARGUMENT;
}

static void copy_to_snapshot(
    const struct micros_diagnostic_reader *reader,
    uint32_t offset,
    const uint8_t *bytes,
    uint32_t length
)
{
    while (length != 0U) {
        uint32_t page = offset / MICROS_SV39_PAGE_SIZE;
        uint32_t within = offset % MICROS_SV39_PAGE_SIZE;
        uint32_t count = MICROS_SV39_PAGE_SIZE - within;

        if (count > length) {
            count = length;
        }
        (void)micros_runtime_memcpy(
            micros_phys_to_virt(reader->pages[page] + within),
            bytes,
            count
        );
        bytes += count;
        offset += count;
        length -= count;
    }
}

static void write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

void micros_diagnostic_copy(
    const struct micros_diagnostic_reader *reader,
    const struct micros_diagnostic_history *history,
    const struct micros_diagnostic_span *span
)
{
    uint8_t header[MICROS_DIAGNOSTIC_HEADER_SIZE] = {0};

    write_u32_le(header, MICROS_DIAGNOSTIC_VERSION);
    write_u32_le(header + 4, span->next);
    write_u32_le(header + 8, span->length);
    copy_to_snapshot(
        reader, MICROS_DIAGNOSTIC_HEADER_SIZE,
        history->ring + span->first_start, span->first_length
    );
    copy_to_snapshot(
        reader, MICROS_DIAGNOSTIC_HEADER_SIZE + span->first_length,
        history->ring, span->length - span->first_length
    );
    copy_to_snapshot(reader, 0U, header, sizeof(header));
}

enum micros_diagnostic_control_result micros_diagnostic_read(
    const struct micros_diagnostic_reader *reader,
    const struct micros_diagnostic_history *history,
    uint32_t previous
)
{
    struct micros_diagnostic_span span;
    enum micros_diagnostic_control_result result =
        micros_diagnostic_prepare_read(reader, history, previous, &span);

    if (result != MICROS_DIAGNOSTIC_CONTROL_OK) {
        return result;
    }
    micros_diagnostic_copy(reader, history, &span);
    return MICROS_DIAGNOSTIC_CONTROL_OK;
}

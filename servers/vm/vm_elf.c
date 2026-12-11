#include "servers/vm/vm_image_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/sv39.h"
#include "micros/user_address_space.h"
#include "tests/qemu/vm_validation_work.h"

enum {
    ELF_HEADER_SIZE = 64,
    ELF_PROGRAM_HEADER_SIZE = 56,
    ELF_PROGRAM_HEADER_OFFSET = 64,
    ELF_CLASS_64 = 2,
    ELF_DATA_LITTLE_ENDIAN = 1,
    ELF_VERSION_CURRENT = 1,
    ELF_OS_ABI_SYSV = 0,
    ELF_TYPE_EXECUTABLE = 2,
    ELF_MACHINE_RISCV = 243,
    ELF_PROGRAM_TYPE_LOAD = 1,
    ELF_FLAG_RISCV_RVC = 1,
    ELF_PROGRAM_FLAG_EXECUTE = 1,
    ELF_PROGRAM_FLAG_WRITE = 2,
    ELF_PROGRAM_FLAG_READ = 4,
};

_Static_assert(
    ELF_PROGRAM_HEADER_OFFSET
        + MICROS_APPLICATION_ELF_SEGMENT_COUNT * ELF_PROGRAM_HEADER_SIZE
        == MICROS_VM_ELF_HEADER_BYTES,
    "ELF header+phdr span must match MICROS_VM_ELF_HEADER_BYTES"
);

static bool elf_header_is_valid(
    const uint8_t *header_bytes,
    size_t header_size,
    size_t file_size
)
{
    return (
        header_size >= MICROS_VM_ELF_HEADER_BYTES
        && file_size >= header_size
        && header_bytes[0] == 0x7f
        && header_bytes[1] == 'E'
        && header_bytes[2] == 'L'
        && header_bytes[3] == 'F'
        && header_bytes[4] == ELF_CLASS_64
        && header_bytes[5] == ELF_DATA_LITTLE_ENDIAN
        && header_bytes[6] == ELF_VERSION_CURRENT
        && header_bytes[7] == ELF_OS_ABI_SYSV
        && header_bytes[8] == 0
        && vm_image_bytes_are_zero(&header_bytes[9], 7)
        && vm_image_read_u16_le(&header_bytes[16])
            == ELF_TYPE_EXECUTABLE
        && vm_image_read_u16_le(&header_bytes[18])
            == ELF_MACHINE_RISCV
        && vm_image_read_u32_le(&header_bytes[20])
            == ELF_VERSION_CURRENT
        && vm_image_read_u64_le(&header_bytes[24])
            == MICROS_APPLICATION_ENTRY
        && vm_image_read_u64_le(&header_bytes[32])
            == ELF_PROGRAM_HEADER_OFFSET
        && (
            vm_image_read_u32_le(&header_bytes[48])
            & ~(uint32_t)ELF_FLAG_RISCV_RVC
        ) == 0
        && vm_image_read_u16_le(&header_bytes[52])
            == ELF_HEADER_SIZE
        && vm_image_read_u16_le(&header_bytes[54])
            == ELF_PROGRAM_HEADER_SIZE
        && vm_image_read_u16_le(&header_bytes[56])
            == MICROS_APPLICATION_ELF_SEGMENT_COUNT
    );
}

static bool decode_segment(
    const uint8_t *file_bytes,
    size_t file_size,
    size_t index,
    uint64_t previous_virtual_end,
    uint64_t previous_file_end,
    struct micros_vm_elf_segment *segment,
    uint64_t *virtual_end,
    uint64_t *file_end
)
{
    static const uint32_t expected_flags[
        MICROS_APPLICATION_ELF_SEGMENT_COUNT
    ] = {
        ELF_PROGRAM_FLAG_READ | ELF_PROGRAM_FLAG_EXECUTE,
        ELF_PROGRAM_FLAG_READ,
        ELF_PROGRAM_FLAG_READ | ELF_PROGRAM_FLAG_WRITE,
    };
    static const uint32_t permissions[
        MICROS_APPLICATION_ELF_SEGMENT_COUNT
    ] = {
        MICROS_SV39_PERMISSION_USER
            | MICROS_SV39_PERMISSION_READ
            | MICROS_SV39_PERMISSION_EXECUTE,
        MICROS_SV39_PERMISSION_USER
            | MICROS_SV39_PERMISSION_READ,
        MICROS_SV39_PERMISSION_USER
            | MICROS_SV39_PERMISSION_READ
            | MICROS_SV39_PERMISSION_WRITE,
    };
    size_t offset =
        ELF_PROGRAM_HEADER_OFFSET + index * ELF_PROGRAM_HEADER_SIZE;
    uint32_t flags = vm_image_read_u32_le(&file_bytes[offset + 4]);
    uint64_t physical_address =
        vm_image_read_u64_le(&file_bytes[offset + 24]);
    uint64_t alignment =
        vm_image_read_u64_le(&file_bytes[offset + 48]);

    segment->file_offset =
        vm_image_read_u64_le(&file_bytes[offset + 8]);
    segment->virtual_address =
        vm_image_read_u64_le(&file_bytes[offset + 16]);
    segment->file_size =
        vm_image_read_u64_le(&file_bytes[offset + 32]);
    segment->memory_size =
        vm_image_read_u64_le(&file_bytes[offset + 40]);
    segment->permissions = permissions[index];
    return (
        vm_image_read_u32_le(&file_bytes[offset])
            == ELF_PROGRAM_TYPE_LOAD
        && flags == expected_flags[index]
        && alignment == MICROS_APPLICATION_STACK_PAGE_SIZE
        && segment->file_offset
            % MICROS_APPLICATION_STACK_PAGE_SIZE == 0
        && segment->virtual_address
            % MICROS_APPLICATION_STACK_PAGE_SIZE == 0
        && physical_address
            % MICROS_APPLICATION_STACK_PAGE_SIZE == 0
        && segment->memory_size
            % MICROS_APPLICATION_STACK_PAGE_SIZE == 0
        && physical_address == segment->virtual_address
        && segment->memory_size != 0
        && segment->file_size <= segment->memory_size
        && segment->file_offset
            % MICROS_APPLICATION_STACK_PAGE_SIZE
            == segment->virtual_address
                % MICROS_APPLICATION_STACK_PAGE_SIZE
        && vm_image_add_u64(
            segment->file_offset,
            segment->file_size,
            file_end
        )
        && *file_end <= file_size
        && vm_image_add_u64(
            segment->virtual_address,
            segment->memory_size,
            virtual_end
        )
        && segment->virtual_address >= MICROS_USER_VIRTUAL_BASE
        && *virtual_end <= MICROS_USER_VIRTUAL_END
        && (
            index != 0
            || segment->virtual_address == MICROS_APPLICATION_ENTRY
        )
        && (
            index == 0
            || segment->virtual_address == previous_virtual_end
        )
        && (index == 0 || segment->file_offset >= previous_file_end)
        && !vm_image_address_ranges_overlap(
            segment->virtual_address,
            *virtual_end,
            MICROS_VM_SCRATCH_VIRTUAL_ADDRESS,
            MICROS_VM_SCRATCH_VIRTUAL_ADDRESS
                + MICROS_APPLICATION_STACK_PAGE_SIZE
        )
        && !vm_image_address_ranges_overlap(
            segment->virtual_address,
            *virtual_end,
            MICROS_APPLICATION_STACK_BASE,
            MICROS_APPLICATION_STACK_TOP
        )
    );
}

static struct micros_vm_image_page make_image_page(
    const struct micros_vm_elf_segment *segment,
    uint64_t segment_page
)
{
    struct micros_vm_image_page page = {0};
    uint64_t page_offset = segment_page * MICROS_APPLICATION_STACK_PAGE_SIZE;

    page.virtual_address = segment->virtual_address + page_offset;
    page.permissions = segment->permissions;
    if (page_offset < segment->file_size) {
        uint64_t remaining = segment->file_size - page_offset;

        page.file_offset = segment->file_offset + page_offset;
        page.file_size = (uint32_t)(
            remaining < MICROS_APPLICATION_STACK_PAGE_SIZE
                ? remaining
                : MICROS_APPLICATION_STACK_PAGE_SIZE
        );
    }
    return page;
}

static enum micros_vm_elf_error decode_elf_segments(
    const uint8_t *header_bytes,
    size_t header_size,
    size_t file_size,
    struct micros_vm_elf_segment segments[MICROS_APPLICATION_ELF_SEGMENT_COUNT],
    uint32_t *page_count_out
)
{
    uint64_t previous_virtual_end = 0;
    uint64_t previous_file_end = 0;
    uint64_t total_pages = 0;
    size_t index;

    if (file_size > MICROS_APPLICATION_EXECUTABLE_SIZE_MAX) {
        return MICROS_VM_ELF_ERROR_TOO_BIG;
    }
    if (!elf_header_is_valid(header_bytes, header_size, file_size)) {
        return MICROS_VM_ELF_ERROR_EXECUTABLE;
    }
    for (index = 0; index < MICROS_APPLICATION_ELF_SEGMENT_COUNT; ++index) {
        uint64_t virtual_end;
        uint64_t file_end;

        if (!decode_segment(
            header_bytes,
            file_size,
            index,
            previous_virtual_end,
            previous_file_end,
            &segments[index],
            &virtual_end,
            &file_end
        )) {
            return MICROS_VM_ELF_ERROR_EXECUTABLE;
        }
        previous_virtual_end = virtual_end;
        previous_file_end = file_end;
        total_pages += segments[index].memory_size
            / MICROS_APPLICATION_STACK_PAGE_SIZE;
    }
    if (
        MICROS_APPLICATION_ENTRY
            >= segments[0].virtual_address + segments[0].memory_size
    ) {
        return MICROS_VM_ELF_ERROR_EXECUTABLE;
    }
    if (
        total_pages < MICROS_APPLICATION_IMAGE_PAGE_MIN
        || total_pages > MICROS_APPLICATION_IMAGE_PAGE_MAX
    ) {
        return MICROS_VM_ELF_ERROR_TOO_BIG;
    }
    *page_count_out = (uint32_t)total_pages;
    return MICROS_VM_ELF_OK;
}

static void zero_bytes(void *storage, size_t size)
{
    uint8_t *bytes = storage;
    size_t index;

    for (index = 0; index < size; ++index) {
        bytes[index] = 0;
    }
}

static bool bytes_equal(const void *left, const void *right, size_t size)
{
    const uint8_t *a = left;
    const uint8_t *b = right;
    size_t index;

    for (index = 0; index < size; ++index) {
        if (a[index] != b[index]) {
            return false;
        }
    }
    return true;
}

static bool bytes_are_zero(const void *storage, size_t size)
{
    const uint8_t *bytes = storage;
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
    }
    return true;
}

enum micros_vm_elf_error micros_vm_elf_plan_header(
    const uint8_t *header_bytes,
    size_t header_size,
    size_t file_size,
    struct micros_vm_elf_plan *plan
)
{
    MICROS_VM01_WORK_HIT("vm01-elf-plan", MICROS_WORK_OWNER_VM_SERVICE,
                        MICROS_WORK_KIND_RANGE_VISIT, 1);
    struct micros_vm_elf_segment segments[MICROS_APPLICATION_ELF_SEGMENT_COUNT] = {0};
    enum micros_vm_elf_error error;
    uint32_t page_count = 0;
    size_t page_index = 0;
    size_t index;

    if (header_bytes == NULL || plan == NULL || header_size > file_size) {
        return MICROS_VM_ELF_ERROR_ARGUMENT;
    }
    error = decode_elf_segments(
        header_bytes, header_size, file_size, segments, &page_count
    );
    if (error != MICROS_VM_ELF_OK) {
        return error;
    }

    zero_bytes(plan, sizeof(*plan));
    plan->entry = MICROS_APPLICATION_ENTRY;
    plan->segment_count = MICROS_APPLICATION_ELF_SEGMENT_COUNT;
    plan->page_count = page_count;
    for (index = 0; index < MICROS_APPLICATION_ELF_SEGMENT_COUNT; ++index) {
        uint64_t segment_page_count =
            segments[index].memory_size / MICROS_APPLICATION_STACK_PAGE_SIZE;
        uint64_t segment_page;

        plan->segments[index] = segments[index];
        for (segment_page = 0; segment_page < segment_page_count; ++segment_page) {
            plan->pages[page_index] = make_image_page(&segments[index], segment_page);
            ++page_index;
        }
    }
    return MICROS_VM_ELF_OK;
}

enum micros_vm_elf_error micros_vm_elf_plan(
    const uint8_t *file_bytes,
    size_t file_size,
    struct micros_vm_elf_plan *plan
)
{
    return micros_vm_elf_plan_header(file_bytes, file_size, file_size, plan);
}

bool micros_vm_elf_plan_matches_header(
    const uint8_t *header_bytes,
    size_t header_size,
    size_t file_size,
    const struct micros_vm_elf_plan *expected
)
{
    struct micros_vm_elf_segment segments[MICROS_APPLICATION_ELF_SEGMENT_COUNT] = {0};
    uint32_t page_count = 0;
    size_t page_index = 0;
    size_t index;

    if (
        header_bytes == NULL
        || expected == NULL
        || header_size > file_size
        || decode_elf_segments(
            header_bytes, header_size, file_size, segments, &page_count
        ) != MICROS_VM_ELF_OK
        || expected->entry != MICROS_APPLICATION_ENTRY
        || expected->segment_count != MICROS_APPLICATION_ELF_SEGMENT_COUNT
        || expected->page_count != page_count
        || !bytes_equal(expected->segments, segments, sizeof(segments))
    ) {
        return false;
    }
    for (index = 0; index < MICROS_APPLICATION_ELF_SEGMENT_COUNT; ++index) {
        uint64_t segment_page_count =
            segments[index].memory_size / MICROS_APPLICATION_STACK_PAGE_SIZE;
        uint64_t segment_page;

        for (segment_page = 0; segment_page < segment_page_count; ++segment_page) {
            struct micros_vm_image_page page =
                make_image_page(&segments[index], segment_page);

            if (!bytes_equal(&page, &expected->pages[page_index], sizeof(page))) {
                return false;
            }
            ++page_index;
        }
    }
    return bytes_are_zero(
        &expected->pages[page_index],
        sizeof(expected->pages) - page_index * sizeof(expected->pages[0])
    );
}

bool micros_vm_elf_plan_matches(
    const uint8_t *file_bytes,
    size_t file_size,
    const struct micros_vm_elf_plan *expected
)
{
    return micros_vm_elf_plan_matches_header(
        file_bytes, file_size, file_size, expected
    );
}

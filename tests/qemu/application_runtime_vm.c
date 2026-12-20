#include "tests/qemu/application_runtime_fixture.h"

#include "servers/vm/vm_image.h"
#include "tests/qemu/pm_service_protocol.h"

bool vm_application_test_fill_page(
    size_t page_index,
    uint8_t *page,
    endpoint_t pm_endpoint,
    endpoint_t metadata_peer,
    endpoint_t vm_endpoint
)
{
    static const uint32_t flags[SPAWN_APP_ELF_SEGMENT_COUNT] = {5, 4, 6};
    const struct micros_application_test_image *image =
        &micros_application_runtime_test_image;
    size_t index;

    if (
        page == NULL || page_index > SPAWN_APP_ELF_SEGMENT_COUNT
        || image->entry != SPAWN_APP_ENTRY
    ) {
        return false;
    }
    if (page_index == SPAWN_APP_ELF_SEGMENT_COUNT) {
        struct application_stack_values values = {
            .pm_endpoint = pm_endpoint,
            .vfs_endpoint = metadata_peer,
            .vm_endpoint = vm_endpoint,
            .pid = PM_TEST_APPLICATION_PID,
        };
        struct application_stack_plan plan;

        return (
            application_stack_build(
                image->request_bytes, image->request_size, &values,
                page, SPAWN_APP_STACK_PAGE_SIZE, &plan
            ) == APPLICATION_STACK_OK
        );
    }
    {
        const struct micros_application_test_segment *segment =
            &image->segments[page_index];

        if (
            segment->virtual_address
                != SPAWN_APP_ENTRY + page_index * SPAWN_APP_STACK_PAGE_SIZE
            || segment->memory_size != SPAWN_APP_STACK_PAGE_SIZE
            || segment->file_size > SPAWN_APP_STACK_PAGE_SIZE
            || segment->bytes == NULL || segment->elf_flags != flags[page_index]
        ) {
            return false;
        }
        for (index = 0; index < SPAWN_APP_STACK_PAGE_SIZE; ++index) {
            page[index] = 0;
        }
        for (index = 0; index < segment->file_size; ++index) {
            page[index] = segment->bytes[index];
        }
    }
    return true;
}

bool vm_application_test_stack_pointer(uint64_t *stack_pointer)
{
    const struct micros_application_test_image *image =
        &micros_application_runtime_test_image;
    struct application_stack_plan plan;

    if (
        stack_pointer == NULL
        || application_stack_plan(
            image->request_bytes, image->request_size, &plan
        ) != APPLICATION_STACK_OK
    ) {
        return false;
    }
    *stack_pointer = plan.stack_pointer;
    return true;
}

#include "vm_bootstrap_test_internal.h"
#include "kernel/memory/user_address_space_snapshot.h"
#include "kernel/vm/vm_snapshot_transport.h"

#include <stdio.h>
#include <string.h>

#define REQUIRE(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "VM06_TRANSPORT line=%d condition=%s\n", __LINE__, #condition); \
            return false; \
        } \
    } while (false)

struct capture {
    struct micros_vm_boot_info *output;
    size_t offset;
    size_t calls;
    size_t fail_at;
    bool compare;
};

static bool capture_chunk(void *opaque, uint64_t offset, const uint8_t *bytes, size_t size)
{
    struct capture *capture = opaque;

    if (offset != capture->offset || size == 0 || size > MICROS_FRAME_SIZE
        || offset > MICROS_VM_BOOT_INFO_SIZE || size > MICROS_VM_BOOT_INFO_SIZE - offset
        || capture->calls++ == capture->fail_at) {
        return false;
    }
    if (capture->compare) {
        if (memcmp((const uint8_t *)capture->output + offset, bytes, size) != 0) {
            return false;
        }
    } else {
        memcpy((uint8_t *)capture->output + offset, bytes, size);
    }
    capture->offset += size;
    return true;
}

enum micros_user_address_space_error micros_user_address_space_snapshot_visit_prevalidated(
    struct micros_process_handle process,
    uint64_t root,
    size_t count,
    micros_user_mapping_visitor visitor,
    void *context
)
{
    const struct micros_vm_boot_info *reference = &vm_bootstrap_test_context()->info;

    for (size_t space = 0; space < reference->header.address_space_count; ++space) {
        const struct micros_vm_address_space *record = &reference->address_spaces[space];

        if (record->process_slot != process.slot || record->process_generation != process.generation
            || record->root_physical_address != root || record->mapping_count != count) {
            continue;
        }
        for (size_t index = record->mapping_index; index < record->mapping_index + record->mapping_count; ++index) {
            const struct micros_vm_mapping *mapping = &reference->mappings[index];

            if (!visitor(context, mapping->virtual_address, mapping->physical_address, mapping->permissions)) {
                return MICROS_USER_ADDRESS_SPACE_ERROR_RANGE;
            }
        }
        return MICROS_USER_ADDRESS_SPACE_OK;
    }
    return MICROS_USER_ADDRESS_SPACE_ERROR_STATE;
}

static bool make_dense_reference(
    struct vm_bootstrap_test_context *context, uint64_t frame_count, uint16_t mapping_count
)
{
    const struct micros_physical_range memory = {UINT64_C(0x80000000), frame_count * MICROS_FRAME_SIZE};
    const struct micros_process_handle vm = {1, 1};
    const struct micros_frame_owner retained = {.kind = MICROS_FRAME_OWNER_KERNEL_RETAINED};
    struct micros_frame_owner tables, user;
    struct micros_vm_boot_summary summary;
    uint64_t physical, root;

    memset(&context->info, 0, sizeof(context->info));
    memset(&context->build_allocator, 0, sizeof(context->build_allocator));
    memset(&context->build_ownership, 0, sizeof(context->build_ownership));
    REQUIRE(micros_frame_allocator_initialize(
        &context->build_allocator, &memory, 1, NULL, 0
    ) == MICROS_FRAME_ALLOCATOR_OK);
    REQUIRE(micros_frame_ownership_initialize(
        &context->build_ownership, &context->build_allocator
    ) == MICROS_FRAME_OWNERSHIP_OK);
    REQUIRE(micros_frame_owner_make_process(MICROS_FRAME_OWNER_PROCESS_PAGE_TABLE, vm, &tables)
            == MICROS_FRAME_OWNERSHIP_OK);
    REQUIRE(micros_frame_owner_make_process(MICROS_FRAME_OWNER_PROCESS_USER, vm, &user)
            == MICROS_FRAME_OWNERSHIP_OK);
    REQUIRE(micros_frame_ownership_allocate(&context->build_ownership, retained, &physical)
            == MICROS_FRAME_OWNERSHIP_OK);
    REQUIRE(micros_frame_ownership_allocate(&context->build_ownership, tables, &root)
            == MICROS_FRAME_OWNERSHIP_OK);
    context->info.address_spaces[0] = (struct micros_vm_address_space){
        .service_id = 2, .endpoint = UINT32_C(0x1001), .process_generation = 1,
        .process_slot = 1, .root_physical_address = root, .mapping_count = mapping_count,
    };
    for (size_t index = 0; index < mapping_count; ++index) {
        REQUIRE(micros_frame_ownership_allocate(&context->build_ownership, user, &physical)
                == MICROS_FRAME_OWNERSHIP_OK);
        REQUIRE(micros_frame_ownership_prepare_handoff(
            &context->build_ownership, physical, user, MICROS_FRAME_HANDOFF_VM_WIRED
        ) == MICROS_FRAME_OWNERSHIP_OK);
        context->info.mappings[index] = (struct micros_vm_mapping){
            .process_generation = 1, .process_slot = 1,
            .permissions = MICROS_VM_PERMISSION_READ | MICROS_VM_PERMISSION_WRITE,
            .virtual_address = MICROS_USER_VIRTUAL_BASE + index * MICROS_FRAME_SIZE,
            .physical_address = physical,
        };
    }
    REQUIRE(micros_vm_boot_build(
        &context->info, 1, mapping_count, &context->build_allocator, &context->build_ownership,
        2, UINT32_C(0x1001), vm, &summary
    ) == MICROS_VM_BOOT_OK);
    return true;
}

struct phase_capture {
    struct capture write;
    struct capture read;
    size_t corrupt_at;
    bool patched;
};

static bool write_phase(void *opaque, uint64_t offset, const uint8_t *bytes, size_t size)
{
    struct phase_capture *phase = opaque;
    const size_t digest_offset = offsetof(struct micros_vm_boot_info, header.digest);

    if (phase->write.offset == MICROS_VM_BOOT_INFO_SIZE) {
        if (phase->patched || offset != digest_offset || size != sizeof(uint64_t)
            || phase->write.output->header.digest != 0 || phase->write.calls++ == phase->write.fail_at) {
            return false;
        }
        memcpy((uint8_t *)phase->write.output + offset, bytes, size);
        phase->patched = true;
        if (phase->corrupt_at < MICROS_VM_BOOT_INFO_SIZE) {
            ((uint8_t *)phase->write.output)[phase->corrupt_at] ^= 1;
        }
        return true;
    }
    if (offset == 0) {
        uint64_t initial_digest;

        if (size < digest_offset + sizeof(initial_digest)) {
            return false;
        }
        memcpy(&initial_digest, bytes + digest_offset, sizeof(initial_digest));
        if (initial_digest != 0) {
            return false;
        }
    }
    return capture_chunk(&phase->write, offset, bytes, size);
}

static bool read_phase(void *opaque, uint64_t offset, const uint8_t *bytes, size_t size)
{
    struct phase_capture *phase = opaque;

    return phase->patched && capture_chunk(&phase->read, offset, bytes, size);
}

static bool check_transport_phases(struct vm_bootstrap_test_context *context, struct vm_snapshot_plan *plan)
{
    const size_t write_failures[] = {0, 20, 89, 90};
    const size_t read_failures[] = {0, 20, 89};
    const size_t corruptions[] = {0, offsetof(struct micros_vm_boot_info, header.digest),
                                 30 * MICROS_FRAME_SIZE + 3, MICROS_VM_BOOT_INFO_SIZE - 1};

    for (size_t test = 0; test < 12; ++test) {
        struct phase_capture phase = {
            .write = {.output = &context->transported, .fail_at = SIZE_MAX},
            .read = {.output = &context->transported, .fail_at = SIZE_MAX, .compare = true},
            .corrupt_at = SIZE_MAX,
        };
        bool success;

        memset(&context->transported, 0xa5, sizeof(context->transported));
        memset(context->transport_suffix, 0xa5, sizeof(context->transport_suffix));
        if (test < 4) {
            phase.write.fail_at = write_failures[test];
        } else if (test < 7) {
            phase.read.fail_at = read_failures[test - 4];
        } else if (test < 11) {
            phase.corrupt_at = corruptions[test - 7];
        }
        success = vm_snapshot_write_and_compare(plan, write_phase, read_phase, &phase);
        REQUIRE(success == (test == 11));
        if (test < 4) {
            REQUIRE(!phase.patched && phase.read.calls == 0
                    && phase.write.calls == phase.write.fail_at + 1
                    && phase.write.offset == (test == 3 ? MICROS_VM_BOOT_INFO_SIZE
                                                       : phase.write.fail_at * MICROS_FRAME_SIZE));
        } else {
            REQUIRE(phase.patched && phase.write.calls == 91);
            if (test < 7) {
                REQUIRE(phase.read.calls == phase.read.fail_at + 1
                        && phase.read.offset == phase.read.fail_at * MICROS_FRAME_SIZE);
            }
        }
        if (success) {
            REQUIRE(phase.read.offset == MICROS_VM_BOOT_INFO_SIZE && phase.read.calls == 90
                    && plan->header.digest == context->info.header.digest
                    && memcmp(&context->transported, &context->info, sizeof(context->info)) == 0);
        }
        for (size_t index = 0; index < sizeof(context->transport_suffix); ++index) {
            REQUIRE(context->transport_suffix[index] == 0xa5);
        }
    }
    return true;
}

bool vm_bootstrap_test_test_streaming_snapshot(struct vm_bootstrap_test_context *context)
{
    const struct micros_process_handle vm = {1, 1};
    struct micros_vm_boot_summary summary;
    struct vm_snapshot_plan plan;

    for (unsigned dense = 0; dense < 5; ++dense) {
        uint64_t digest = UINT64_MAX;
        struct capture capture = {.output = &context->transported, .fail_at = SIZE_MAX};

        if (dense != 0 && dense != 4) {
            REQUIRE(make_dense_reference(
                context, dense == 1 ? 261 : dense == 2 ? MICROS_VM_MAX_MANAGED_FRAMES : 3,
                dense == 1 ? 257 : dense == 2 ? MICROS_VM_MAX_STATIC_MAPPINGS : 1
            ));
        } else {
            REQUIRE(vm_bootstrap_test_initialize_build_fixture(context));
            if (dense == 4) {
                context->info.mappings[0].permissions = MICROS_VM_PERMISSION_EXECUTE;
                context->info.mappings[2].permissions = MICROS_VM_PERMISSION_EXECUTE;
            }
            REQUIRE(micros_vm_boot_build(
                &context->info, 2, 3, &context->build_allocator, &context->build_ownership,
                2, UINT32_C(0x1001), vm, &summary
            ) == MICROS_VM_BOOT_OK);
        }
        memset(&plan, 0, sizeof(plan));
        plan.header = context->info.header;
        memcpy(plan.spaces, context->info.address_spaces, sizeof(plan.spaces));
        plan.allocator = &context->build_allocator;
        plan.ownership = &context->build_ownership;
        memset(&context->transported, 0xa5, sizeof(context->transported));
        REQUIRE(vm_snapshot_emit_plan(&plan, capture_chunk, &capture, &digest));
        REQUIRE(digest == context->info.header.digest && capture.offset == sizeof(context->info)
                && capture.calls == (sizeof(context->info) + MICROS_FRAME_SIZE - 1) / MICROS_FRAME_SIZE
                && memcmp(&context->transported, &context->info, sizeof(context->info)) == 0);
        REQUIRE(micros_vm_boot_validate(&context->transported, &summary) == MICROS_VM_BOOT_OK);
        capture = (struct capture){.output = &context->transported, .fail_at = SIZE_MAX, .compare = true};
        REQUIRE(vm_snapshot_emit_plan(&plan, capture_chunk, &capture, &digest));
        for (size_t fail = 0; fail < 3; ++fail) {
            const size_t offsets[] = {0, 20, 89};

            digest = UINT64_MAX;
            capture = (struct capture){.output = &context->transported, .fail_at = offsets[fail]};
            REQUIRE(!vm_snapshot_emit_plan(&plan, capture_chunk, &capture, &digest));
            REQUIRE(digest == UINT64_MAX && capture.offset == offsets[fail] * MICROS_FRAME_SIZE);
        }
        capture = (struct capture){.output = &context->transported, .fail_at = SIZE_MAX};
        REQUIRE(vm_snapshot_emit_plan(&plan, capture_chunk, &capture, &digest));
        ((uint8_t *)&context->transported)[MICROS_VM_BOOT_INFO_SIZE - 1] ^= 1;
        digest = UINT64_MAX;
        capture = (struct capture){.output = &context->transported, .fail_at = SIZE_MAX, .compare = true};
        REQUIRE(!vm_snapshot_emit_plan(&plan, capture_chunk, &capture, &digest) && digest == UINT64_MAX);
        if (dense == 1) {
            REQUIRE(check_transport_phases(context, &plan));
            for (unsigned invalid = 0; invalid < 3; ++invalid) {
                struct vm_snapshot_plan rejected = plan;

                if (invalid == 0) {
                    rejected.vm_index = rejected.header.address_space_count;
                } else if (invalid == 1) {
                    rejected.header.mapping_count = 0;
                } else {
                    rejected.header.managed_frame_count = MICROS_VM_MAX_MANAGED_FRAMES + 1;
                }
                digest = UINT64_MAX;
                capture = (struct capture){.output = &context->transported, .fail_at = SIZE_MAX};
                REQUIRE(!vm_snapshot_emit_plan(&rejected, capture_chunk, &capture, &digest)
                        && capture.calls == 0 && digest == UINT64_MAX);
            }
        }
        if (dense == 4) {
            const uint8_t invalid_permissions[] = {
                0, MICROS_VM_PERMISSION_WRITE, MICROS_VM_PERMISSION_DEFINED_MASK, 0x80,
            };

            for (size_t index = 0; index < sizeof(invalid_permissions); ++index) {
                context->info.mappings[0].permissions = invalid_permissions[index];
                digest = UINT64_MAX;
                capture = (struct capture){.output = &context->transported, .fail_at = SIZE_MAX};
                REQUIRE(!vm_snapshot_emit_plan(&plan, capture_chunk, &capture, &digest)
                        && digest == UINT64_MAX);
            }
            context->info.mappings[0].permissions = MICROS_VM_PERMISSION_EXECUTE;
        }
    }
    return true;
}

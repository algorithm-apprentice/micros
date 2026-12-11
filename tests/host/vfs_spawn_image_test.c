#include "tests/host/vfs_spawn_test_fixture.h"

#include "lib/spawn/spawn_request.h"

#include <stdio.h>
#include <string.h>

#define EXPECT_TRUE(expression)                                                                    \
    do {                                                                                           \
        if (!(expression)) {                                                                       \
            fprintf(stderr, "%s:%d: expected %s\n", __FILE__, __LINE__, #expression);              \
            return false;                                                                          \
        }                                                                                          \
    } while (false)

struct successful_prepare_case {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    size_t request_size;
    size_t executable_size;
    uint64_t image_token;
};

static bool prepare_image_and_validate_transaction(struct vfs_spawn_test_context *context,
                                                   struct successful_prepare_case *test_case) {
    test_case->executable_size = MICROS_VFS_TRANSFER_MAX + 17;
    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, test_case->executable_size);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(
        &context->fixture, "child", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
        context->executable_bytes, test_case->executable_size));
    test_case->request_size = vfs_spawn_test_build_request(context, "/child");
    test_case->request =
        vfs_spawn_test_prepare_request(context, test_case->request_size, UINT64_C(0x101));
    EXPECT_TRUE(test_case->request.request_grant != MICROS_GRANT_NONE &&
                micros_vfs_handle_control(&context->state, &test_case->request,
                                          &context->fixture.io,
                                          &test_case->action) == MICROS_VFS_CORE_OK &&
                test_case->action.active && test_case->action.reply_token == UINT64_C(0x71) &&
                test_case->action.command == MICROS_VFS_CONTROL_PREPARE_IMAGE &&
                test_case->action.result == MICROS_VFS_CONTROL_RESULT_OK &&
                test_case->action.image_token != 0 &&
                test_case->action.executable_grant != MICROS_GRANT_NONE &&
                test_case->action.executable_size == test_case->executable_size &&
                test_case->action.request_grant != MICROS_GRANT_NONE &&
                test_case->action.request_size == test_case->request_size &&
                test_case->action.descriptor_token == 0 &&
                context->state.spawn.phase == MICROS_VFS_SPAWN_IMAGE_PREPARED &&
                context->state.spawn.pm_spawn_token == UINT64_C(0x101) &&
                context->state.spawn.image_token == test_case->action.image_token &&
                context->state.spawn.semantic_pid == UINT64_C(0x0000000100000007) &&
                context->state.spawn.parent_endpoint == context->parent_endpoint &&
                !context->state.spawn.trusted_init &&
                context->state.spawn.request_size == test_case->request_size &&
                context->state.spawn.executable_size == test_case->executable_size &&
                context->state.last_image_token == test_case->action.image_token &&
                memcmp(context->state.spawn_request_bytes, context->request_bytes,
                       test_case->request_size) == 0 &&
                memcmp(context->state.spawn_executable_bytes, context->executable_bytes,
                       test_case->executable_size) == 0 &&
                context->fixture.backend_grant_count == 2 &&
                micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    test_case->image_token = test_case->action.image_token;
    return true;
}

static bool prepared_image_grants_are_exact(struct vfs_spawn_test_context *context,
                                            const struct successful_prepare_case *test_case) {
    const struct vfs_test_backend_grant *executable_grant =
        vfs_test_fixture_backend_grant(&context->fixture, test_case->action.executable_grant);
    const struct vfs_test_backend_grant *request_grant =
        vfs_test_fixture_backend_grant(&context->fixture, test_case->action.request_grant);

    EXPECT_TRUE(executable_grant != NULL && executable_grant->endpoint == context->vm_endpoint &&
                executable_grant->local == context->state.spawn_executable_bytes &&
                executable_grant->length == test_case->executable_size &&
                executable_grant->permission == MICROS_GRANT_PERMISSION_READ &&
                request_grant != NULL && request_grant->endpoint == context->vm_endpoint &&
                request_grant->local == context->state.spawn_request_bytes &&
                request_grant->length == test_case->request_size &&
                request_grant->permission == MICROS_GRANT_PERMISSION_READ &&
                vfs_test_fixture_application_bytes(&context->fixture,
                                                   test_case->request.request_grant) != NULL);
    return true;
}

static bool release_image_and_validate_cleanup(struct vfs_spawn_test_context *context,
                                               struct successful_prepare_case *test_case) {
    struct micros_vfs_control_request release =
        vfs_spawn_test_release_request(context, UINT64_C(0x101), test_case->image_token);

    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &release, &context->fixture.io,
                                  &test_case->action) == MICROS_VFS_CORE_OK &&
        test_case->action.active && test_case->action.reply_token == UINT64_C(0x72) &&
        test_case->action.command == MICROS_VFS_CONTROL_RELEASE_IMAGE &&
        test_case->action.result == MICROS_VFS_CONTROL_RESULT_OK &&
        context->state.spawn.phase == MICROS_VFS_SPAWN_IDLE &&
        context->state.last_image_token == test_case->image_token &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        vfs_spawn_test_bytes_are_zero(context->state.spawn_request_bytes,
                                      sizeof(context->state.spawn_request_bytes)) &&
        vfs_spawn_test_bytes_are_zero(context->state.spawn_executable_bytes,
                                      sizeof(context->state.spawn_executable_bytes)) &&
        context->fixture.backend_grant_count == 0 && context->fixture.putnode_count == 1 &&
        micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    return true;
}

bool vfs_spawn_image_successful_prepare_release_run(struct vfs_spawn_test_context *context) {
    struct successful_prepare_case test_case;

    return prepare_image_and_validate_transaction(context, &test_case) &&
           prepared_image_grants_are_exact(context, &test_case) &&
           release_image_and_validate_cleanup(context, &test_case);
}

static bool missing_executable_rolls_back(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    request_size = vfs_spawn_test_build_request(context, "/missing");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x201));
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action) ==
            MICROS_VFS_CORE_OK &&
        action.result == MICROS_VFS_CONTROL_RESULT_NOT_FOUND &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        context->fixture.backend_grant_count == 0);
    return true;
}

static bool backend_no_space_rolls_back(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    request_size = vfs_spawn_test_build_request(context, "/capacity");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x206));
    context->fixture.inject_ramfs_result = true;
    context->fixture.injected_ramfs_operation = MICROS_VFS_RAMFS_LOOKUP;
    context->fixture.injected_ramfs_result = MICROS_RAMFS_RESULT_NO_SPACE;
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action) ==
            MICROS_VFS_CORE_OK &&
        action.result == MICROS_VFS_CONTROL_RESULT_NO_SPACE &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        context->fixture.backend_grant_count == 0 && context->fixture.putnode_count == 0);
    return true;
}

static bool non_executable_file_rolls_back(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, 64);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(&context->fixture, "plain",
                                                         MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
                                                         context->executable_bytes, 64));
    request_size = vfs_spawn_test_build_request(context, "/plain");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x202));
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action) ==
            MICROS_VFS_CORE_OK &&
        action.result == MICROS_VFS_CONTROL_RESULT_ACCESS &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        context->fixture.backend_grant_count == 0 && context->fixture.putnode_count == 1);
    return true;
}

static bool directory_executable_rolls_back(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    request_size = vfs_spawn_test_build_request(context, "/etc");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x203));
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action) ==
            MICROS_VFS_CORE_OK &&
        action.result == MICROS_VFS_CONTROL_RESULT_ACCESS &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        context->fixture.backend_grant_count == 0 && context->fixture.putnode_count == 1);
    return true;
}

static bool empty_executable_rolls_back(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(
        &context->fixture, "empty", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755), NULL, 0));
    request_size = vfs_spawn_test_build_request(context, "/empty");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x204));
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action) ==
            MICROS_VFS_CORE_OK &&
        action.result == MICROS_VFS_CONTROL_RESULT_EXECUTABLE &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        context->fixture.backend_grant_count == 0 && context->fixture.putnode_count == 1);
    return true;
}

static bool oversized_executable_rolls_back(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    context->state.mfs_root = true;
    vfs_spawn_test_fill_executable(context, MICROS_APPLICATION_EXECUTABLE_SIZE_MAX + 1);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(
        &context->fixture, "large", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
        context->executable_bytes, MICROS_APPLICATION_EXECUTABLE_SIZE_MAX + 1));
    request_size = vfs_spawn_test_build_request(context, "/large");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x205));
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action) ==
            MICROS_VFS_CORE_OK &&
        action.result == MICROS_VFS_CONTROL_RESULT_TOO_BIG &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        context->fixture.backend_grant_count == 0 && context->fixture.putnode_count == 1);
    return true;
}

bool vfs_spawn_image_expected_failures_run(struct vfs_spawn_test_context *context) {
    return missing_executable_rolls_back(context) && backend_no_space_rolls_back(context) &&
           non_executable_file_rolls_back(context) && directory_executable_rolls_back(context) &&
           empty_executable_rolls_back(context) && oversized_executable_rolls_back(context);
}

bool vfs_spawn_image_transaction_failures_run(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_request release;
    struct micros_vfs_control_result_action action;
    size_t request_size;
    uint64_t image_token;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, MICROS_VFS_TRANSFER_MAX + 1);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(
        &context->fixture, "child", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
        context->executable_bytes, MICROS_VFS_TRANSFER_MAX + 1));
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x301));
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK);
    image_token = action.image_token;
    context->snapshot = context->state;
    request.lifecycle_token = UINT64_C(0x302);
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_STATE &&
                memcmp(&context->state, &context->snapshot, sizeof(context->state)) == 0);
    release = vfs_spawn_test_release_request(context, UINT64_C(0x301), image_token + 1);
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &release, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_STATE &&
                memcmp(&context->state, &context->snapshot, sizeof(context->state)) == 0);
    release.image_token = image_token;
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &release, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK);

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, MICROS_VFS_TRANSFER_MAX + 1);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(
        &context->fixture, "short", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
        context->executable_bytes, MICROS_VFS_TRANSFER_MAX + 1));
    request_size = vfs_spawn_test_build_request(context, "/short");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x303));
    context->fixture.corrupt_read_count = true;
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action) ==
            MICROS_VFS_CORE_OK &&
        action.result == MICROS_VFS_CONTROL_RESULT_IO &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        context->fixture.backend_grant_count == 0 && context->fixture.putnode_count == 1);

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, 64);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(&context->fixture, "capacity",
                                                         MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
                                                         context->executable_bytes, 64));
    request_size = vfs_spawn_test_build_request(context, "/capacity");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x304));
    context->fixture.force_backend_grant_capacity = true;
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action) ==
            MICROS_VFS_CORE_OK &&
        action.result == MICROS_VFS_CONTROL_RESULT_NO_SPACE &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        context->fixture.backend_grant_count == 0);
    return true;
}

static bool trusted_init_prepare_and_release_are_exact(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_request release;
    struct micros_vfs_control_result_action action;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, 64);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(&context->fixture, "child",
                                                         MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
                                                         context->executable_bytes, 64));
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x401));
    request.parent_endpoint = 0;
    request.trusted_init = true;
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK &&
                context->state.spawn.trusted_init && context->state.spawn.parent_endpoint == 0);
    release = vfs_spawn_test_release_request(context, UINT64_C(0x401), action.image_token);
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &release, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK);
    return true;
}

static bool trusted_init_relative_path_is_rejected(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    request_size = vfs_spawn_test_build_request(context, "child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x402));
    request.parent_endpoint = 0;
    request.trusted_init = true;
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action) ==
            MICROS_VFS_CORE_OK &&
        action.result == MICROS_VFS_CONTROL_RESULT_STATE && context->fixture.ramfs_calls == 1 &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        vfs_spawn_test_bytes_are_zero(context->state.spawn_request_bytes,
                                      sizeof(context->state.spawn_request_bytes)));
    return true;
}

static bool trusted_init_descriptor_actions_are_rejected(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    request_size = vfs_spawn_test_build_request(context, "/child");
    vfs_spawn_test_write_u16_le(
        &context->request_bytes[MICROS_SPAWN_DESCRIPTOR_ACTION_COUNT_OFFSET], 1);
    vfs_spawn_test_write_u16_le(&context->request_bytes[MICROS_SPAWN_DESCRIPTOR_ACTIONS_OFFSET], 0);
    vfs_spawn_test_write_u16_le(&context->request_bytes[MICROS_SPAWN_DESCRIPTOR_ACTIONS_OFFSET + 2],
                                1);
    vfs_spawn_test_write_u32_le(&context->request_bytes[MICROS_SPAWN_DESCRIPTOR_ACTIONS_OFFSET + 4],
                                MICROS_SPAWN_DESCRIPTOR_DUPLICATE);
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x403));
    request.parent_endpoint = 0;
    request.trusted_init = true;
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_STATE &&
                context->fixture.ramfs_calls == 1 &&
                vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)));
    return true;
}

static bool
overlong_path_is_rejected_before_backend_lookup(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    char overlong_path[MICROS_VFS_NAME_MAX + 3];
    size_t request_size;
    size_t index;

    overlong_path[0] = '/';
    for (index = 1; index < sizeof(overlong_path) - 1; ++index) {
        overlong_path[index] = 'a';
    }
    overlong_path[sizeof(overlong_path) - 1] = 0;
    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    request_size = vfs_spawn_test_build_request(context, overlong_path);
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x404));
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action) ==
            MICROS_VFS_CORE_OK &&
        action.result == MICROS_VFS_CONTROL_RESULT_TOO_BIG && context->fixture.ramfs_calls == 1 &&
        context->fixture.putnode_count == 0 &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        vfs_spawn_test_bytes_are_zero(context->state.spawn_request_bytes,
                                      sizeof(context->state.spawn_request_bytes)));
    return true;
}

static bool non_root_prepare_image_preserves_pending_tty_backend_page(
    struct vfs_spawn_test_context *context
) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    uint8_t sentinel[16];
    size_t request_size;
    size_t executable_size = MICROS_VFS_TRANSFER_MAX + 17;

    memset(sentinel, 0x5a, sizeof(sentinel));
    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, executable_size);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(
        &context->fixture, "child", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
        context->executable_bytes, executable_size));
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(
        &context->fixture, "noexec", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
        context->executable_bytes, executable_size));

    /* Drop parent to non-root 1000:1000 via SYNC_CRED. */
    request = (struct micros_vfs_control_request){
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .command = MICROS_VFS_CONTROL_SYNC_CRED,
        .source = context->state.pm_endpoint,
        .reply_token = UINT64_C(0x70),
        .lifecycle_token = MICROS_VFS_SYNC_CRED_IDS | ((uint64_t)context->parent_endpoint << 32),
        .semantic_pid = UINT64_C(1000) | (UINT64_C(1000) << 32),
        .image_token = UINT64_C(1000) | (UINT64_C(1000) << 32),
    };
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK);

    /* Start a real pending TTY console read owning state.backend_page with sentinel bytes. */
    {
        struct micros_vfs_result_action read_action;
        micros_grant_t read_grant = vfs_test_fixture_add_application_grant(
            &context->fixture, context->parent_endpoint, MICROS_GRANT_PERMISSION_WRITE, NULL, 16
        );
        struct micros_vfs_request read_req = {
            .type = MICROS_VFS_MESSAGE_READ,
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = context->parent_endpoint,
            .reply_token = UINT64_C(0x69),
            .descriptor = 0,
            .grant = read_grant,
            .count = 16,
        };

        EXPECT_TRUE(read_grant != MICROS_GRANT_NONE &&
                    micros_vfs_handle_request(&context->state, &read_req, &context->fixture.io,
                                              &read_action) == MICROS_VFS_CORE_OK &&
                    !read_action.active &&
                    context->state.pending.state == MICROS_VFS_PENDING_TTY_READ_WAIT_COMPLETION &&
                    context->state.backend_page_owner == MICROS_VFS_PAGE_TTY_READ);
    }
    memcpy(context->state.backend_page, sentinel, sizeof(sentinel));

    /* Non-root PREPARE_IMAGE succeeds without touching backend_page or backend_page_owner. */
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x405));
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK &&
                context->state.backend_page_owner == MICROS_VFS_PAGE_TTY_READ &&
                memcmp(context->state.backend_page, sentinel, sizeof(sentinel)) == 0);
    request = vfs_spawn_test_release_request(context, UINT64_C(0x405), action.image_token);
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK);

    /* Non-root PREPARE_IMAGE on non-executable 0644 file fails with ACCESS, preserving backend_page. */
    request_size = vfs_spawn_test_build_request(context, "/noexec");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x406));
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_ACCESS &&
                context->state.backend_page_owner == MICROS_VFS_PAGE_TTY_READ &&
                memcmp(context->state.backend_page, sentinel, sizeof(sentinel)) == 0 &&
                vfs_spawn_test_bytes_are_zero(context->state.spawn_executable_bytes,
                                              sizeof(context->state.spawn_executable_bytes)) &&
                micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);

    /* PREPARE_IMAGE through a symlink also preserves pending backend_page! */
    {
        struct vfs_test_node *sym = NULL;

        for (size_t s = 1; s < MICROS_RAMFS_NODE_CAPACITY; ++s) {
            if (!context->fixture.nodes[s].live) {
                sym = &context->fixture.nodes[s];
                break;
            }
        }
        EXPECT_TRUE(sym != NULL);
        memset(sym, 0, sizeof(*sym));
        sym->live = true;
        sym->generation = 1;
        sym->mode = MICROS_RAMFS_MODE_SYMLINK | UINT32_C(0777);
        sym->size = 6;
        sym->parent = 0;
        sym->name_length = 4;
        memcpy(sym->name, "srun", 4);
        memcpy(sym->data, "/child", 6);
    }
    request_size = vfs_spawn_test_build_request(context, "/srun");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x407));
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK &&
                context->state.backend_page_owner == MICROS_VFS_PAGE_TTY_READ &&
                memcmp(context->state.backend_page, sentinel, sizeof(sentinel)) == 0);
    /* Complete pending TTY read so backend_page is free, then verify a symlink lookup while
     * SPAWN_IMAGE_PREPARED is active never corrupts spawn_request_bytes! */
    {
        struct micros_vfs_control_request intr = {
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_INTERRUPT_PROCESS,
            .source = context->state.pm_endpoint,
            .reply_token = UINT64_C(0x71),
            .lifecycle_token = MICROS_VFS_INTERRUPT_CONSOLE_ONLY,
            .child_endpoint = context->parent_endpoint,
        };
        struct micros_vfs_control_result_action intr_act;
        struct micros_vfs_result_action stat_act;
        struct micros_vfs_request stat_req;
        uint8_t saved_spawn[256];
        micros_grant_t sg;

        EXPECT_TRUE(micros_vfs_handle_control(&context->state, &intr, &context->fixture.io, &intr_act)
                        == MICROS_VFS_CORE_OK &&
                    intr_act.result == MICROS_VFS_CONTROL_RESULT_OK &&
                    context->state.backend_page_owner == MICROS_VFS_PAGE_FREE);
        memcpy(saved_spawn, context->state.spawn_request_bytes, sizeof(saved_spawn));
        sg = vfs_test_fixture_add_application_grant(
            &context->fixture, context->parent_endpoint, MICROS_GRANT_PERMISSION_READ,
            (const uint8_t *)"/srun", 6
        );
        stat_req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_STAT,
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = context->parent_endpoint,
            .reply_token = UINT64_C(0x72),
            .grant = sg,
            .path_length = 6,
        };
        EXPECT_TRUE(sg != MICROS_GRANT_NONE &&
                    micros_vfs_handle_request(&context->state, &stat_req, &context->fixture.io,
                                              &stat_act) == MICROS_VFS_CORE_OK &&
                    stat_act.result == MICROS_VFS_RESULT_OK &&
                    vfs_test_fixture_revoke_application_grant(&context->fixture, sg) &&
                    memcmp(saved_spawn, context->state.spawn_request_bytes, sizeof(saved_spawn)) == 0 &&
                    micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    }
    request = vfs_spawn_test_release_request(context, UINT64_C(0x407), action.image_token);
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK &&
                micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    return true;
}

bool vfs_spawn_image_trusted_init_bounds_run(struct vfs_spawn_test_context *context) {
    return trusted_init_prepare_and_release_are_exact(context) &&
           trusted_init_relative_path_is_rejected(context) &&
           trusted_init_descriptor_actions_are_rejected(context) &&
           overlong_path_is_rejected_before_backend_lookup(context) &&
           non_root_prepare_image_preserves_pending_tty_backend_page(context);
}

bool vfs_spawn_image_trusted_input_failures_run(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_result_action action;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    request_size = vfs_spawn_test_build_request(context, "/child");
    context->request_bytes[8] ^= 1;
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x501));
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_ERROR_INVARIANT &&
                !action.active && context->fixture.ramfs_calls == 1);

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    request_size = vfs_spawn_test_build_oversized_stack_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x505));
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_ERROR_INVARIANT &&
                !action.active && context->fixture.ramfs_calls == 1);

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x502));
    context->fixture.reject_client_validate = true;
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_ERROR_INVARIANT &&
                context->fixture.client_validate_calls == 1 &&
                context->fixture.client_copy_calls == 0 &&
                micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x503));
    context->fixture.reject_client_copy = true;
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_ERROR_INVARIANT &&
                context->fixture.client_validate_calls == 1 &&
                context->fixture.client_copy_calls == 1 &&
                micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x504));
    context->state.last_image_token = UINT64_MAX;
    context->snapshot = context->state;
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_ERROR_INVARIANT &&
                memcmp(&context->state, &context->snapshot, sizeof(context->state)) == 0);
    return true;
}

static bool exec_commit_closes_cloexec_and_wakes_pipe_reader(
    struct vfs_spawn_test_context *context
)
{
    struct micros_vfs_control_request request;
    struct micros_vfs_control_request commit;
    struct micros_vfs_control_result_action control_action;
    struct micros_vfs_request app_req;
    struct micros_vfs_result_action app_action;
    enum micros_vfs_trusted_result trusted_result;
    micros_endpoint_t peer_endpoint = UINT32_C(0x00001012);
    micros_grant_t peer_grant;
    uint32_t pipe_r;
    uint32_t pipe_w_cloexec;
    uint32_t pipe_w_keep;
    size_t request_size;
    size_t parent_slot;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    parent_slot = context->parent_endpoint
        & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U);
    vfs_spawn_test_fill_executable(context, 64);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(
        &context->fixture, "child", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
        context->executable_bytes, 64
    ));
    /* Attach a peer process to hold the pipe read end and block on READ. */
    EXPECT_TRUE(
        micros_vfs_attach_console(
            &context->state, peer_endpoint, 0, &trusted_result
        ) == MICROS_VFS_CORE_OK
        && trusted_result == MICROS_VFS_TRUSTED_OK
    );
    /* Parent creates a pipe with CLOEXEC on both ends, shares read end with peer, closes own read end. */
    app_req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_PIPE,
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = context->parent_endpoint,
        .reply_token = UINT64_C(0x701),
        .argument = MICROS_VFS_FD_CLOEXEC,
    };
    EXPECT_TRUE(
        micros_vfs_handle_request(&context->state, &app_req, &context->fixture.io, &app_action)
            == MICROS_VFS_CORE_OK
        && app_action.active && app_action.result == MICROS_VFS_RESULT_OK
    );
    pipe_r = app_action.descriptor;
    pipe_w_cloexec = app_action.mode;
    EXPECT_TRUE(
        micros_vfs_share_descriptor(
            &context->state, context->parent_endpoint, pipe_r, peer_endpoint, 3, &trusted_result
        ) == MICROS_VFS_CORE_OK
        && trusted_result == MICROS_VFS_TRUSTED_OK
    );
    app_req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_CLOSE,
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = context->parent_endpoint,
        .reply_token = UINT64_C(0x702),
        .descriptor = pipe_r,
    };
    EXPECT_TRUE(
        micros_vfs_handle_request(&context->state, &app_req, &context->fixture.io, &app_action)
            == MICROS_VFS_CORE_OK
        && app_action.active && app_action.result == MICROS_VFS_RESULT_OK
    );
    /* Parent also creates a second pipe WITHOUT CLOEXEC to verify it survives exec. */
    app_req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_PIPE,
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = context->parent_endpoint,
        .reply_token = UINT64_C(0x703),
        .argument = 0,
    };
    EXPECT_TRUE(
        micros_vfs_handle_request(&context->state, &app_req, &context->fixture.io, &app_action)
            == MICROS_VFS_CORE_OK
        && app_action.active && app_action.result == MICROS_VFS_RESULT_OK
    );
    pipe_w_keep = app_action.mode;

    /* Peer blocks reading from its pipe read end (fd 3). */
    peer_grant = vfs_test_fixture_add_application_grant(
        &context->fixture, peer_endpoint, MICROS_GRANT_PERMISSION_WRITE, NULL, 16
    );
    app_req = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_READ,
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = peer_endpoint,
        .reply_token = UINT64_C(0x704),
        .descriptor = 3,
        .grant = peer_grant,
        .count = 16,
    };
    EXPECT_TRUE(
        peer_grant != MICROS_GRANT_NONE
        && micros_vfs_handle_request(&context->state, &app_req, &context->fixture.io, &app_action)
            == MICROS_VFS_CORE_OK
        && !app_action.active
    );

    /* Prepare image for parent's exec, then run EXEC_COMMIT. */
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x705));
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &control_action)
            == MICROS_VFS_CORE_OK
        && control_action.result == MICROS_VFS_CONTROL_RESULT_OK
    );
    commit = (struct micros_vfs_control_request){
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .command = MICROS_VFS_CONTROL_EXEC_COMMIT,
        .source = context->fixture.pm_endpoint,
        .reply_token = UINT64_C(0x706),
        .lifecycle_token = UINT64_C(0x705),
        .image_token = control_action.image_token,
        .child_endpoint = context->parent_endpoint,
        .semantic_pid = request.semantic_pid,
    };
    /* Regression (ADR-0157): reject EXEC_COMMIT atomically if target owns pending console/pipe op. */
    {
        struct micros_vfs_request blocked_console_read = {
            .type = MICROS_VFS_MESSAGE_READ,
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = context->parent_endpoint,
            .reply_token = UINT64_C(0x709),
            .descriptor = 0,
            .grant = vfs_test_fixture_add_application_grant(
                &context->fixture, context->parent_endpoint, MICROS_GRANT_PERMISSION_WRITE, NULL, 8
            ),
            .count = 8,
        };
        static const uint8_t done_byte[] = "z";
        struct micros_vfs_control_result_action rejected_action;

        EXPECT_TRUE(
            blocked_console_read.grant != MICROS_GRANT_NONE
            && micros_vfs_handle_request(
                &context->state, &blocked_console_read, &context->fixture.io, &app_action
            ) == MICROS_VFS_CORE_OK
            && !app_action.active
            && context->state.pending.endpoint == context->parent_endpoint
        );
        EXPECT_TRUE(
            micros_vfs_handle_control(
                &context->state, &commit, &context->fixture.io, &rejected_action
            ) == MICROS_VFS_CORE_OK
            && rejected_action.result == MICROS_VFS_CONTROL_RESULT_STATE
            && context->state.spawn.phase == MICROS_VFS_SPAWN_IMAGE_PREPARED
            && context->state.processes[parent_slot].descriptors[pipe_w_cloexec] != 0
            && micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK
        );
        EXPECT_TRUE(
            vfs_test_fixture_complete_read(&context->fixture, done_byte, 1)
            && micros_vfs_handle_tty_notification(
                &context->state, MICROS_TTY_EVENT_COMPLETION, &context->fixture.io, &app_action
            ) == MICROS_VFS_CORE_OK
            && app_action.active
            && app_action.result == MICROS_VFS_RESULT_OK
        );
    }
    /* Also open two regular files: one kept across exec (lock preserved), one CLOEXEC (lock released!). */
    uint32_t lock_keep_fd;
    uint32_t lock_cloexec_fd;
    {
        micros_grant_t g1 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->parent_endpoint, MICROS_GRANT_PERMISSION_READ,
            (const uint8_t *)"/lkeep", 7
        );
        micros_grant_t g2 = vfs_test_fixture_add_application_grant(
            &context->fixture, context->parent_endpoint, MICROS_GRANT_PERMISSION_READ,
            (const uint8_t *)"/lclose", 8
        );
        struct micros_vfs_request oreq = {
            .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = context->parent_endpoint, .reply_token = UINT64_C(0x710),
            .grant = g1, .path_length = 7,
            .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE
                | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_CLOFORK,
            .mode = 0644,
        };
        EXPECT_TRUE(g1 != MICROS_GRANT_NONE
                    && micros_vfs_handle_request(&context->state, &oreq, &context->fixture.io, &app_action)
                        == MICROS_VFS_CORE_OK
                    && app_action.result == MICROS_VFS_RESULT_OK
                    && vfs_test_fixture_revoke_application_grant(&context->fixture, g1));
        lock_keep_fd = app_action.descriptor;
        EXPECT_TRUE(context->state.processes[parent_slot].descriptor_flags[lock_keep_fd]
                    == MICROS_VFS_FD_CLOFORK);
        oreq.reply_token = UINT64_C(0x711);
        oreq.grant = g2;
        oreq.path_length = 8;
        oreq.open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE
            | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_CLOEXEC;
        EXPECT_TRUE(g2 != MICROS_GRANT_NONE
                    && micros_vfs_handle_request(&context->state, &oreq, &context->fixture.io, &app_action)
                        == MICROS_VFS_CORE_OK
                    && app_action.result == MICROS_VFS_RESULT_OK
                    && vfs_test_fixture_revoke_application_grant(&context->fixture, g2));
        lock_cloexec_fd = app_action.descriptor;
        /* Lock both files from parent. */
        struct micros_vfs_request lreq = {
            .type = MICROS_VFS_MESSAGE_FLOCK, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = context->parent_endpoint, .reply_token = UINT64_C(0x712),
            .descriptor = lock_keep_fd, .command = MICROS_VFS_FLOCK_SETLK,
            .argument = ((uint32_t)MICROS_VFS_SEEK_SET << 16) | MICROS_VFS_LOCK_WR,
            .seek_offset = 0, .lock_length = 10,
        };
        EXPECT_TRUE(micros_vfs_handle_request(&context->state, &lreq, &context->fixture.io, &app_action)
                        == MICROS_VFS_CORE_OK
                    && app_action.result == MICROS_VFS_RESULT_OK);
        lreq.reply_token = UINT64_C(0x713);
        lreq.descriptor = lock_cloexec_fd;
        EXPECT_TRUE(micros_vfs_handle_request(&context->state, &lreq, &context->fixture.io, &app_action)
                        == MICROS_VFS_CORE_OK
                    && app_action.result == MICROS_VFS_RESULT_OK);
    }

    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &commit, &context->fixture.io, &control_action)
            == MICROS_VFS_CORE_OK
        && control_action.result == MICROS_VFS_CONTROL_RESULT_OK
        && context->state.spawn.phase == MICROS_VFS_SPAWN_IDLE
        && context->state.processes[parent_slot].descriptor_flags[lock_keep_fd] == 0
        && micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK
    );
    /* Verify non-CLOEXEC lock survived exec while CLOEXEC lock was released on exec! */
    {
        micros_grant_t gp1 = vfs_test_fixture_add_application_grant(
            &context->fixture, peer_endpoint, MICROS_GRANT_PERMISSION_READ,
            (const uint8_t *)"/lkeep", 7
        );
        micros_grant_t gp2 = vfs_test_fixture_add_application_grant(
            &context->fixture, peer_endpoint, MICROS_GRANT_PERMISSION_READ,
            (const uint8_t *)"/lclose", 8
        );
        struct micros_vfs_request oreq = {
            .type = MICROS_VFS_MESSAGE_OPEN, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = peer_endpoint, .reply_token = UINT64_C(0x714),
            .grant = gp1, .path_length = 7,
            .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE,
        };
        uint32_t peer_keep_fd;
        uint32_t peer_close_fd;

        EXPECT_TRUE(gp1 != MICROS_GRANT_NONE
                    && micros_vfs_handle_request(&context->state, &oreq, &context->fixture.io, &app_action)
                        == MICROS_VFS_CORE_OK
                    && app_action.result == MICROS_VFS_RESULT_OK
                    && vfs_test_fixture_revoke_application_grant(&context->fixture, gp1));
        peer_keep_fd = app_action.descriptor;
        oreq.reply_token = UINT64_C(0x715);
        oreq.grant = gp2;
        oreq.path_length = 8;
        EXPECT_TRUE(gp2 != MICROS_GRANT_NONE
                    && micros_vfs_handle_request(&context->state, &oreq, &context->fixture.io, &app_action)
                        == MICROS_VFS_CORE_OK
                    && app_action.result == MICROS_VFS_RESULT_OK
                    && vfs_test_fixture_revoke_application_grant(&context->fixture, gp2));
        peer_close_fd = app_action.descriptor;

        struct micros_vfs_request greq = {
            .type = MICROS_VFS_MESSAGE_FLOCK, .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = peer_endpoint, .reply_token = UINT64_C(0x716),
            .descriptor = peer_keep_fd,
            .command = MICROS_VFS_FLOCK_GETLK,
            .argument = ((uint32_t)MICROS_VFS_SEEK_SET << 16) | MICROS_VFS_LOCK_WR,
            .seek_offset = 0, .lock_length = 10,
        };
        EXPECT_TRUE(micros_vfs_handle_request(&context->state, &greq, &context->fixture.io, &app_action)
                        == MICROS_VFS_CORE_OK
                    && app_action.result == MICROS_VFS_RESULT_OK
                    && app_action.descriptor == MICROS_VFS_LOCK_WR);
        greq.reply_token = UINT64_C(0x717);
        greq.descriptor = peer_close_fd;
        EXPECT_TRUE(micros_vfs_handle_request(&context->state, &greq, &context->fixture.io, &app_action)
                        == MICROS_VFS_CORE_OK
                    && app_action.result == MICROS_VFS_RESULT_OK
                    && app_action.descriptor == MICROS_VFS_LOCK_UN);
    }
    /* Verify CLOEXEC fd closed, non-CLOEXEC fd kept, and peer woke with EOF (count == 0)! */
    EXPECT_TRUE(
        context->state.processes[parent_slot].descriptors[pipe_w_cloexec] == 0
        && context->state.processes[parent_slot].descriptor_flags[pipe_w_cloexec] == 0
        && context->state.processes[parent_slot].descriptors[pipe_w_keep] != 0
        && context->fixture.async_reply_count == 1
        && context->fixture.async_replies[0].reply_token == UINT64_C(0x704)
        && context->fixture.async_replies[0].result == MICROS_VFS_RESULT_OK
        && context->fixture.async_replies[0].transferred_count == 0
    );
    return true;
}

bool vfs_spawn_image_capacity_tokens_run(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_request release;
    struct micros_vfs_control_result_action action;
    size_t request_size;
    uint64_t first_image_token;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, 64);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(&context->fixture, "child",
                                                         MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
                                                         context->executable_bytes, 64));
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x601));
    context->fixture.backend_capacity_on_create_call = 4;
    EXPECT_TRUE(
        micros_vfs_handle_control(&context->state, &request, &context->fixture.io, &action) ==
            MICROS_VFS_CORE_OK &&
        action.result == MICROS_VFS_CONTROL_RESULT_NO_SPACE &&
        context->fixture.backend_create_calls == 4 && context->fixture.backend_grant_count == 0 &&
        context->fixture.putnode_count == 1 &&
        vfs_spawn_test_bytes_are_zero(&context->state.spawn, sizeof(context->state.spawn)) &&
        vfs_spawn_test_bytes_are_zero(context->state.spawn_request_bytes,
                                      sizeof(context->state.spawn_request_bytes)) &&
        vfs_spawn_test_bytes_are_zero(context->state.spawn_executable_bytes,
                                      sizeof(context->state.spawn_executable_bytes)));

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, 64);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(&context->fixture, "child",
                                                         MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
                                                         context->executable_bytes, 64));
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x602));
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK);
    first_image_token = action.image_token;
    release = vfs_spawn_test_release_request(context, UINT64_C(0x602), first_image_token);
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &release, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK);
    request.lifecycle_token = UINT64_C(0x603);
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK &&
                action.image_token == first_image_token + 1);
    release = vfs_spawn_test_release_request(context, UINT64_C(0x603), action.image_token);
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &release, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK);
    return exec_commit_closes_cloexec_and_wakes_pipe_reader(context);
}

struct prepared_snapshot_case {
    struct micros_vfs_control_result_action control_action;
    uint32_t descriptor;
};

static bool prepare_executable_snapshot(struct vfs_spawn_test_context *context,
                                        struct prepared_snapshot_case *test_case) {
    struct micros_vfs_control_request request;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, 64);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(&context->fixture, "child",
                                                         MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
                                                         context->executable_bytes, 64));
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x801));
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &test_case->control_action) == MICROS_VFS_CORE_OK &&
                test_case->control_action.result == MICROS_VFS_CONTROL_RESULT_OK);
    return true;
}

static bool grow_backing_vnode_without_mutating_snapshot(struct vfs_spawn_test_context *context,
                                                         struct prepared_snapshot_case *test_case) {
    static const uint8_t path[] = "/child";
    uint8_t write_bytes[65];
    struct micros_vfs_request application_request;
    struct micros_vfs_result_action application_action;
    micros_grant_t path_grant;
    micros_grant_t write_grant;

    memset(write_bytes, 0x5a, sizeof(write_bytes));
    path_grant =
        vfs_test_fixture_add_application_grant(&context->fixture, context->parent_endpoint,
                                               MICROS_GRANT_PERMISSION_READ, path, sizeof(path));
    application_request = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_OPEN,
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = context->parent_endpoint,
        .reply_token = UINT64_C(0x81),
        .grant = path_grant,
        .path_length = sizeof(path),
        .open_flags = MICROS_VFS_OPEN_WRITE,
    };
    EXPECT_TRUE(path_grant != MICROS_GRANT_NONE &&
                micros_vfs_handle_request(&context->state, &application_request,
                                          &context->fixture.io,
                                          &application_action) == MICROS_VFS_CORE_OK &&
                application_action.active && application_action.result == MICROS_VFS_RESULT_OK);
    test_case->descriptor = application_action.descriptor;
    write_grant = vfs_test_fixture_add_application_grant(
        &context->fixture, context->parent_endpoint, MICROS_GRANT_PERMISSION_READ, write_bytes,
        sizeof(write_bytes));
    application_request = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_WRITE,
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = context->parent_endpoint,
        .reply_token = UINT64_C(0x82),
        .descriptor = test_case->descriptor,
        .grant = write_grant,
        .count = sizeof(write_bytes),
    };
    EXPECT_TRUE(write_grant != MICROS_GRANT_NONE &&
                micros_vfs_handle_request(&context->state, &application_request,
                                          &context->fixture.io,
                                          &application_action) == MICROS_VFS_CORE_OK &&
                application_action.result == MICROS_VFS_RESULT_OK &&
                context->state.spawn.executable_size == 64 &&
                memcmp(context->state.spawn_executable_bytes, context->executable_bytes, 64) == 0 &&
                context->state.vnodes[context->state.spawn.executable_vnode - 1].size ==
                    sizeof(write_bytes) &&
                micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
    return true;
}

static bool release_snapshot_and_close_descriptor(struct vfs_spawn_test_context *context,
                                                  struct prepared_snapshot_case *test_case) {
    struct micros_vfs_control_request release = vfs_spawn_test_release_request(
        context, UINT64_C(0x801), test_case->control_action.image_token);
    struct micros_vfs_request application_request;
    struct micros_vfs_result_action application_action;

    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &release, &context->fixture.io,
                                          &test_case->control_action) == MICROS_VFS_CORE_OK &&
                test_case->control_action.result == MICROS_VFS_CONTROL_RESULT_OK);
    application_request = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_CLOSE,
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = context->parent_endpoint,
        .reply_token = UINT64_C(0x83),
        .descriptor = test_case->descriptor,
    };
    EXPECT_TRUE(micros_vfs_handle_request(&context->state, &application_request,
                                          &context->fixture.io,
                                          &application_action) == MICROS_VFS_CORE_OK &&
                application_action.result == MICROS_VFS_RESULT_OK);
    return true;
}

bool vfs_spawn_image_snapshot_run(struct vfs_spawn_test_context *context) {
    struct prepared_snapshot_case test_case;

    return prepare_executable_snapshot(context, &test_case) &&
           grow_backing_vnode_without_mutating_snapshot(context, &test_case) &&
           release_snapshot_and_close_descriptor(context, &test_case);
}

bool vfs_spawn_image_grant_alias_run(struct vfs_spawn_test_context *context) {
    static const uint8_t completion[] = "x";
    struct micros_vfs_control_request request;
    struct micros_vfs_control_request release;
    struct micros_vfs_control_result_action control_action;
    struct micros_vfs_request read_request;
    struct micros_vfs_result_action application_action;
    micros_grant_t application_grant;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, 64);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(&context->fixture, "child",
                                                         MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
                                                         context->executable_bytes, 64));
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x901));
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &control_action) == MICROS_VFS_CORE_OK &&
                control_action.result == MICROS_VFS_CONTROL_RESULT_OK);
    application_grant = vfs_test_fixture_add_application_grant(
        &context->fixture, context->parent_endpoint, MICROS_GRANT_PERMISSION_WRITE, NULL, 8);
    read_request = (struct micros_vfs_request){
        .type = MICROS_VFS_MESSAGE_READ,
        .version = MICROS_VFS_PROTOCOL_VERSION,
        .source = context->parent_endpoint,
        .reply_token = UINT64_C(0x91),
        .descriptor = 0,
        .grant = application_grant,
        .count = 8,
    };
    EXPECT_TRUE(application_grant != MICROS_GRANT_NONE &&
                micros_vfs_handle_request(&context->state, &read_request, &context->fixture.io,
                                          &application_action) == MICROS_VFS_CORE_OK &&
                !application_action.active &&
                context->state.pending.tty_grant != MICROS_GRANT_NONE &&
                micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);

    context->snapshot = context->state;
    context->snapshot.spawn.executable_grant = context->snapshot.pending.tty_grant;
    EXPECT_TRUE(micros_vfs_state_validate(&context->snapshot) == MICROS_VFS_CORE_ERROR_INVARIANT);
    context->snapshot = context->state;
    context->snapshot.spawn.request_grant = context->snapshot.pending.tty_grant;
    EXPECT_TRUE(micros_vfs_state_validate(&context->snapshot) == MICROS_VFS_CORE_ERROR_INVARIANT);

    EXPECT_TRUE(
        vfs_test_fixture_complete_read(&context->fixture, completion, sizeof(completion) - 1) &&
        micros_vfs_handle_tty_notification(&context->state, MICROS_TTY_EVENT_COMPLETION,
                                           &context->fixture.io,
                                           &application_action) == MICROS_VFS_CORE_OK &&
        application_action.active && application_action.result == MICROS_VFS_RESULT_OK);
    release = vfs_spawn_test_release_request(context, UINT64_C(0x901), control_action.image_token);
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &release, &context->fixture.io,
                                          &control_action) == MICROS_VFS_CORE_OK &&
                control_action.result == MICROS_VFS_CONTROL_RESULT_OK);
    return true;
}

bool vfs_spawn_image_state_corruption_run(struct vfs_spawn_test_context *context) {
    struct micros_vfs_control_request request;
    struct micros_vfs_control_request release;
    struct micros_vfs_control_result_action action;
    size_t request_size;

    EXPECT_TRUE(vfs_spawn_test_initialize_fixture(context));
    vfs_spawn_test_fill_executable(context, 64);
    EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(&context->fixture, "child",
                                                         MICROS_RAMFS_MODE_REGULAR | UINT32_C(0755),
                                                         context->executable_bytes, 64));
    request_size = vfs_spawn_test_build_request(context, "/child");
    request = vfs_spawn_test_prepare_request(context, request_size, UINT64_C(0x701));
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &request, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK);

    context->snapshot = context->state;
    ++context->snapshot.last_image_token;
    EXPECT_TRUE(micros_vfs_state_validate(&context->snapshot) == MICROS_VFS_CORE_ERROR_INVARIANT);
    context->snapshot = context->state;
    context->snapshot.spawn_request_bytes[request_size] = 1;
    EXPECT_TRUE(micros_vfs_state_validate(&context->snapshot) == MICROS_VFS_CORE_ERROR_INVARIANT);
    context->snapshot = context->state;
    context->snapshot.spawn_executable_bytes[64] = 1;
    EXPECT_TRUE(micros_vfs_state_validate(&context->snapshot) == MICROS_VFS_CORE_ERROR_INVARIANT);
    context->snapshot = context->state;
    context->snapshot.spawn.parent_endpoint = UINT32_C(0x00003008);
    EXPECT_TRUE(micros_vfs_state_validate(&context->snapshot) == MICROS_VFS_CORE_ERROR_INVARIANT);
    context->snapshot = context->state;
    context->snapshot.spawn.executable_size = 63;
    EXPECT_TRUE(micros_vfs_state_validate(&context->snapshot) == MICROS_VFS_CORE_ERROR_INVARIANT);

    release = vfs_spawn_test_release_request(context, UINT64_C(0x701), action.image_token);
    EXPECT_TRUE(micros_vfs_handle_control(&context->state, &release, &context->fixture.io,
                                          &action) == MICROS_VFS_CORE_OK &&
                action.result == MICROS_VFS_CONTROL_RESULT_OK);

    /* Fork descriptor cloning: shares open files & seek offsets, preserves FD_CLOEXEC,
     * rejects active pending console op atomically, and cleans up on child exit. */
    {
        static const uint8_t content[] = "abcdefgh";
        struct micros_vfs_request app_req = {0};
        struct micros_vfs_result_action app_act = {0};
        struct micros_vfs_control_request fork_req = {0};
        struct micros_vfs_control_request exit_req = {0};
        micros_endpoint_t child_ep = UINT32_C(0x00004009);
        uint32_t file_fd = 0;
        size_t parent_slot = 0;
        size_t child_slot = 0;

        EXPECT_TRUE(vfs_test_fixture_add_root_file_with_mode(
            &context->fixture, "seekfile", MICROS_RAMFS_MODE_REGULAR | UINT32_C(0644),
            content, 8
        ));
        app_req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_OPEN,
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = context->parent_endpoint,
            .reply_token = UINT64_C(0x810),
            .grant = vfs_test_fixture_add_application_grant(
                &context->fixture, context->parent_endpoint, MICROS_GRANT_PERMISSION_READ,
                (const uint8_t *)"/seekfile", 10
            ),
            .path_length = 10,
            .open_flags = MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_CLOEXEC,
        };
        EXPECT_TRUE(
            app_req.grant != MICROS_GRANT_NONE
            && micros_vfs_handle_request(&context->state, &app_req, &context->fixture.io, &app_act)
                == MICROS_VFS_CORE_OK
            && app_act.active && app_act.result == MICROS_VFS_RESULT_OK
        );
        file_fd = app_act.descriptor;

        /* Parent reads first 3 bytes ("abc") -> offset = 3. */
        app_req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_READ,
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = context->parent_endpoint,
            .reply_token = UINT64_C(0x811),
            .descriptor = file_fd,
            .grant = vfs_test_fixture_add_application_grant(
                &context->fixture, context->parent_endpoint, MICROS_GRANT_PERMISSION_WRITE,
                NULL, 3
            ),
            .count = 3,
        };
        EXPECT_TRUE(
            micros_vfs_handle_request(&context->state, &app_req, &context->fixture.io, &app_act)
                == MICROS_VFS_CORE_OK
            && app_act.result == MICROS_VFS_RESULT_OK && app_act.transferred_count == 3
        );

        /* Fork clones parent -> child_ep cleanly. */
        fork_req = (struct micros_vfs_control_request){
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_FORK_PROCESS,
            .source = context->fixture.pm_endpoint,
            .reply_token = UINT64_C(0x812),
            .lifecycle_token = UINT64_C(0x813),
            .parent_endpoint = context->parent_endpoint,
            .child_endpoint = child_ep,
            .semantic_pid = 42,
        };
        EXPECT_TRUE(
            micros_vfs_handle_control(&context->state, &fork_req, &context->fixture.io, &action)
                == MICROS_VFS_CORE_OK
            && action.result == MICROS_VFS_CONTROL_RESULT_OK
            && micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK
        );
        /* Duplicate fork onto existing child_ep must reject with STATE. */
        EXPECT_TRUE(
            micros_vfs_handle_control(&context->state, &fork_req, &context->fixture.io, &action)
                == MICROS_VFS_CORE_OK
            && action.result == MICROS_VFS_CONTROL_RESULT_STATE
        );

        for (size_t i = 0; i < MICROS_VFS_PROCESS_CAPACITY; ++i) {
            if (context->state.processes[i].state == MICROS_VFS_PROCESS_ACTIVE) {
                if (context->state.processes[i].endpoint == context->parent_endpoint) {
                    parent_slot = i;
                } else if (context->state.processes[i].endpoint == child_ep) {
                    child_slot = i;
                }
            }
        }
        /* Child shares exact open_file AND preserves FD_CLOEXEC! */
        EXPECT_TRUE(
            context->state.processes[child_slot].descriptors[file_fd]
                == context->state.processes[parent_slot].descriptors[file_fd]
            && context->state.processes[child_slot].descriptor_flags[file_fd]
                == MICROS_VFS_FD_CLOEXEC
            && context->state.open_files[
                context->state.processes[child_slot].descriptors[file_fd] - 1
            ].reference_count == 2
        );

        /* Child reads 2 bytes -> gets "de" and advances shared offset to 5! */
        app_req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_READ,
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = child_ep,
            .reply_token = UINT64_C(0x814),
            .descriptor = file_fd,
            .grant = vfs_test_fixture_add_application_grant(
                &context->fixture, child_ep, MICROS_GRANT_PERMISSION_WRITE, NULL, 2
            ),
            .count = 2,
        };
        EXPECT_TRUE(
            micros_vfs_handle_request(&context->state, &app_req, &context->fixture.io, &app_act)
                == MICROS_VFS_CORE_OK
            && app_act.result == MICROS_VFS_RESULT_OK && app_act.transferred_count == 2
            && memcmp(
                vfs_test_fixture_application_bytes(&context->fixture, app_req.grant), "de", 2
            ) == 0
        );
        /* Parent now reads next 3 bytes -> gets "fgh" from shared offset 5! */
        app_req = (struct micros_vfs_request){
            .type = MICROS_VFS_MESSAGE_READ,
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .source = context->parent_endpoint,
            .reply_token = UINT64_C(0x815),
            .descriptor = file_fd,
            .grant = vfs_test_fixture_add_application_grant(
                &context->fixture, context->parent_endpoint, MICROS_GRANT_PERMISSION_WRITE,
                NULL, 3
            ),
            .count = 3,
        };
        EXPECT_TRUE(
            micros_vfs_handle_request(&context->state, &app_req, &context->fixture.io, &app_act)
                == MICROS_VFS_CORE_OK
            && app_act.result == MICROS_VFS_RESULT_OK && app_act.transferred_count == 3
            && memcmp(
                vfs_test_fixture_application_bytes(&context->fixture, app_req.grant), "fgh", 3
            ) == 0
        );

        /* Static service endpoints must be rejected cleanly without mutating state. */
        {
            const micros_endpoint_t static_eps[5] = {
                context->state.self_endpoint,
                context->state.vm_endpoint,
                context->state.pm_endpoint,
                context->state.ramfs_endpoint,
                context->state.tty_endpoint,
            };
            size_t i;

            for (i = 0; i < 5; ++i) {
                fork_req.child_endpoint = static_eps[i];
                EXPECT_TRUE(
                    micros_vfs_handle_control(
                        &context->state, &fork_req, &context->fixture.io, &action
                    ) == MICROS_VFS_CORE_OK
                    && action.result == MICROS_VFS_CONTROL_RESULT_STATE
                    && micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK
                );
            }
            /* Conflicting generation occupying an active endpoint slot is rejected atomically. */
            fork_req.child_endpoint = child_ep + (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS);
            context->snapshot = context->state;
            EXPECT_TRUE(
                micros_vfs_handle_control(
                    &context->state, &fork_req, &context->fixture.io, &action
                ) == MICROS_VFS_CORE_OK
                && action.result == MICROS_VFS_CONTROL_RESULT_STATE
                && memcmp(&context->state, &context->snapshot, sizeof(context->state)) == 0
            );
            fork_req.child_endpoint = child_ep;
        }

        /* Child exit releases child references cleanly while parent open_file ref_count returns to 1. */
        exit_req = (struct micros_vfs_control_request){
            .version = MICROS_VFS_PROTOCOL_VERSION,
            .command = MICROS_VFS_CONTROL_EXIT_PROCESS,
            .source = context->fixture.pm_endpoint,
            .reply_token = UINT64_C(0x816),
            .lifecycle_token = UINT64_C(0x817),
            .child_endpoint = child_ep,
            .semantic_pid = 42,
        };
        EXPECT_TRUE(
            micros_vfs_handle_control(&context->state, &exit_req, &context->fixture.io, &action)
                == MICROS_VFS_CORE_OK
            && action.result == MICROS_VFS_CONTROL_RESULT_OK
            && context->state.open_files[
                context->state.processes[parent_slot].descriptors[file_fd] - 1
            ].reference_count == 1
            && micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK
        );

        /* VFS04: Linear fork_rollback atomically restores root/cwd/open_files/vnodes on
         * open-file and map-pin UINT32_MAX overflow. */
        {
            uint16_t file_ref = context->state.processes[parent_slot].descriptors[file_fd];
            uint16_t file_vnode = context->state.open_files[file_ref - 1].vnode;
            uint32_t saved_file_refs = context->state.open_files[file_ref - 1].reference_count;
            uint32_t saved_vnode_refs = context->state.vnodes[file_vnode - 1].local_reference_count;
            struct micros_vfs_control_request overflow_fork = {
                .version = MICROS_VFS_PROTOCOL_VERSION,
                .command = MICROS_VFS_CONTROL_FORK_PROCESS,
                .source = context->fixture.pm_endpoint,
                .reply_token = UINT64_C(0x818),
                .lifecycle_token = UINT64_C(0x819),
                .parent_endpoint = context->parent_endpoint,
                .child_endpoint = child_ep,
                .semantic_pid = 43,
            };

            /* 1. Open-file refcount overflow on file_fd rolls back earlier fds + root/cwd. */
            context->state.open_files[file_ref - 1].reference_count = UINT32_MAX;
            context->snapshot = context->state;
            EXPECT_TRUE(
                micros_vfs_handle_control(
                    &context->state, &overflow_fork, &context->fixture.io, &action
                ) == MICROS_VFS_CORE_OK
                && action.result == MICROS_VFS_CONTROL_RESULT_NO_SPACE
                && memcmp(&context->state, &context->snapshot, sizeof(context->state)) == 0
            );
            context->state.open_files[file_ref - 1].reference_count = saved_file_refs;

            /* 2. Map-pin vnode refcount overflow on second pin rolls back first pin + all fds + root/cwd. */
            context->state.processes[parent_slot].map_pins[0] = file_vnode;
            context->state.processes[parent_slot].map_pins[1] = file_vnode;
            context->state.vnodes[file_vnode - 1].local_reference_count = UINT32_MAX - 1;
            context->snapshot = context->state;
            EXPECT_TRUE(
                micros_vfs_handle_control(
                    &context->state, &overflow_fork, &context->fixture.io, &action
                ) == MICROS_VFS_CORE_OK
                && action.result == MICROS_VFS_CONTROL_RESULT_NO_SPACE
                && memcmp(&context->state, &context->snapshot, sizeof(context->state)) == 0
            );
            context->state.processes[parent_slot].map_pins[0] = 0;
            context->state.processes[parent_slot].map_pins[1] = 0;
            context->state.vnodes[file_vnode - 1].local_reference_count = saved_vnode_refs;
            EXPECT_TRUE(micros_vfs_state_validate(&context->state) == MICROS_VFS_CORE_OK);
        }
    }
    return true;
}

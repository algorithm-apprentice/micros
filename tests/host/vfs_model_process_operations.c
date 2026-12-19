#include "tests/host/vfs_model_internal.h"

bool model_attach_second(struct vfs_model *selected) {
    enum vfs_trusted_result result;

    MODEL_EXPECT(selected,
                 vfs_attach_console(&selected->production, VFS_MODEL_SECOND_ENDPOINT, 0,
                                           &result) == VFS_CORE_OK &&
                     result == VFS_TRUSTED_OK &&
                     reference_attach(&selected->reference, VFS_MODEL_SECOND_ENDPOINT));
    ++selected->coverage.attach;
    return compare_transition(selected);
}

bool model_detach_and_finish_cycle(struct vfs_model *selected) {
    enum vfs_trusted_result result;
    size_t process_slot;
    struct vfs_request request;
    struct vfs_result_action action;

    if (reference_find_process(&selected->reference, VFS_MODEL_SECOND_ENDPOINT, &process_slot)) {
        MODEL_EXPECT(selected,
                     vfs_detach(&selected->production, VFS_MODEL_SECOND_ENDPOINT,
                                       &selected->fixture.io, &result) == VFS_CORE_OK &&
                         result == VFS_TRUSTED_OK &&
                         reference_detach(selected, VFS_MODEL_SECOND_ENDPOINT));
        ++selected->coverage.detach;
    } else {
        MODEL_EXPECT(selected,
                     vfs_detach(&selected->production, VFS_MODEL_SECOND_ENDPOINT,
                                       &selected->fixture.io, &result) == VFS_CORE_OK &&
                         result == VFS_TRUSTED_NOT_FOUND);
    }
    MODEL_EXPECT(selected, compare_transition(selected));
    MODEL_EXPECT(selected, vfs_test_fixture_drain_output(&selected->fixture) == 0);
    request = model_request(VFS_MESSAGE_CLOSE, VFS_MODEL_FIRST_ENDPOINT, selected->step + 1);
    request.version = 2;
    MODEL_EXPECT(selected,
                 vfs_handle_request(&selected->production, &request, &selected->fixture.io,
                                           &action) == VFS_CORE_OK &&
                     action.result == VFS_RESULT_BAD_VERSION);
    ++selected->coverage.malformed;
    return compare_transition(selected);
}

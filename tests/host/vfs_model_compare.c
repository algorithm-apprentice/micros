#include "tests/host/vfs_model_internal.h"

#include <string.h>

bool compare_complete_state(struct vfs_model *selected) {
    size_t expected_backend_grants = 0;
    size_t node_slot;

    if (selected->reference.pending.state == VFS_PENDING_TTY_READ_WAIT_COMPLETION ||
        selected->reference.pending.state == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION) {
        expected_backend_grants = 1;
    }
    MODEL_EXPECT(selected, vfs_state_validate(&selected->production) == VFS_CORE_OK);
    MODEL_EXPECT(
        selected,
        selected->production.phase == VFS_PHASE_MOUNTED &&
            selected->production.self_endpoint == VFS_MODEL_VFS_ENDPOINT &&
            selected->production.ramfs_endpoint == VFS_MODEL_RAMFS_ENDPOINT &&
            selected->production.tty_endpoint == VFS_MODEL_TTY_ENDPOINT &&
            selected->production.next_tty_request_id == selected->reference.next_tty_request_id &&
            selected->production.client_page_owner == selected->reference.client_page_owner &&
            selected->production.backend_page_owner == VFS_PAGE_FREE &&
            selected->production.tty_page_owner == selected->reference.backend_page_owner &&
            memcmp(&selected->production.pending_ops[0], &selected->reference.pending,
                   sizeof(selected->reference.pending)) == 0 &&
            memcmp(selected->production.processes, selected->reference.processes,
                   sizeof(selected->reference.processes)) == 0 &&
            memcmp(selected->production.open_files, selected->reference.open_files,
                   sizeof(selected->reference.open_files)) == 0 &&
            memcmp(selected->production.vnodes, selected->reference.vnodes,
                   sizeof(selected->reference.vnodes)) == 0 &&
            selected->fixture.backend_grant_count == expected_backend_grants);
    for (size_t i = 1; i < VFS_PENDING_OPERATION_CAPACITY; ++i) {
        struct vfs_pending_operation zero_pending;

        memset(&zero_pending, 0, sizeof(zero_pending));
        MODEL_EXPECT(
            selected,
            memcmp(&selected->production.pending_ops[i], &zero_pending, sizeof(zero_pending)) == 0
        );
    }
    if (selected->reference.pending.state == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION) {
        MODEL_EXPECT(selected,
                     selected->pending_write_length == selected->reference.pending.count &&
                         memcmp(selected->production.tty_page, selected->pending_write_bytes,
                                selected->pending_write_length) == 0);
    } else {
        MODEL_EXPECT(selected, selected->pending_write_length == 0);
    }
    for (node_slot = 0; node_slot < RAMFS_NODE_CAPACITY; ++node_slot) {
        MODEL_EXPECT(selected, selected->fixture.nodes[node_slot].backend_references ==
                                   reference_backend_references(&selected->reference, node_slot));
    }
    return true;
}

bool compare_transition(struct vfs_model *selected) {
    if (!compare_complete_state(selected)) {
        return false;
    }
    ++selected->transition_checks;
    return true;
}

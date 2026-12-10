#ifndef MICROS_TESTS_HOST_VFS_TEST_FIXTURE_H
#define MICROS_TESTS_HOST_VFS_TEST_FIXTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "servers/vfs/vfs_core.h"

enum {
    VFS_TEST_APPLICATION_GRANT_CAPACITY = 32,
    VFS_TEST_NODE_DATA_CAPACITY =
        MICROS_APPLICATION_EXECUTABLE_SIZE_MAX + 1,
};

struct vfs_test_application_grant {
    bool active;
    micros_endpoint_t endpoint;
    uint32_t permission;
    size_t length;
    uint8_t bytes[MICROS_VFS_TRANSFER_MAX];
};

struct vfs_test_backend_grant {
    bool active;
    micros_endpoint_t endpoint;
    uint8_t *local;
    size_t length;
    uint32_t permission;
};

struct vfs_test_node {
    bool live;
    bool unlinked;
    uint32_t generation;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t backend_references;
    uint16_t parent;
    uint16_t name_length;
    uint64_t size;
    uint64_t atime_ns;
    uint64_t mtime_ns;
    uint64_t ctime_ns;
    uint8_t name[MICROS_RAMFS_NAME_MAX];
    uint8_t data[VFS_TEST_NODE_DATA_CAPACITY];
};

struct vfs_test_tty_request {
    bool active;
    uint64_t request_id;
    micros_grant_t grant;
    uint64_t count;
};

struct vfs_test_tty_completion {
    bool active;
    uint64_t request_id;
    uint64_t count;
};

struct vfs_test_fixture {
    struct micros_vfs_io io;
    micros_endpoint_t vfs_endpoint;
    micros_endpoint_t vm_endpoint;
    micros_endpoint_t pm_endpoint;
    micros_endpoint_t ramfs_endpoint;
    micros_endpoint_t tty_endpoint;
    micros_endpoint_t net_endpoint;
    struct vfs_test_application_grant
        application_grants[VFS_TEST_APPLICATION_GRANT_CAPACITY];
    struct vfs_test_backend_grant
        backend_grants[MICROS_GRANT_CAPACITY];
    size_t backend_grant_count;
    struct vfs_test_node nodes[MICROS_RAMFS_NODE_CAPACITY];
    bool mounted;
    struct vfs_test_tty_request pending_read;
    struct vfs_test_tty_request pending_write;
    struct vfs_test_tty_completion read_completion;
    struct vfs_test_tty_completion write_completion;
    uint8_t tty_queued_input[MICROS_TTY_TRANSFER_MAX];
    size_t tty_queued_input_length;
    bool tty_output_busy;
    bool defer_tty_write;
    bool tty_test_drain_armed;
    bool tty_output_stopped;
    uint64_t tty_winsize_packed;
    uint64_t tty_ticks;
    bool tty_poll_ready;
    uint32_t tty_last_flow_action;
    uint32_t tty_drain_calls;
    /* Last completed source payload, not a model of the physical UART FIFO. */
    uint8_t tty_output[MICROS_TTY_TRANSFER_MAX];
    size_t tty_output_length;
    size_t client_validate_calls;
    size_t client_copy_calls;
    size_t backend_create_calls;
    size_t backend_revoke_calls;
    size_t backend_capacity_on_create_call;
    size_t ramfs_calls;
    size_t tty_calls;
    size_t putnode_calls;
    uint64_t putnode_count;
    uint64_t last_putnode;
    uint32_t last_putnode_count;
    bool reject_client_validate;
    bool reject_client_copy;
    bool force_backend_grant_capacity;
    bool force_backend_grant_invariant;
    bool force_backend_revoke_invariant;
    bool force_ramfs_invariant;
    bool force_tty_invariant;
    bool corrupt_directory_record;
    bool corrupt_read_count;
    bool inject_ramfs_result;
    enum micros_vfs_ramfs_operation injected_ramfs_operation;
    enum micros_ramfs_result injected_ramfs_result;
    bool inject_tty_result;
    uint64_t read_completion_timestamp;
    enum micros_vfs_tty_operation injected_tty_operation;
    enum micros_tty_result injected_tty_result;
    struct micros_vfs_result_action async_replies[32];
    size_t async_reply_count;
    bool fail_vm_authorize;
    uint32_t vm_authorize_calls;
    micros_endpoint_t last_vm_auth_caller;
    uint64_t last_vm_auth_key;
    uint32_t last_vm_auth_max_prot;
    uint32_t vm_populate_calls;
    uint64_t last_vm_pop_va;
    uint64_t last_vm_pop_key;
    uint64_t last_vm_pop_page_idx;
    uint8_t last_vm_pop_bytes[16];
};

void vfs_test_fixture_initialize(
    struct vfs_test_fixture *fixture,
    micros_endpoint_t vfs_endpoint,
    micros_endpoint_t vm_endpoint,
    micros_endpoint_t pm_endpoint,
    micros_endpoint_t ramfs_endpoint,
    micros_endpoint_t tty_endpoint
);

micros_grant_t vfs_test_fixture_add_application_grant(
    struct vfs_test_fixture *fixture,
    micros_endpoint_t endpoint,
    uint32_t permission,
    const uint8_t *bytes,
    size_t length
);

bool vfs_test_fixture_revoke_application_grant(
    struct vfs_test_fixture *fixture,
    micros_grant_t grant
);

uint8_t *vfs_test_fixture_application_bytes(
    struct vfs_test_fixture *fixture,
    micros_grant_t grant
);

uint64_t vfs_test_fixture_find_path(
    const struct vfs_test_fixture *fixture,
    const char *path
);

bool vfs_test_fixture_add_root_file(
    struct vfs_test_fixture *fixture,
    const char *name,
    const uint8_t *bytes,
    size_t length
);

bool vfs_test_fixture_add_root_file_with_mode(
    struct vfs_test_fixture *fixture,
    const char *name,
    uint32_t mode,
    const uint8_t *bytes,
    size_t length
);

const struct vfs_test_backend_grant *
vfs_test_fixture_backend_grant(
    const struct vfs_test_fixture *fixture,
    micros_grant_t grant
);

bool vfs_test_fixture_complete_read(
    struct vfs_test_fixture *fixture,
    const uint8_t *bytes,
    size_t length
);

bool vfs_test_fixture_complete_write(struct vfs_test_fixture *fixture);

bool vfs_test_fixture_queue_input(
    struct vfs_test_fixture *fixture,
    const uint8_t *bytes,
    size_t length
);

uint64_t vfs_test_fixture_drain_output(
    struct vfs_test_fixture *fixture
);

#endif

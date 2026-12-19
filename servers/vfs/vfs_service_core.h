#ifndef MICROS_SERVERS_VFS_SERVICE_CORE_H
#define MICROS_SERVERS_VFS_SERVICE_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/bootstrap.h"
#include "micros/ipc.h"
#include "servers/vfs/vfs_core.h"

enum vfs_service_error {
    VFS_SERVICE_OK = 0,
    VFS_SERVICE_ERROR_ARGUMENT,
    VFS_SERVICE_ERROR_INVARIANT,
};

enum vfs_protocol_status {
    VFS_PROTOCOL_OK = 0,
    VFS_PROTOCOL_BAD_TYPE,
    VFS_PROTOCOL_BAD_VERSION,
    VFS_PROTOCOL_MALFORMED,
    VFS_PROTOCOL_INVARIANT,
};

enum vfs_control_protocol_status {
    VFS_CONTROL_PROTOCOL_OK = 0,
    VFS_CONTROL_PROTOCOL_BAD_TYPE,
    VFS_CONTROL_PROTOCOL_BAD_VERSION,
    VFS_CONTROL_PROTOCOL_MALFORMED,
    VFS_CONTROL_PROTOCOL_CALLER,
    VFS_CONTROL_PROTOCOL_INVARIANT,
};

struct vfs_service_endpoints {
    micros_endpoint_t launcher;
    micros_endpoint_t vm;
    micros_endpoint_t pm;
    micros_endpoint_t tty;
    micros_endpoint_t ramfs;
    micros_endpoint_t self;
    micros_endpoint_t net;
    micros_endpoint_t ds;
    micros_endpoint_t rs;
};

struct vfs_service_reply_action {
    bool active;
    uint64_t reply_token;
    struct micros_ipc_message message;
};

bool vfs_service_validate_configuration(
    const volatile struct micros_bootstrap_service_config *config,
    struct vfs_service_endpoints *endpoints
);

bool vfs_service_validate_mfs_configuration(
    const volatile struct micros_bootstrap_service_config *config,
    struct vfs_service_endpoints *endpoints
);

bool vfs_service_validate_net_configuration(
    const volatile struct micros_bootstrap_service_config *config,
    struct vfs_service_endpoints *endpoints
);

bool vfs_service_validate_full_os_configuration(
    const volatile struct micros_bootstrap_service_config *config,
    struct vfs_service_endpoints *endpoints
);

#if defined(MICROS_BUILD_VFS_SERVICE_TEST)
bool vfs_service_validate_test_configuration(
    const volatile struct micros_bootstrap_service_config *config,
    struct vfs_service_endpoints *endpoints,
    micros_endpoint_t *application_endpoint
);
#endif

enum vfs_protocol_status vfs_service_decode_request(
    const struct micros_ipc_message *message,
    struct vfs_request *request
);

enum vfs_control_protocol_status
vfs_service_decode_pm_control(
    micros_endpoint_t pm_endpoint,
    const struct micros_ipc_message *message,
    struct vfs_control_request *request
);

enum vfs_service_error vfs_service_build_result(
    const struct vfs_result_action *result,
    struct micros_ipc_message *message
);

enum vfs_service_error
vfs_service_build_pm_control_result(
    const struct vfs_control_result_action *result,
    struct micros_ipc_message *message
);

enum vfs_service_error vfs_service_build_ramfs_call(
    const struct vfs_ramfs_request *request,
    struct micros_ipc_message *message
);

enum vfs_service_error vfs_service_decode_ramfs_result(
    micros_endpoint_t ramfs_endpoint,
    const struct vfs_ramfs_request *request,
    const struct micros_ipc_message *message,
    struct vfs_ramfs_response *response
);

enum vfs_service_error vfs_service_build_tty_call(
    const struct vfs_tty_request *request,
    struct micros_ipc_message *message
);

enum vfs_service_error vfs_service_decode_tty_result(
    micros_endpoint_t tty_endpoint,
    const struct vfs_tty_request *request,
    const struct micros_ipc_message *message,
    struct vfs_tty_response *response
);

enum vfs_service_error vfs_service_handle_message(
    struct micros_vfs_state *state,
    const struct micros_ipc_message *message,
    const struct micros_vfs_io *io,
    struct vfs_service_reply_action *action
);

#endif

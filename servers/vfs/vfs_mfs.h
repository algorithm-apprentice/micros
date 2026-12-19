#ifndef MICROS_SERVERS_VFS_VFS_MFS_H
#define MICROS_SERVERS_VFS_VFS_MFS_H

#include "micros/runtime.h"
#include "servers/vfs/vfs_core.h"

struct micros_vfs_mfs {
    const struct micros_vfs_io *io;
    micros_runtime_result_t (*exchange)(
        micros_endpoint_t endpoint,
        struct micros_ipc_message *message
    );
    micros_endpoint_t endpoint;
};

enum vfs_backend_status vfs_mfs_call(
    const struct micros_vfs_mfs *mount,
    const struct vfs_ramfs_request *request,
    struct vfs_ramfs_response *response
);

#endif

#ifndef MICROS_SERVERS_VFS_VFS_MFS_H
#define MICROS_SERVERS_VFS_VFS_MFS_H

#include "micros/runtime.h"
#include "servers/vfs/vfs_core.h"

struct vfs_mfs {
    const struct vfs_io *io;
    micros_runtime_result_t (*exchange)(
        endpoint_t endpoint,
        struct ipc_message *message
    );
    endpoint_t endpoint;
    bool ext2_root;
    uint32_t inode_count;
    uint32_t block_size;
};

enum vfs_backend_status vfs_mfs_call(
    struct vfs_mfs *mount,
    const struct vfs_ramfs_request *request,
    struct vfs_ramfs_response *response
);

bool vfs_mfs_build_async_io(
    const struct vfs_mfs *mount,
    const struct vfs_ramfs_request *request,
    uint32_t async_id,
    struct ipc_message *message_out
);

bool vfs_mfs_decode_async_result(
    endpoint_t mfs_endpoint,
    const struct ipc_message *message,
    uint32_t *async_id_out,
    uint32_t *request_type_out,
    struct vfs_ramfs_response *response_out
);

#endif

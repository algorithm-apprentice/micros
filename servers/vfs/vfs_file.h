#ifndef MICROS_SERVERS_VFS_FILE_H
#define MICROS_SERVERS_VFS_FILE_H

#include "micros/vm_file.h"
#include "servers/vfs/vfs_service_core.h"

struct micros_vfs_file_pending {
    struct micros_vfs_request application;
    uint64_t file_offset;
    uint64_t last_serial;
    uint16_t open_file;
};

bool micros_vfs_file_handle(
    struct micros_vfs_state *state, struct micros_vfs_file_pending *pending,
    const struct micros_vfs_io *io, uint8_t page[MICROS_VM_FILE_PAGE_SIZE],
    const struct micros_ipc_message *message,
    struct micros_vfs_service_reply_action *action
);

bool micros_vfs_file_release_process(
    struct micros_vfs_state *state, struct micros_vfs_file_pending *pending,
    micros_endpoint_t application
);

#endif

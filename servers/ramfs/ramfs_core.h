#ifndef MICROS_SERVERS_RAMFS_CORE_H
#define MICROS_SERVERS_RAMFS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/ramfs.h"

#define RAMFS_BLOCK_NONE UINT16_MAX
#define RAMFS_NODE_NONE UINT16_MAX

enum ramfs_phase {
    RAMFS_PHASE_UNINITIALIZED = 0,
    RAMFS_PHASE_READY_UNMOUNTED,
    RAMFS_PHASE_MOUNTED,
};

enum ramfs_core_error {
    RAMFS_CORE_OK = 0,
    RAMFS_CORE_ERROR_ARGUMENT,
    RAMFS_CORE_ERROR_SEED,
    RAMFS_CORE_ERROR_INVARIANT,
};

enum ramfs_protocol_status {
    RAMFS_PROTOCOL_OK = 0,
    RAMFS_PROTOCOL_BAD_TYPE,
    RAMFS_PROTOCOL_BAD_VERSION,
    RAMFS_PROTOCOL_MALFORMED,
    RAMFS_PROTOCOL_INVARIANT,
};

enum ramfs_copy_direction {
    RAMFS_COPY_FROM_VFS = 0,
    RAMFS_COPY_TO_VFS,
};

enum ramfs_copy_result {
    RAMFS_COPY_OK = 0,
    RAMFS_COPY_REJECTED,
    RAMFS_COPY_INVARIANT,
};

struct micros_ramfs_request {
    uint32_t type;
    micros_endpoint_t source;
    uint64_t reply_token;
    uint64_t node;
    uint64_t start;
    uint64_t root;
    uint64_t file_offset;
    uint64_t cursor;
    uint64_t grant_offset;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t attr_mask;
    uint64_t atime_ns;
    uint64_t mtime_ns;
    uint64_t ctime_ns;
    micros_grant_t grant;
    uint32_t length;
    uint32_t count;
};

struct ramfs_node {
    bool live;
    uint8_t reserved0[3];
    uint32_t generation;
    uint32_t mode;
    uint32_t link_count;
    uint32_t reference_count;
    uint16_t name_length;
    uint16_t first_child;
    uint16_t next_sibling;
    uint16_t prev_sibling;
    uint64_t parent;
    uint64_t size;
    uint64_t atime_ns;
    uint64_t mtime_ns;
    uint64_t ctime_ns;
    uint32_t uid;
    uint32_t gid;
    uint8_t name[RAMFS_NAME_MAX];
    uint16_t blocks[RAMFS_BLOCK_CAPACITY];
};

struct micros_ramfs_state {
    uint64_t initialization_magic;
    micros_endpoint_t vfs_endpoint;
    enum ramfs_phase phase;
    uint16_t node_count;
    uint16_t allocated_block_count;
    uint16_t node_search;
    uint16_t block_search;
    struct ramfs_node nodes[RAMFS_NODE_CAPACITY];
    uint16_t block_owner[RAMFS_BLOCK_CAPACITY];
    uint16_t block_logical[RAMFS_BLOCK_CAPACITY];
    uint8_t data[RAMFS_BLOCK_CAPACITY][RAMFS_BLOCK_SIZE];
    uint8_t scratch[RAMFS_TRANSFER_MAX];
};

typedef enum ramfs_copy_result
(*ramfs_copy_fn)(
    void *context,
    enum ramfs_copy_direction direction,
    micros_endpoint_t vfs_endpoint,
    micros_grant_t grant,
    uint64_t grant_offset,
    uint8_t *local,
    size_t length
);

struct micros_ramfs_io {
    ramfs_copy_fn copy;
    void *context;
};

struct ramfs_reply_action {
    bool active;
    uint64_t reply_token;
    struct micros_ipc_message message;
};

uint64_t ramfs_handle(uint16_t slot, uint32_t generation);

enum ramfs_protocol_status ramfs_decode_request(
    const struct micros_ipc_message *message,
    struct micros_ramfs_request *request
);

enum ramfs_core_error ramfs_build_result(
    uint32_t request_type,
    enum ramfs_result result,
    uint64_t node,
    uint64_t file_size,
    uint64_t position,
    uint32_t count,
    uint32_t mode,
    struct micros_ipc_message *message
);

enum ramfs_core_error ramfs_state_initialize(
    struct micros_ramfs_state *state,
    micros_endpoint_t vfs_endpoint,
    const uint8_t *seed_image,
    size_t seed_image_size
);

enum ramfs_core_error ramfs_state_validate(
    const struct micros_ramfs_state *state
);

enum ramfs_core_error ramfs_handle_call(
    struct micros_ramfs_state *state,
    const struct micros_ipc_message *message,
    const struct micros_ramfs_io *io,
    struct ramfs_reply_action *action
);

#endif

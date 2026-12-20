#include "servers/vfs/vfs_mfs.h"

#include "lib/runtime/memory.h"
#include "micros/ext2.h"
#include "micros/mfs.h"

static void mfs_zero(void *dst, size_t len)
{
    (void)micros_runtime_memset(dst, 0, len);
}

static void mfs_copy(void *dst, const void *src, size_t len)
{
    if (dst != src) {
        (void)micros_runtime_memcpy(dst, src, len);
    }
}

static void set_reply_result(
    struct vfs_ramfs_response *reply,
    enum ramfs_result result
)
{
    mfs_zero(reply, sizeof(*reply));
    reply->result = result;
}

struct mfs_reply {
    enum mfs_result result;
    uint32_t count;
    uint32_t generation;
    uint32_t mode;
    uint64_t size;
    uint64_t owner;
};

static void store32(uint8_t *data, uint32_t value)
{
    for (size_t i = 0; i < 4; ++i) {
        data[i] = (uint8_t)(value >> (8 * i));
    }
}

static uint32_t load32(const uint8_t *data)
{
    return (uint32_t)data[0] | (uint32_t)data[1] << 8
        | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

static void store64(uint8_t *data, uint64_t value)
{
    store32(data, (uint32_t)value);
    store32(data + 4, (uint32_t)(value >> 32));
}

static uint64_t load64(const uint8_t *data)
{
    return (uint64_t)load32(data) | (uint64_t)load32(data + 4) << 32;
}

static bool zero_bytes(const uint8_t *bytes, size_t count)
{
    while (count >= 8U) {
        if ((bytes[0] | bytes[1] | bytes[2] | bytes[3]
             | bytes[4] | bytes[5] | bytes[6] | bytes[7]) != 0U) {
            return false;
        }
        bytes += 8U;
        count -= 8U;
    }
    while (count != 0U) {
        if (*bytes++ != 0U) {
            return false;
        }
        --count;
    }
    return true;
}

static size_t max_name_len(const struct vfs_mfs *mount)
{
    return mount->ext2_root ? MFS_EXT2_NAME_MAX : MICROS_MFS_NAME_MAX;
}

static bool node_is_valid(const struct vfs_mfs *mount, uint64_t node)
{
    uint32_t max_slot = (mount != NULL && mount->ext2_root)
        ? mount->inode_count
        : (MFS_INODE_CAPACITY - 1U);

    return (uint32_t)node < max_slot && (node >> 32) != 0 && (node & VFS_TMPFS_NODE_TAG) == 0;
}

static struct ipc_message make_request(uint32_t type, uint64_t node)
{
    struct ipc_message message;

    mfs_zero(&message, sizeof(message));
    message.type = type;
    store32(message.payload, MFS_PROTOCOL_VERSION);
    if (node != 0) {
        store32(message.payload + 8, (uint32_t)node + 1);
        store32(message.payload + 12, (uint32_t)(node >> 32));
    }
    return message;
}

static bool mfs_exchange(const struct vfs_mfs *mount, struct ipc_message *message,
                         struct mfs_reply *reply)
{
    uint32_t type = message->type;

    if (mount->exchange(mount->endpoint, message) != SYSCALL_ABI_OK
        || message->source != mount->endpoint || message->reply_token != 0
        || message->type != MFS_MESSAGE_RESULT
        || load32(message->payload) != MFS_PROTOCOL_VERSION
        || load32(message->payload + 4) != type) {
        return false;
    }
    reply->result = (enum mfs_result)(int32_t)load32(message->payload + 8);
    reply->count = load32(message->payload + 12);
    reply->generation = load32(message->payload + 16);
    reply->mode = load32(message->payload + 20);
    reply->size = load64(message->payload + 24);
    reply->owner = load64(message->payload + 32);
    return reply->result >= MFS_RESULT_CALLER && reply->result <= MFS_RESULT_OK
        && (reply->result == MFS_RESULT_OK || zero_bytes(message->payload + 12, 36));
}

static bool map_result(enum mfs_result result, struct vfs_ramfs_response *reply)
{
    mfs_zero(reply, sizeof(*reply));
    switch (result) {
    case MFS_RESULT_OK: return true;
    case MFS_RESULT_NOT_FOUND: reply->result = RAMFS_RESULT_NOT_FOUND; break;
    case MFS_RESULT_EXISTS: reply->result = RAMFS_RESULT_EXISTS; break;
    case MFS_RESULT_NOT_DIRECTORY: reply->result = RAMFS_RESULT_NOT_DIRECTORY; break;
    case MFS_RESULT_IS_DIRECTORY: reply->result = RAMFS_RESULT_IS_DIRECTORY; break;
    case MFS_RESULT_NOT_EMPTY: reply->result = RAMFS_RESULT_NOT_EMPTY; break;
    case MFS_RESULT_NO_SPACE: reply->result = RAMFS_RESULT_NO_SPACE; break;
    case MFS_RESULT_RANGE:
    case MFS_RESULT_INVALID_OP:
        reply->result = RAMFS_RESULT_RANGE;
        break;
    case MFS_RESULT_MALFORMED: reply->result = RAMFS_RESULT_MALFORMED; break;
    case MFS_RESULT_IO:
    case MFS_RESULT_CORRUPT:
    case MFS_RESULT_STATE:
        reply->result = RAMFS_RESULT_STATE;
        reply->failure = VFS_RESULT_IO;
        break;
    case MFS_RESULT_BUSY:
        reply->result = RAMFS_RESULT_STATE;
        reply->failure = VFS_RESULT_BUSY;
        break;
    default: return false;
    }
    return true;
}

static bool decode_node(
    const struct vfs_mfs *mount, const struct mfs_reply *wire, struct vfs_ramfs_response *reply
)
{
    uint32_t type = wire->mode & MICROS_MFS_MODE_TYPE_MASK;
    uint32_t max_ino = mount->ext2_root ? mount->inode_count : (MFS_INODE_CAPACITY - 1U);
    uint32_t blk_sz = mount->ext2_root ? mount->block_size : MFS_BLOCK_SIZE;
    uint64_t dir_max = mount->ext2_root
        ? (UINT64_C(256) * MFS_BLOCK_SIZE)
        : (MFS_DIRECTORY_BLOCKS_MAX * MFS_BLOCK_SIZE);

    if (wire->count == 0 || wire->count > max_ino || wire->generation == 0
        || (wire->generation & UINT32_C(0x80000000)) != 0U
        || (wire->mode & ~(MICROS_MFS_MODE_TYPE_MASK | MFS_MODE_PERMISSIONS)) != 0
        || wire->size > MICROS_MFS_FILE_SIZE_MAX) {
        return false;
    }
    if (type != MFS_MODE_REGULAR && type != MFS_MODE_DIRECTORY
        && type != MICROS_MFS_MODE_SYMLINK && type != MICROS_MFS_MODE_FIFO
        && type != MFS_MODE_SOCKET) {
        return false;
    }
    if ((type == MICROS_MFS_MODE_FIFO || type == MFS_MODE_SOCKET) && wire->size != 0) {
        return false;
    }
    if (type == MICROS_MFS_MODE_SYMLINK && (wire->size == 0 || wire->size > MICROS_MFS_SYMLINK_MAX)) {
        return false;
    }
    if (type == MFS_MODE_DIRECTORY
        && (wire->size == 0 || wire->size % blk_sz != 0 || wire->size > dir_max)) {
        return false;
    }
    /* Keep the generation in the upper half and encode the one-based inode below it. */
    reply->node = (uint64_t)wire->generation << 32 | (wire->count - 1);
    reply->mode = type | (wire->mode & RAMFS_MODE_PERMISSIONS);
    reply->file_size = type == MFS_MODE_DIRECTORY ? 0 : wire->size;
    reply->position = wire->owner;
    return true;
}

static bool put_node(const struct vfs_mfs *mount, uint64_t node, uint32_t count)
{
    struct ipc_message message = make_request(MFS_MESSAGE_PUTNODE, node);
    struct mfs_reply reply;

    return node_is_valid(mount, node) && count == 1
        && mfs_exchange(mount, &message, &reply)
        && (reply.result == MFS_RESULT_OK || reply.result == MFS_RESULT_IO)
        && zero_bytes(message.payload + 12, 36);
}

static bool lookup_component(const struct vfs_mfs *mount, uint64_t directory,
                             const uint8_t *component, size_t length,
                             struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_LOOKUP, directory);
    struct mfs_reply wire;
    grant_t grant = GRANT_NONE;
    enum vfs_backend_grant_result grant_result = mount->io->backend_grant_create(
        mount->io->context, mount->endpoint, (uint8_t *)component, length,
        GRANT_PERMISSION_READ, &grant
    );
    bool ok;

    if (grant_result == VFS_BACKEND_GRANT_CAPACITY) {
        set_reply_result(reply, RAMFS_RESULT_NO_SPACE);
        return true;
    }
    if (grant_result != VFS_BACKEND_GRANT_OK || grant == GRANT_NONE) {
        return false;
    }
    store32(message.payload + 16, grant);
    store32(message.payload + 20, (uint32_t)length);
    ok = mfs_exchange(mount, &message, &wire);
    if (mount->io->backend_grant_revoke(mount->io->context, grant) != VFS_BACKEND_OK || !ok
        || !map_result(wire.result, reply)) {
        return false;
    }
    return wire.result != MFS_RESULT_OK
        || (zero_bytes(message.payload + 40, 8) && decode_node(mount, &wire, reply));
}

static bool mfs_start_within_root(const struct vfs_mfs *mount,
                                  uint64_t root_node,
                                  uint64_t start_node,
                                  struct vfs_ramfs_response *reply,
                                  bool *within_out)
{
    static const uint8_t dotdot[2] = {'.', '.'};
    const uint32_t mount_root_encoded = mount->ext2_root
        ? (uint32_t)(EXT2_ROOT_INO - 1U)
        : (uint32_t)(MFS_ROOT_INODE - 1U);
    uint64_t cur = start_node;
    bool held = false;

    *within_out = false;
    if ((uint32_t)root_node == mount_root_encoded || start_node == root_node) {
        *within_out = true;
        return true;
    }
    for (size_t depth = 0; depth < MFS_INODE_CAPACITY; ++depth) {
        struct vfs_ramfs_response par;

        mfs_zero(&par, sizeof(par));
        if (!lookup_component(mount, cur, dotdot, 2, &par)) {
            if (held) {
                (void)put_node(mount, cur, 1);
            }
            return false;
        }
        if (par.result != RAMFS_RESULT_OK) {
            if (held && !put_node(mount, cur, 1)) {
                return false;
            }
            mfs_copy(reply, &par, sizeof(*reply));
            *within_out = false;
            return true;
        }
        uint64_t next = par.node;

        if (held && !put_node(mount, cur, 1)) {
            (void)put_node(mount, next, 1);
            return false;
        }
        if (next == root_node) {
            if (!put_node(mount, next, 1)) {
                return false;
            }
            *within_out = true;
            return true;
        }
        if (next == cur || (uint32_t)next == mount_root_encoded) {
            if (!put_node(mount, next, 1)) {
                return false;
            }
            set_reply_result(reply, RAMFS_RESULT_RANGE);
            *within_out = false;
            return true;
        }
        cur = next;
        held = true;
    }
    if (held && !put_node(mount, cur, 1)) {
        return false;
    }
    set_reply_result(reply, RAMFS_RESULT_RANGE);
    *within_out = false;
    return true;
}

static bool mfs_lookup_path(const struct vfs_mfs *mount,
                            const struct vfs_ramfs_request *request,
                            struct vfs_ramfs_response *reply)
{
    uint8_t dot = '.';
    const uint8_t *path = request->path;
    uint64_t current = request->start;
    bool held = false;
    bool within_root = false;
    size_t position = 0;
    size_t end;

    if (path == NULL || request->length < 2 || request->length > VFS_PATH_MAX
        || path[request->length - 1] != 0 || !node_is_valid(mount, request->root)
        || !node_is_valid(mount, current)
        || (path[0] == '/' && current != request->root)) {
        return false;
    }
    mfs_zero(reply, sizeof(*reply));
    if (!mfs_start_within_root(mount, request->root, current, reply, &within_root)) {
        return false;
    }
    if (!within_root) {
        return true;
    }
    end = request->length - 1;
    while (position < end) {
        while (position < end && path[position] == '/') {
            ++position;
        }
        if (position == end) {
            break;
        }
        size_t start = position;
        while (position < end && path[position] != '/') {
            ++position;
        }
        size_t length = position - start;
        bool at_root = current == request->root;

        if (length > max_name_len(mount)) {
            set_reply_result(reply, RAMFS_RESULT_RANGE);
            break;
        }
        if (at_root && length == 2 && path[start] == '.' && path[start + 1] == '.') {
            continue;
        }
        bool ok = lookup_component(mount, current, path + start, length, reply);
        if (held && !put_node(mount, current, 1)) {
            return false;
        }
        held = false;
        if (!ok || reply->result != RAMFS_RESULT_OK) {
            return ok;
        }
        current = reply->node;
        held = true;
        bool symlink = (reply->mode & MICROS_MFS_MODE_TYPE_MASK) == MICROS_MFS_MODE_SYMLINK;

        if (symlink && request->lookup_final_symlink && position == end) {
            return true;
        }
        if (symlink) {
            set_reply_result(reply, RAMFS_RESULT_SYMLINK);
            break;
        }
        if (position != end && (reply->mode & MICROS_MFS_MODE_TYPE_MASK) != MFS_MODE_DIRECTORY) {
            set_reply_result(reply, RAMFS_RESULT_NOT_DIRECTORY);
            break;
        }
    }
    if (reply->result != RAMFS_RESULT_OK) {
        return !held || put_node(mount, current, 1);
    }
    return held || lookup_component(mount, current, &dot, 1, reply);
}

static bool create_node(const struct vfs_mfs *mount,
                        const struct vfs_ramfs_request *request,
                        struct vfs_ramfs_response *reply)
{
    bool directory = request->operation == VFS_RAMFS_MKDIR;
    bool fifo = request->operation == VFS_RAMFS_MKFIFO;
    bool sock = request->operation == VFS_RAMFS_MKSOCK;
    uint32_t mfs_type = directory ? MFS_MESSAGE_MKDIR
        : (fifo ? MFS_MESSAGE_MKFIFO
            : (sock ? MFS_MESSAGE_MKSOCK : MFS_MESSAGE_CREATE));
    struct ipc_message message = make_request(mfs_type, request->node);
    struct mfs_reply wire;

    if (!node_is_valid(mount, request->node) || request->length < 2
        || request->length > VFS_NAME_MAX + 1 || request->grant_offset != 0
        || request->grant == GRANT_NONE) {
        return false;
    }
    if (request->length > max_name_len(mount) + 1U) {
        set_reply_result(reply, RAMFS_RESULT_RANGE);
        return true;
    }
    store32(message.payload + 4, request->mode & RAMFS_MODE_PERMISSIONS);
    store32(message.payload + 16, request->grant);
    store32(message.payload + 20, request->length - 1);
    store32(message.payload + 24, request->uid);
    store32(message.payload + 28, request->gid);
    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    if (wire.result != MFS_RESULT_OK) {
        return true;
    }
    if (!decode_node(mount, &wire, reply) || !zero_bytes(message.payload + 40, 8)
        || reply->mode != request->mode || reply->file_size != 0) {
        return false;
    }
    if (directory || fifo || sock) {
        bool released = put_node(mount, reply->node, 1);

        mfs_zero(reply, sizeof(*reply));
        return released;
    }
    return true;
}

static bool unlink_or_rmdir(const struct vfs_mfs *mount,
                            const struct vfs_ramfs_request *request,
                            struct vfs_ramfs_response *reply)
{
    bool is_rmdir = request->operation == VFS_RAMFS_RMDIR;
    struct ipc_message message = make_request(
        is_rmdir ? MFS_MESSAGE_RMDIR : MFS_MESSAGE_UNLINK, request->node
    );
    struct mfs_reply wire;

    if (!node_is_valid(mount, request->node) || request->length < 2
        || request->length > VFS_NAME_MAX + 1 || request->grant_offset != 0
        || request->grant == GRANT_NONE) {
        return false;
    }
    if (request->length > max_name_len(mount) + 1U) {
        set_reply_result(reply, RAMFS_RESULT_RANGE);
        return true;
    }
    store32(message.payload + 16, request->grant);
    store32(message.payload + 20, request->length - 1);
    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    return wire.result != MFS_RESULT_OK || zero_bytes(message.payload + 12, 36);
}

static bool link_node(const struct vfs_mfs *mount,
                      const struct vfs_ramfs_request *request,
                      struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_LINK, request->node);
    struct mfs_reply wire;

    if (!node_is_valid(mount, request->node) || !node_is_valid(mount, request->start)
        || request->length < 2
        || request->length > VFS_NAME_MAX + 1 || request->grant_offset != 0
        || request->grant == GRANT_NONE) {
        return false;
    }
    if (request->length > max_name_len(mount) + 1U) {
        set_reply_result(reply, RAMFS_RESULT_RANGE);
        return true;
    }
    store32(message.payload + 16, (uint32_t)request->start + 1);
    store32(message.payload + 20, (uint32_t)(request->start >> 32));
    store32(message.payload + 24, request->grant);
    store32(message.payload + 28, request->length - 1);
    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    return wire.result != MFS_RESULT_OK || zero_bytes(message.payload + 12, 36);
}

static bool rename_node(const struct vfs_mfs *mount,
                        const struct vfs_ramfs_request *request,
                        struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_RENAME, request->start);
    struct mfs_reply wire;
    grant_t old_grant = GRANT_NONE;
    grant_t new_grant = GRANT_NONE;
    enum vfs_backend_grant_result gr1;
    enum vfs_backend_grant_result gr2;
    bool ok;

    if (!node_is_valid(mount, request->start) || !node_is_valid(mount, request->root)
        || request->path == NULL || request->length < 2
        || request->length > VFS_NAME_MAX + 1 || request->count < 2
        || request->count > VFS_NAME_MAX + 1) {
        return false;
    }
    if (request->length > max_name_len(mount) + 1U || request->count > max_name_len(mount) + 1U) {
        set_reply_result(reply, RAMFS_RESULT_RANGE);
        return true;
    }
    gr1 = mount->io->backend_grant_create(
        mount->io->context, mount->endpoint, (uint8_t *)request->path, request->length - 1,
        GRANT_PERMISSION_READ, &old_grant
    );
    if (gr1 == VFS_BACKEND_GRANT_CAPACITY) {
        set_reply_result(reply, RAMFS_RESULT_NO_SPACE);
        return true;
    }
    if (gr1 != VFS_BACKEND_GRANT_OK || old_grant == GRANT_NONE) {
        return false;
    }
    gr2 = mount->io->backend_grant_create(
        mount->io->context, mount->endpoint, (uint8_t *)(request->path + request->length),
        request->count - 1, GRANT_PERMISSION_READ, &new_grant
    );
    if (gr2 == VFS_BACKEND_GRANT_CAPACITY) {
        if (mount->io->backend_grant_revoke(mount->io->context, old_grant) != VFS_BACKEND_OK) {
            return false;
        }
        set_reply_result(reply, RAMFS_RESULT_NO_SPACE);
        return true;
    }
    if (gr2 != VFS_BACKEND_GRANT_OK || new_grant == GRANT_NONE) {
        (void)mount->io->backend_grant_revoke(mount->io->context, old_grant);
        return false;
    }
    store32(message.payload + 16, old_grant);
    store32(message.payload + 20, request->length - 1);
    store32(message.payload + 24, (uint32_t)request->root + 1);
    store32(message.payload + 28, (uint32_t)(request->root >> 32));
    store32(message.payload + 32, new_grant);
    store32(message.payload + 36, request->count - 1);
    ok = mfs_exchange(mount, &message, &wire);
    if (mount->io->backend_grant_revoke(mount->io->context, new_grant) != VFS_BACKEND_OK
        || mount->io->backend_grant_revoke(mount->io->context, old_grant) != VFS_BACKEND_OK
        || !ok || !map_result(wire.result, reply)) {
        return false;
    }
    return wire.result != MFS_RESULT_OK || zero_bytes(message.payload + 12, 36);
}

static bool truncate_node(const struct vfs_mfs *mount,
                          const struct vfs_ramfs_request *request,
                          struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_TRUNCATE, request->node);
    struct mfs_reply wire;

    if (!node_is_valid(mount, request->node) || request->file_offset > MICROS_MFS_FILE_SIZE_MAX) {
        return false;
    }
    store64(message.payload + 16, request->file_offset);
    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    if (wire.result != MFS_RESULT_OK) {
        return true;
    }
    if (!zero_bytes(message.payload + 12, 36)) {
        return false;
    }
    reply->file_size = request->file_offset;
    return true;
}

static bool fsync_node(const struct vfs_mfs *mount,
                       const struct vfs_ramfs_request *request,
                       struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_FSYNC, request->node);
    struct mfs_reply wire;

    if (request->node != 0 && !node_is_valid(mount, request->node)) {
        return false;
    }
    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    return wire.result != MFS_RESULT_OK
        || (zero_bytes(message.payload + 12, 12) && zero_bytes(message.payload + 32, 16));
}

static bool unmount_volume(const struct vfs_mfs *mount,
                           struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_UNMOUNT, 0);
    struct mfs_reply wire;

    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    return wire.result != MFS_RESULT_OK
        || (zero_bytes(message.payload + 12, 12) && zero_bytes(message.payload + 32, 16));
}

static bool transfer(const struct vfs_mfs *mount,
                     const struct vfs_ramfs_request *request,
                     struct vfs_ramfs_response *reply)
{
    bool write = request->operation == VFS_RAMFS_WRITE;
    struct ipc_message message = make_request(write ? MFS_MESSAGE_WRITE
                                                            : MFS_MESSAGE_READ, request->node);
    struct mfs_reply wire;

    if (!node_is_valid(mount, request->node) || request->grant_offset != 0 || request->count == 0
        || request->grant == GRANT_NONE || request->count > MFS_TRANSFER_MAX
        || request->file_offset > MICROS_MFS_FILE_SIZE_MAX || request->file_size > MICROS_MFS_FILE_SIZE_MAX) {
        return false;
    }
    store64(message.payload + 16, request->file_offset);
    store32(message.payload + 24, request->count);
    store32(message.payload + 28, request->grant);
    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    if (wire.result != MFS_RESULT_OK) {
        if (!write && wire.result == MFS_RESULT_NO_SPACE) {
            reply->failure = VFS_RESULT_NO_SPACE;
        }
        return true;
    }
    if (!zero_bytes(message.payload + 16, 32) || wire.count > request->count
        || wire.count > MICROS_MFS_FILE_SIZE_MAX - request->file_offset
        || (write && wire.count != request->count)) {
        return false;
    }
    reply->count = wire.count;
    reply->position = request->file_offset + wire.count;
    reply->file_size = request->file_size < reply->position ? reply->position : request->file_size;
    return true;
}

bool vfs_mfs_build_async_io(
    const struct vfs_mfs *mount,
    const struct vfs_ramfs_request *request,
    uint32_t async_id,
    struct ipc_message *message_out
)
{
    bool write;
    struct ipc_message message;

    if (
        request == NULL
        || message_out == NULL
        || async_id == 0U
        || (request->operation != VFS_RAMFS_READ && request->operation != VFS_RAMFS_WRITE)
        || !node_is_valid(mount, request->node)
        || request->grant_offset != 0
        || request->count == 0
        || request->grant == GRANT_NONE
        || request->count > MFS_TRANSFER_MAX
        || request->file_offset > MICROS_MFS_FILE_SIZE_MAX
    ) {
        return false;
    }
    write = request->operation == VFS_RAMFS_WRITE;
    message = make_request(write ? MFS_MESSAGE_WRITE : MFS_MESSAGE_READ, request->node);
    store64(message.payload + 16, request->file_offset);
    store32(message.payload + 24, request->count);
    store32(message.payload + 28, request->grant);
    store32(message.payload + 40, async_id);
    mfs_copy(message_out, &message, sizeof(message));
    return true;
}

bool vfs_mfs_decode_async_result(
    endpoint_t mfs_endpoint,
    const struct ipc_message *message,
    uint32_t *async_id_out,
    uint32_t *request_type_out,
    struct vfs_ramfs_response *response_out
)
{
    uint32_t req_type;
    uint32_t async_id;
    enum mfs_result wire_result;
    uint32_t wire_count;

    if (
        message == NULL
        || async_id_out == NULL
        || request_type_out == NULL
        || response_out == NULL
        || message->source != mfs_endpoint
        || message->reply_token != 0U
        || message->type != MFS_MESSAGE_ASYNC_RESULT
        || load32(message->payload) != MFS_PROTOCOL_VERSION
    ) {
        return false;
    }
    req_type = load32(message->payload + 4);
    if (req_type != MFS_MESSAGE_READ && req_type != MFS_MESSAGE_WRITE) {
        return false;
    }
    async_id = load32(message->payload + 40);
    if (async_id == 0U || load32(message->payload + 44) != 0U) {
        return false;
    }
    wire_result = (enum mfs_result)(int32_t)load32(message->payload + 8);
    wire_count = load32(message->payload + 12);
    if (wire_result < MFS_RESULT_CALLER || wire_result > MFS_RESULT_OK) {
        return false;
    }
    if (wire_result != MFS_RESULT_OK && !zero_bytes(message->payload + 12, 28)) {
        return false;
    }
    if (!map_result(wire_result, response_out)) {
        return false;
    }
    if (wire_result != MFS_RESULT_OK) {
        if (req_type == MFS_MESSAGE_READ && wire_result == MFS_RESULT_NO_SPACE) {
            response_out->failure = VFS_RESULT_NO_SPACE;
        }
    } else {
        if (!zero_bytes(message->payload + 16, 24) || wire_count > MFS_TRANSFER_MAX) {
            return false;
        }
        response_out->count = wire_count;
    }
    *async_id_out = async_id;
    *request_type_out = req_type;
    return true;
}

static bool getdents(const struct vfs_mfs *mount,
                     const struct vfs_ramfs_request *request,
                     struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_GETDENTS, request->node);
    struct mfs_reply wire;
    uint32_t limit = request->count;
    uint32_t cursor_end = mount->ext2_root ? MFS_EXT2_CURSOR_END : MFS_DIRECTORY_SLOTS_MAX;
    uint32_t rec_size;

    if (mount->ext2_root) {
        if (request->attr_mask != MFS_GETDENTS_FLAG_EXT256) {
            return false;
        }
        rec_size = MFS_DIRENT_EXT256_SIZE;
    } else {
        bool ext = (request->attr_mask & MFS_GETDENTS_FLAG_EXT) != 0;

        if ((request->attr_mask & ~MFS_GETDENTS_FLAG_EXT) != 0) {
            return false;
        }
        rec_size = ext ? MFS_DIRENT_EXT_SIZE : MFS_DIRENT_SIZE;
    }
    if (!node_is_valid(mount, request->node) || request->grant_offset != 0
        || request->grant == GRANT_NONE
        || request->cursor >= cursor_end || limit > MFS_TRANSFER_MAX
        || limit < rec_size || limit % rec_size != 0) {
        return false;
    }
    store32(message.payload + 4, request->attr_mask);
    store32(message.payload + 16, (uint32_t)request->cursor);
    store32(message.payload + 20, request->grant);
    store32(message.payload + 24, limit);
    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    if (wire.result != MFS_RESULT_OK) {
        if (wire.result == MFS_RESULT_NOT_FOUND) {
            mfs_zero(reply, sizeof(*reply));
            reply->result = RAMFS_RESULT_OK;
            reply->position = cursor_end;
            return true;
        }
        if (wire.result == MFS_RESULT_NO_SPACE) {
            reply->failure = VFS_RESULT_NO_SPACE;
        }
        return true;
    }
    if (!zero_bytes(message.payload + 24, 24) || wire.mode > 1 || wire.count > limit
        || wire.count % rec_size != 0
        || wire.generation > cursor_end || wire.generation <= request->cursor
        || wire.count / rec_size > wire.generation - request->cursor
        || (!wire.mode && (wire.generation == cursor_end || wire.count != limit))) {
        return false;
    }
    reply->count = wire.count;
    reply->position = wire.mode ? cursor_end : wire.generation;
    return true;
}

static bool mount_volume(struct vfs_mfs *mount, struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_MOUNT, 0);
    struct mfs_reply wire;
    struct micros_mfs_stat root;
    grant_t grant = GRANT_NONE;
    uint64_t node;
    bool is_ext2;
    uint32_t expected_root_ino;
    uint32_t expected_blk_sz;
    uint64_t dir_max;
    bool ok;

    mfs_zero(&root, sizeof(root));

    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    if (wire.result != MFS_RESULT_OK) {
        return true;
    }
    if ((wire.mode & ~(MFS_MOUNT_FLAG_RECOVERED | MFS_MOUNT_FLAG_EXT2)) != 0
        || wire.generation == 0 || (wire.generation & UINT32_C(0x80000000)) != 0U
        || load64(message.payload + 40) == 0) {
        return false;
    }
    is_ext2 = (wire.mode & MFS_MOUNT_FLAG_EXT2) != 0U;
    if (is_ext2) {
        uint32_t inode_count = (uint32_t)wire.size;
        uint32_t block_size = (uint32_t)(wire.size >> 32);

        if (wire.count != EXT2_ROOT_INO || inode_count < EXT2_ROOT_INO
            || (block_size != 1024U && block_size != 2048U && block_size != 4096U)
            || load64(message.payload + 32) != 0) {
            return false;
        }
        mount->ext2_root = true;
        mount->inode_count = inode_count;
        mount->block_size = block_size;
        expected_root_ino = EXT2_ROOT_INO;
        expected_blk_sz = block_size;
        dir_max = UINT64_C(256) * MFS_BLOCK_SIZE;
        node = ((uint64_t)wire.generation << 32) | (uint64_t)(EXT2_ROOT_INO - 1U);
    } else {
        if (wire.count != MFS_ROOT_INODE
            || (wire.mode == 0 && !zero_bytes(message.payload + 24, 16))) {
            return false;
        }
        mount->ext2_root = false;
        mount->inode_count = 0U;
        mount->block_size = MFS_BLOCK_SIZE;
        expected_root_ino = MFS_ROOT_INODE;
        expected_blk_sz = MFS_BLOCK_SIZE;
        dir_max = MFS_DIRECTORY_BLOCKS_MAX * MFS_BLOCK_SIZE;
        node = (uint64_t)wire.generation << 32;
    }
    if (mount->io->backend_grant_create(mount->io->context, mount->endpoint, (uint8_t *)&root,
            sizeof(root), GRANT_PERMISSION_WRITE, &grant) != VFS_BACKEND_GRANT_OK
        || grant == GRANT_NONE) {
        return false;
    }
    {
        struct ipc_message stat_msg = make_request(MFS_MESSAGE_STAT, node);

        mfs_copy(&message, &stat_msg, sizeof(message));
    }
    store32(message.payload + 16, grant);
    store32(message.payload + 20, sizeof(root));
    ok = mfs_exchange(mount, &message, &wire);
    if (mount->io->backend_grant_revoke(mount->io->context, grant) != VFS_BACKEND_OK
        || !ok || wire.result != MFS_RESULT_OK || !zero_bytes(message.payload + 12, 36)
        || root.ino != expected_root_ino || root.generation != (uint32_t)(node >> 32)
        || (root.mode & MICROS_MFS_MODE_TYPE_MASK) != MFS_MODE_DIRECTORY
        || (root.mode & ~(MICROS_MFS_MODE_TYPE_MASK | MFS_MODE_PERMISSIONS)) != 0
        || root.nlink < 2 || root.size == 0 || root.size % expected_blk_sz != 0
        || root.size > dir_max
        || root.reserved[0] != 0 || root.reserved[1] != 0) {
        return false;
    }
    reply->node = node;
    reply->mode = root.mode & (MICROS_MFS_MODE_TYPE_MASK | RAMFS_MODE_PERMISSIONS);
    reply->position = (uint64_t)root.uid | ((uint64_t)root.gid << 32);
    if (is_ext2) {
        reply->count = 1U;
        reply->file_size = mount->inode_count;
    }
    return true;
}

static bool setattr_node(const struct vfs_mfs *mount,
                         const struct vfs_ramfs_request *request,
                         struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_SETATTR, request->node);
    struct mfs_reply wire;

    if (!node_is_valid(mount, request->node)
        || (request->attr_mask & ~RAMFS_SETATTR_ALL_MASK) != 0
        || ((request->attr_mask & RAMFS_SETATTR_ATIME) == 0 && request->atime_ns != 0)
        || ((request->attr_mask & RAMFS_SETATTR_MTIME) == 0 && request->mtime_ns != 0)
        || ((request->attr_mask & RAMFS_SETATTR_CTIME) == 0 && request->ctime_ns != 0)
        || ((request->attr_mask & RAMFS_SETATTR_CTIME) != 0
            && (request->attr_mask
                & (RAMFS_SETATTR_MODE | RAMFS_SETATTR_UID | RAMFS_SETATTR_GID)) != 0)) {
        return false;
    }
    store32(message.payload + 4, request->attr_mask);
    if ((request->attr_mask & RAMFS_SETATTR_CTIME) != 0) {
        store64(message.payload + 16, request->ctime_ns);
    } else {
        store32(message.payload + 16, request->mode);
        store32(message.payload + 20, request->uid);
    }
    store32(message.payload + 24, request->gid);
    store64(message.payload + 32, request->atime_ns);
    store64(message.payload + 40, request->mtime_ns);
    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    if (wire.result != MFS_RESULT_OK) {
        return true;
    }
    if (!zero_bytes(message.payload + 12, 36)) {
        return false;
    }
    *reply = (struct vfs_ramfs_response){
        .result = RAMFS_RESULT_OK,
        .node = request->node,
    };
    return true;
}

static bool stat_meta_node(const struct vfs_mfs *mount,
                           const struct vfs_ramfs_request *request,
                           struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_STAT, request->node);
    struct mfs_reply wire;
    struct micros_mfs_stat info;
    grant_t grant = GRANT_NONE;
    enum vfs_backend_grant_result grant_result;
    uint32_t type;
    bool ok;

    mfs_zero(&info, sizeof(info));

    if (!node_is_valid(mount, request->node)) {
        return false;
    }
    grant_result = mount->io->backend_grant_create(
        mount->io->context, mount->endpoint, (uint8_t *)&info, sizeof(info),
        GRANT_PERMISSION_WRITE, &grant
    );
    if (grant_result == VFS_BACKEND_GRANT_CAPACITY) {
        set_reply_result(reply, RAMFS_RESULT_NO_SPACE);
        return true;
    }
    if (grant_result != VFS_BACKEND_GRANT_OK || grant == GRANT_NONE) {
        return false;
    }
    store32(message.payload + 16, grant);
    store32(message.payload + 20, sizeof(info));
    ok = mfs_exchange(mount, &message, &wire);
    if (mount->io->backend_grant_revoke(mount->io->context, grant) != VFS_BACKEND_OK
        || !ok || !map_result(wire.result, reply)) {
        return false;
    }
    if (wire.result != MFS_RESULT_OK) {
        return true;
    }
    type = info.mode & MICROS_MFS_MODE_TYPE_MASK;
    if (!zero_bytes(message.payload + 12, 36)
        || info.ino != (uint32_t)request->node + 1U
        || info.generation != (uint32_t)(request->node >> 32)
        || (type != MFS_MODE_REGULAR && type != MFS_MODE_DIRECTORY
            && type != MICROS_MFS_MODE_SYMLINK && type != MICROS_MFS_MODE_FIFO
            && type != MFS_MODE_SOCKET)
        || (info.mode & ~(MICROS_MFS_MODE_TYPE_MASK | MFS_MODE_PERMISSIONS)) != 0
        || info.reserved[0] != 0 || info.reserved[1] != 0) {
        return false;
    }
    reply->result = RAMFS_RESULT_OK;
    reply->node = info.atime;
    reply->file_size = info.mtime;
    reply->position = info.ctime;
    reply->count = info.nlink;
    reply->mode = type | (info.mode & RAMFS_MODE_PERMISSIONS);
    return true;
}

static bool symlink_node(const struct vfs_mfs *mount,
                         const struct vfs_ramfs_request *request,
                         struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_SYMLINK, request->node);
    struct mfs_reply wire;
    grant_t name_grant = GRANT_NONE;
    grant_t target_grant = GRANT_NONE;
    enum vfs_backend_grant_result gr1;
    enum vfs_backend_grant_result gr2;
    bool ok;

    if (!node_is_valid(mount, request->node) || request->path == NULL || request->length < 2
        || request->length > VFS_NAME_MAX + 1 || request->count == 0
        || request->count > MICROS_MFS_SYMLINK_MAX) {
        return false;
    }
    if (request->length > max_name_len(mount) + 1U) {
        set_reply_result(reply, RAMFS_RESULT_RANGE);
        return true;
    }
    gr1 = mount->io->backend_grant_create(
        mount->io->context, mount->endpoint, (uint8_t *)request->path, request->length - 1,
        GRANT_PERMISSION_READ, &name_grant
    );
    if (gr1 == VFS_BACKEND_GRANT_CAPACITY) {
        set_reply_result(reply, RAMFS_RESULT_NO_SPACE);
        return true;
    }
    if (gr1 != VFS_BACKEND_GRANT_OK || name_grant == GRANT_NONE) {
        return false;
    }
    gr2 = mount->io->backend_grant_create(
        mount->io->context, mount->endpoint, (uint8_t *)(request->path + request->length),
        request->count, GRANT_PERMISSION_READ, &target_grant
    );
    if (gr2 == VFS_BACKEND_GRANT_CAPACITY) {
        if (mount->io->backend_grant_revoke(mount->io->context, name_grant) != VFS_BACKEND_OK) {
            return false;
        }
        set_reply_result(reply, RAMFS_RESULT_NO_SPACE);
        return true;
    }
    if (gr2 != VFS_BACKEND_GRANT_OK || target_grant == GRANT_NONE) {
        (void)mount->io->backend_grant_revoke(mount->io->context, name_grant);
        return false;
    }
    store32(message.payload + 16, name_grant);
    store32(message.payload + 20, request->length - 1);
    store32(message.payload + 24, target_grant);
    store32(message.payload + 28, request->count);
    store32(message.payload + 32, request->uid);
    store32(message.payload + 36, request->gid);
    ok = mfs_exchange(mount, &message, &wire);
    if (mount->io->backend_grant_revoke(mount->io->context, target_grant) != VFS_BACKEND_OK
        || mount->io->backend_grant_revoke(mount->io->context, name_grant) != VFS_BACKEND_OK
        || !ok || !map_result(wire.result, reply)) {
        return false;
    }
    if (wire.result != MFS_RESULT_OK) {
        return true;
    }
    if (!decode_node(mount, &wire, reply)
        || reply->mode != (MICROS_MFS_MODE_SYMLINK | UINT32_C(0777))
        || reply->file_size != request->count
        || !zero_bytes(message.payload + 40, 8)) {
        return false;
    }
    ok = put_node(mount, reply->node, 1);
    mfs_zero(reply, sizeof(*reply));
    return ok;
}

static bool readlink_node(const struct vfs_mfs *mount,
                          const struct vfs_ramfs_request *request,
                          struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_READLINK, request->node);
    struct mfs_reply wire;

    if (!node_is_valid(mount, request->node) || request->grant == GRANT_NONE
        || request->grant_offset != 0
        || request->count == 0 || request->count > MFS_TRANSFER_MAX) {
        return false;
    }
    store32(message.payload + 16, request->grant);
    store32(message.payload + 20, request->count);
    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    if (wire.result != MFS_RESULT_OK) {
        if (wire.result == MFS_RESULT_INVALID_OP) {
            reply->result = RAMFS_RESULT_MALFORMED;
        }
        return true;
    }
    if (!zero_bytes(message.payload + 16, 32) || wire.count == 0
        || wire.count > request->count || wire.count > MICROS_MFS_SYMLINK_MAX) {
        return false;
    }
    reply->count = wire.count;
    return true;
}

static bool statvfs_volume(const struct vfs_mfs *mount,
                           struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_STATVFS, 0);
    struct mfs_reply wire;
    uint32_t bsize;
    uint32_t namemax;
    uint32_t total_blocks;
    uint32_t free_blocks;
    uint32_t total_files;
    uint32_t free_files;

    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    if (wire.result != MFS_RESULT_OK) {
        return true;
    }
    bsize = wire.count;
    namemax = wire.generation;
    total_blocks = (uint32_t)wire.size;
    free_blocks = (uint32_t)(wire.size >> 32);
    total_files = (uint32_t)wire.owner;
    free_files = (uint32_t)(wire.owner >> 32);
    if (bsize != (mount->ext2_root ? mount->block_size : MFS_BLOCK_SIZE)
        || namemax != max_name_len(mount)
        || (wire.mode & 0xffffU) == 0 || free_blocks > total_blocks
        || free_files > total_files || load64(message.payload + 40) != 0) {
        return false;
    }
    reply->node = (uint64_t)bsize | ((uint64_t)total_blocks << 32);
    reply->file_size = (uint64_t)free_blocks | ((uint64_t)free_blocks << 32);
    reply->position = (uint64_t)total_files | ((uint64_t)free_files << 32);
    reply->count = namemax;
    reply->mode = wire.mode;
    return true;
}

static bool swap_map_node(const struct vfs_mfs *mount,
                          const struct vfs_ramfs_request *request,
                          struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_SWAP_MAP, request->node);
    struct mfs_reply wire;
    uint32_t start_slot = (uint32_t)request->file_offset;
    uint32_t total_slots = (uint32_t)request->cursor;

    if (!node_is_valid(mount, request->node) || request->grant == GRANT_NONE
        || request->grant_offset != 0 || request->count == 0
        || request->count > MFS_SWAP_MAP_MAX_CHUNK
        || request->file_offset > UINT32_MAX || request->cursor > UINT32_MAX
        || total_slots > VM_SWAP_MAX_SLOTS
        || request->length != request->count * 4U) {
        return false;
    }
    store32(message.payload + 16, request->count);
    store32(message.payload + 20, request->grant);
    store32(message.payload + 24, request->length);
    store32(message.payload + 28, start_slot);
    store32(message.payload + 32, total_slots);
    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    if (wire.result != MFS_RESULT_OK) {
        if (wire.result == MFS_RESULT_INVALID_OP) {
            reply->result = RAMFS_RESULT_MALFORMED;
        }
        return true;
    }
    if (wire.count != request->count) {
        return false;
    }
    reply->count = wire.count;
    return true;
}

static bool swap_unpin_node(const struct vfs_mfs *mount,
                            const struct vfs_ramfs_request *request,
                            struct vfs_ramfs_response *reply)
{
    struct ipc_message message = make_request(MFS_MESSAGE_SWAP_UNPIN, request->node);
    struct mfs_reply wire;

    if (!node_is_valid(mount, request->node)) {
        return false;
    }
    if (!mfs_exchange(mount, &message, &wire) || !map_result(wire.result, reply)) {
        return false;
    }
    return true;
}

enum vfs_backend_status vfs_mfs_call(
    struct vfs_mfs *mount,
    const struct vfs_ramfs_request *request,
    struct vfs_ramfs_response *response
)
{
    bool ok;

    if (mount == NULL || mount->exchange == NULL || mount->io == NULL || request == NULL
        || response == NULL || mount->io->backend_grant_create == NULL
        || mount->io->backend_grant_revoke == NULL) {
        return VFS_BACKEND_INVARIANT;
    }
    switch (request->operation) {
    case VFS_RAMFS_MOUNT: ok = mount_volume(mount, response); break;
    case VFS_RAMFS_LOOKUP: ok = mfs_lookup_path(mount, request, response); break;
    case VFS_RAMFS_CREATE:
    case VFS_RAMFS_MKDIR:
    case VFS_RAMFS_MKFIFO:
    case VFS_RAMFS_MKSOCK: ok = create_node(mount, request, response); break;
    case VFS_RAMFS_UNLINK:
    case VFS_RAMFS_RMDIR: ok = unlink_or_rmdir(mount, request, response); break;
    case VFS_RAMFS_RENAME: ok = rename_node(mount, request, response); break;
    case VFS_RAMFS_LINK: ok = link_node(mount, request, response); break;
    case VFS_RAMFS_TRUNCATE: ok = truncate_node(mount, request, response); break;
    case VFS_RAMFS_FSYNC: ok = fsync_node(mount, request, response); break;
    case VFS_RAMFS_SETATTR: ok = setattr_node(mount, request, response); break;
    case VFS_RAMFS_SYMLINK: ok = symlink_node(mount, request, response); break;
    case VFS_RAMFS_READLINK: ok = readlink_node(mount, request, response); break;
    case VFS_RAMFS_READ:
    case VFS_RAMFS_WRITE: ok = transfer(mount, request, response); break;
    case VFS_RAMFS_GETDENTS: ok = getdents(mount, request, response); break;
    case VFS_RAMFS_PUTNODE:
        ok = put_node(mount, request->node, request->count);
        mfs_zero(response, sizeof(*response));
        break;
    case VFS_RAMFS_UNMOUNT:
        ok = unmount_volume(mount, response);
        break;
    case VFS_RAMFS_STATVFS:
        ok = statvfs_volume(mount, response);
        break;
    case VFS_RAMFS_STAT_META:
        ok = stat_meta_node(mount, request, response);
        break;
    case VFS_RAMFS_SWAP_MAP:
        ok = swap_map_node(mount, request, response);
        break;
    case VFS_RAMFS_SWAP_UNPIN:
        ok = swap_unpin_node(mount, request, response);
        break;
    default:
        return VFS_BACKEND_INVARIANT;
    }
    return ok ? VFS_BACKEND_OK : VFS_BACKEND_INVARIANT;
}

#include "servers/mfs/mfs_core.h"

#include "lib/runtime/memory.h"
#include "servers/mfs/mfs_internal.h"

bool mfs_bytes_are_zero(const void *storage, size_t length)
{
    const uint8_t *bytes = storage;

    for (size_t i = 0; i < length; ++i) {
        if (bytes[i] != 0) {
            return false;
        }
    }
    return true;
}

uint32_t mfs_read_u32_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

uint64_t mfs_read_u64_le(const uint8_t *bytes)
{
    return (uint64_t)mfs_read_u32_le(bytes) | (uint64_t)mfs_read_u32_le(bytes + 4) << 32;
}

void mfs_write_u32_le(uint8_t *bytes, uint32_t value)
{
    for (size_t i = 0; i < 4; ++i) {
        bytes[i] = (uint8_t)(value >> (8 * i));
    }
}

void mfs_write_u64_le(uint8_t *bytes, uint64_t value)
{
    mfs_write_u32_le(bytes, (uint32_t)value);
    mfs_write_u32_le(bytes + 4, (uint32_t)(value >> 32));
}

static enum mfs_result dispatch(struct mfs_request *request)
{
    switch (request->message->type) {
    case MFS_MESSAGE_MKFS: return mfs_mkfs(request);
    case MFS_MESSAGE_MOUNT: return mfs_mount(request);
    default: break;
    }
    if (!request->state->mounted) {
        return MFS_RESULT_STATE;
    }
    if (request->state->is_ext2) {
        return ext2_root_dispatch(request);
    }
    switch (request->message->type) {
    case MFS_MESSAGE_UNMOUNT: return mfs_unmount(request);
    case MFS_MESSAGE_LOOKUP: return mfs_lookup(request);
    case MFS_MESSAGE_CREATE:
    case MFS_MESSAGE_MKDIR:
    case MFS_MESSAGE_SYMLINK:
    case MFS_MESSAGE_MKFIFO:
    case MFS_MESSAGE_MKSOCK: return mfs_create(request);
    case MFS_MESSAGE_READLINK: return mfs_readlink(request);
    case MFS_MESSAGE_LINK: return mfs_link(request);
    case MFS_MESSAGE_UNLINK:
    case MFS_MESSAGE_RMDIR: return mfs_unlink(request);
    case MFS_MESSAGE_RENAME: return mfs_rename(request);
    case MFS_MESSAGE_READ: return mfs_read(request);
    case MFS_MESSAGE_WRITE: return mfs_write(request);
    case MFS_MESSAGE_TRUNCATE: return mfs_truncate(request);
    case MFS_MESSAGE_STAT: return mfs_stat(request);
    case MFS_MESSAGE_STATVFS: return mfs_statvfs(request);
    case MFS_MESSAGE_SETATTR: return mfs_setattr(request);
    case MFS_MESSAGE_GETDENTS: return mfs_getdents(request);
    case MFS_MESSAGE_LOCK: return mfs_lock(request);
    case MFS_MESSAGE_FSYNC: return mfs_fsync(request);
    case MFS_MESSAGE_PUTNODE: return mfs_putnode(request);
    case MFS_MESSAGE_SWAP_MAP: return mfs_swap_map(request);
    case MFS_MESSAGE_SWAP_UNPIN: return mfs_swap_unpin(request);
    case MFS_MESSAGE_REOPEN: return mfs_reopen(request);
    case MFS_MESSAGE_REPIN_SWAP: return mfs_repin_swap(request);
    default: return MFS_RESULT_BAD_TYPE;
    }
}

void mfs_handle_request(
    struct mfs_state *state,
    const struct mfs_backend *backend,
    const struct ipc_message *request,
    struct ipc_message *response
)
{
    struct mfs_request call;
    enum mfs_result result;
    uint32_t type;

    micros_runtime_memset(&call, 0, sizeof(call));
    call.state = state;
    call.backend = backend;
    call.message = request;

    if (response == NULL || request == NULL) {
        return;
    }
    type = request->type;
    if (state == NULL || !state->initialized || backend == NULL || backend->read_block == NULL
        || backend->write_block == NULL || backend->flush == NULL
        || backend->copy_from_caller == NULL || backend->copy_to_caller == NULL) {
        result = MFS_RESULT_STATE;
    } else if (request->source != state->client) {
        result = MFS_RESULT_CALLER;
    } else if (mfs_read_u32_le(request->payload) != MFS_PROTOCOL_VERSION) {
        result = MFS_RESULT_BAD_VERSION;
    } else if (
        (type < MFS_MESSAGE_MKFS || type >= MFS_MESSAGE_RESULT)
        && type != MFS_MESSAGE_MKFIFO
        && type != MFS_MESSAGE_MKSOCK
        && type != MFS_MESSAGE_STATVFS
        && type != MFS_MESSAGE_SWAP_MAP
        && type != MFS_MESSAGE_SWAP_UNPIN
        && type != MFS_MESSAGE_REOPEN
        && type != MFS_MESSAGE_REPIN_SWAP
    ) {
        result = MFS_RESULT_BAD_TYPE;
    } else if (state->failed) {
        result = MFS_RESULT_IO;
    } else {
        bool was_ext2 = state->is_ext2;

        result = dispatch(&call);
        if (!was_ext2 && !state->is_ext2) {
            if (result == MFS_RESULT_OK) {
                result = mfs_commit(&call);
            }
            state->edit_count = 0;
        }
    }
    micros_runtime_memset(response, 0, sizeof(*response));
    response->type = MFS_MESSAGE_RESULT;
    mfs_write_u32_le(response->payload, MFS_PROTOCOL_VERSION);
    mfs_write_u32_le(&response->payload[4], type);
    mfs_write_u32_le(&response->payload[8], (uint32_t)(int32_t)result);
    if (result == MFS_RESULT_OK) {
        for (size_t i = 0; i < 3; ++i) {
            mfs_write_u32_le(&response->payload[12 + 4 * i], call.reply.aux[i]);
            mfs_write_u64_le(&response->payload[24 + 8 * i], call.reply.value[i]);
        }
    }
}

bool mfs_state_initialize(
    struct mfs_state *state, uint32_t device_blocks, endpoint_t client
)
{
    const uint32_t slot_mask = (UINT32_C(1) << ENDPOINT_SLOT_BITS) - 1;

    if (state == NULL || device_blocks < MFS_MIN_TOTAL_BLOCKS
        || device_blocks > MFS_EXT2_MAX_TOTAL_BLOCKS
        || (client & slot_mask) >= PROCESS_CAPACITY
        || (client >> ENDPOINT_SLOT_BITS) == 0) {
        return false;
    }
    micros_runtime_memset(state, 0, sizeof(*state));
    mfs_invalidate_cache(state);
    state->initialized = true;
    state->device_blocks = device_blocks;
    state->client = client;
    return true;
}

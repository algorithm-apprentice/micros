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

static enum micros_mfs_result dispatch(struct mfs_request *request)
{
    switch (request->message->type) {
    case MICROS_MFS_MESSAGE_MKFS: return mfs_mkfs(request);
    case MICROS_MFS_MESSAGE_MOUNT: return mfs_mount(request);
    default: break;
    }
    if (!request->state->mounted) {
        return MICROS_MFS_RESULT_STATE;
    }
    switch (request->message->type) {
    case MICROS_MFS_MESSAGE_UNMOUNT: return mfs_unmount(request);
    case MICROS_MFS_MESSAGE_LOOKUP: return mfs_lookup(request);
    case MICROS_MFS_MESSAGE_CREATE:
    case MICROS_MFS_MESSAGE_MKDIR:
    case MICROS_MFS_MESSAGE_SYMLINK:
    case MICROS_MFS_MESSAGE_MKFIFO:
    case MICROS_MFS_MESSAGE_MKSOCK: return mfs_create(request);
    case MICROS_MFS_MESSAGE_READLINK: return mfs_readlink(request);
    case MICROS_MFS_MESSAGE_LINK: return mfs_link(request);
    case MICROS_MFS_MESSAGE_UNLINK:
    case MICROS_MFS_MESSAGE_RMDIR: return mfs_unlink(request);
    case MICROS_MFS_MESSAGE_RENAME: return mfs_rename(request);
    case MICROS_MFS_MESSAGE_READ: return mfs_read(request);
    case MICROS_MFS_MESSAGE_WRITE: return mfs_write(request);
    case MICROS_MFS_MESSAGE_TRUNCATE: return mfs_truncate(request);
    case MICROS_MFS_MESSAGE_STAT: return mfs_stat(request);
    case MICROS_MFS_MESSAGE_STATVFS: return mfs_statvfs(request);
    case MICROS_MFS_MESSAGE_SETATTR: return mfs_setattr(request);
    case MICROS_MFS_MESSAGE_GETDENTS: return mfs_getdents(request);
    case MICROS_MFS_MESSAGE_LOCK: return mfs_lock(request);
    case MICROS_MFS_MESSAGE_FSYNC: return mfs_fsync(request);
    case MICROS_MFS_MESSAGE_PUTNODE: return mfs_putnode(request);
    case MICROS_MFS_MESSAGE_SWAP_MAP: return mfs_swap_map(request);
    case MICROS_MFS_MESSAGE_SWAP_UNPIN: return mfs_swap_unpin(request);
    case MICROS_MFS_MESSAGE_REOPEN: return mfs_reopen(request);
    case MICROS_MFS_MESSAGE_REPIN_SWAP: return mfs_repin_swap(request);
    default: return MICROS_MFS_RESULT_BAD_TYPE;
    }
}

void micros_mfs_handle_request(
    struct micros_mfs_state *state,
    const struct micros_mfs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *response
)
{
    struct mfs_request call;
    enum micros_mfs_result result;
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
        result = MICROS_MFS_RESULT_STATE;
    } else if (request->source != state->client) {
        result = MICROS_MFS_RESULT_CALLER;
    } else if (mfs_read_u32_le(request->payload) != MICROS_MFS_PROTOCOL_VERSION) {
        result = MICROS_MFS_RESULT_BAD_VERSION;
    } else if (
        (type < MICROS_MFS_MESSAGE_MKFS || type >= MICROS_MFS_MESSAGE_RESULT)
        && type != MICROS_MFS_MESSAGE_MKFIFO
        && type != MICROS_MFS_MESSAGE_MKSOCK
        && type != MICROS_MFS_MESSAGE_STATVFS
        && type != MICROS_MFS_MESSAGE_SWAP_MAP
        && type != MICROS_MFS_MESSAGE_SWAP_UNPIN
        && type != MICROS_MFS_MESSAGE_REOPEN
        && type != MICROS_MFS_MESSAGE_REPIN_SWAP
    ) {
        result = MICROS_MFS_RESULT_BAD_TYPE;
    } else if (state->failed) {
        result = MICROS_MFS_RESULT_IO;
    } else {
        result = dispatch(&call);
        if (result == MICROS_MFS_RESULT_OK) {
            result = mfs_commit(&call);
        }
        state->edit_count = 0;
    }
    micros_runtime_memset(response, 0, sizeof(*response));
    response->type = MICROS_MFS_MESSAGE_RESULT;
    mfs_write_u32_le(response->payload, MICROS_MFS_PROTOCOL_VERSION);
    mfs_write_u32_le(&response->payload[4], type);
    mfs_write_u32_le(&response->payload[8], (uint32_t)(int32_t)result);
    if (result == MICROS_MFS_RESULT_OK) {
        for (size_t i = 0; i < 3; ++i) {
            mfs_write_u32_le(&response->payload[12 + 4 * i], call.reply.aux[i]);
            mfs_write_u64_le(&response->payload[24 + 8 * i], call.reply.value[i]);
        }
    }
}

bool micros_mfs_state_initialize(
    struct micros_mfs_state *state, uint32_t device_blocks, micros_endpoint_t client
)
{
    const uint32_t slot_mask = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;

    if (state == NULL || device_blocks < MICROS_MFS_MIN_TOTAL_BLOCKS
        || device_blocks > MICROS_MFS_MAX_TOTAL_BLOCKS
        || (client & slot_mask) >= MICROS_PROCESS_CAPACITY
        || (client >> MICROS_ENDPOINT_SLOT_BITS) == 0) {
        return false;
    }
    micros_runtime_memset(state, 0, sizeof(*state));
    state->initialized = true;
    state->device_blocks = device_blocks;
    state->client = client;
    return true;
}

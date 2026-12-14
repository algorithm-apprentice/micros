#include "servers/mfs/mfs_internal.h"

#include "micros/blk.h"
#include "micros/bootstrap_control.h"
#include "micros/ds.h"
#include "micros/runtime.h"
#include "lib/runtime/memory.h"

#ifndef MICROS_MFS_CONFIGURED_SERVICE_ID
#define MICROS_MFS_CONFIGURED_SERVICE_ID 6
#endif
#ifndef MICROS_MFS_CONFIGURED_BLK_SERVICE_ID
#define MICROS_MFS_CONFIGURED_BLK_SERVICE_ID 5
#endif
#ifndef MICROS_MFS_CONFIGURED_CLIENT_SERVICE_ID
#define MICROS_MFS_CONFIGURED_CLIENT_SERVICE_ID 7
#endif
#ifndef MICROS_MFS_CONFIGURED_DS_SERVICE_ID
#define MICROS_MFS_CONFIGURED_DS_SERVICE_ID 0
#endif

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;

static struct micros_mfs_state service_state;
static volatile uint64_t service_data = MICROS_MFS_MAGIC;
static const uint8_t discovery_key[] = "service.mfs";

struct mfs_block_transport {
    micros_endpoint_t endpoint;
    micros_grant_t read_grant;
    micros_grant_t write_grant;
    /* Disjoint spans keep BLK's read and write authority separate. */
    uint8_t read_page[MICROS_MFS_BLOCK_SIZE];
    uint8_t write_page[MICROS_MFS_BLOCK_SIZE];
};

static struct mfs_block_transport block_transport;

static micros_endpoint_t find_service(uint32_t id)
{
    if (id == 0 || id > micros_bootstrap_service_config.service_count
        || micros_bootstrap_service_config.services[id - 1].service_id != id) {
        return MICROS_ENDPOINT_NONE;
    }
    micros_endpoint_t endpoint = micros_bootstrap_service_config.services[id - 1].endpoint;
    const uint32_t slot_mask = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;

    if ((endpoint & slot_mask) >= MICROS_PROCESS_CAPACITY || (endpoint >> MICROS_ENDPOINT_SLOT_BITS) == 0) {
        return MICROS_ENDPOINT_NONE;
    }
    return endpoint;
}

static bool bootstrap_ready(void)
{
    micros_endpoint_t launcher = micros_bootstrap_service_config.launcher_endpoint;
    micros_endpoint_t self = micros_bootstrap_service_config.self_endpoint;
    struct micros_ipc_message message = {.type = MICROS_BOOTSTRAP_MESSAGE_READY};

    mfs_write_u32_le(message.payload, MICROS_BOOTSTRAP_MANIFEST_VERSION);
    mfs_write_u32_le(message.payload + 4, MICROS_MFS_CONFIGURED_SERVICE_ID);
    mfs_write_u32_le(message.payload + 8, MICROS_BOOTSTRAP_MANIFEST_VERSION);
    mfs_write_u32_le(message.payload + 16, self);
    return micros_runtime_call(launcher, &message) == MICROS_SYSCALL_ABI_OK
        && message.source == launcher && message.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK
        && message.reply_token == 0
        && mfs_read_u32_le(message.payload) == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && mfs_read_u32_le(message.payload + 4) == MICROS_MFS_CONFIGURED_SERVICE_ID
        && mfs_read_u32_le(message.payload + 8) == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && mfs_read_u32_le(message.payload + 12) == 0
        && mfs_read_u32_le(message.payload + 16) == self
        && mfs_bytes_are_zero(message.payload + 20, 28);
}

static bool publish_service(micros_endpoint_t ds)
{
    micros_grant_t grant;
    struct micros_ipc_message message = {.type = MICROS_DS_MESSAGE_PUBLISH};
    bool ok;

    if (micros_runtime_grant_create(ds, (uintptr_t)discovery_key, sizeof(discovery_key) - 1,
                                   MICROS_GRANT_PERMISSION_READ, &grant) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    mfs_write_u32_le(message.payload, MICROS_DS_PROTOCOL_VERSION);
    mfs_write_u32_le(message.payload + 4, MICROS_DS_TYPE_ENDPOINT);
    mfs_write_u32_le(message.payload + 8, MICROS_DS_FLAG_PUBLIC | MICROS_DS_FLAG_OVERWRITE);
    mfs_write_u32_le(message.payload + 12, grant);
    mfs_write_u32_le(message.payload + 16, (uint32_t)(sizeof(discovery_key) - 1));
    mfs_write_u32_le(message.payload + 20, MICROS_GRANT_NONE);
    mfs_write_u32_le(message.payload + 28, MICROS_ENDPOINT_NONE);
    mfs_write_u64_le(message.payload + 32, micros_bootstrap_service_config.self_endpoint);
    ok = micros_runtime_call(ds, &message) == MICROS_SYSCALL_ABI_OK
        && message.source == ds && message.type == MICROS_DS_MESSAGE_RESULT && message.reply_token == 0
        && mfs_read_u32_le(message.payload) == MICROS_DS_PROTOCOL_VERSION
        && mfs_read_u32_le(message.payload + 4) == MICROS_DS_MESSAGE_PUBLISH
        && (int32_t)mfs_read_u32_le(message.payload + 8) == MICROS_DS_RESULT_OK;
    return micros_runtime_grant_revoke(grant) == MICROS_SYSCALL_ABI_OK && ok;
}

static bool blk_call(micros_endpoint_t blk, struct micros_ipc_message *message)
{
    uint32_t type = message->type;

    mfs_write_u32_le(message->payload, MICROS_BLK_PROTOCOL_VERSION);
    return micros_runtime_call(blk, message) == MICROS_SYSCALL_ABI_OK
        && message->source == blk && message->type == MICROS_BLK_MESSAGE_RESULT && message->reply_token == 0
        && mfs_read_u32_le(message->payload) == MICROS_BLK_PROTOCOL_VERSION
        && mfs_read_u32_le(message->payload + 4) == type
        && (int32_t)mfs_read_u32_le(message->payload + 8) == MICROS_BLK_RESULT_OK;
}

static bool blk_transfer(micros_endpoint_t blk, uint32_t block, micros_grant_t grant, uint32_t type, bool fua)
{
    uint64_t lba = (uint64_t)block * MICROS_BLK_SECTORS_PER_BLOCK;
    struct micros_ipc_message message = {.type = type};

    if (grant == MICROS_GRANT_NONE) {
        return false;
    }
    mfs_write_u32_le(message.payload + 4, fua ? MICROS_BLK_WRITE_FLAG_FUA : 0);
    mfs_write_u64_le(message.payload + 8, lba);
    mfs_write_u32_le(message.payload + 16, MICROS_BLK_SECTORS_PER_BLOCK);
    mfs_write_u32_le(message.payload + 20, grant);
    return blk_call(blk, &message)
        && mfs_read_u32_le(message.payload + 12) == MICROS_BLK_SECTORS_PER_BLOCK
        && mfs_read_u64_le(message.payload + 16) == lba
        && mfs_read_u64_le(message.payload + 24) == MICROS_MFS_BLOCK_SIZE
        && mfs_bytes_are_zero(message.payload + 32, 16);
}

static uint32_t blk_capacity(micros_endpoint_t blk)
{
    struct micros_ipc_message message = {.type = MICROS_BLK_MESSAGE_INFO};
    uint64_t blocks;

    /* This filesystem needs a real durability barrier for its commit record. */
    if (!blk_call(blk, &message) || mfs_read_u32_le(message.payload + 12) != MICROS_BLK_INFO_FLAG_FLUSH
        || mfs_read_u64_le(message.payload + 24) != MICROS_BLK_SECTOR_SIZE
        || mfs_read_u64_le(message.payload + 32) != MICROS_MFS_BLOCK_SIZE) {
        return 0;
    }
    blocks = mfs_read_u64_le(message.payload + 16) / MICROS_BLK_SECTORS_PER_BLOCK;
    return blocks > MICROS_MFS_MAX_TOTAL_BLOCKS ? MICROS_MFS_MAX_TOTAL_BLOCKS : (uint32_t)blocks;
}

static bool service_read_block(void *context, uint32_t block, uint8_t *output)
{
    const struct mfs_block_transport *transport = context;

    if (!blk_transfer(transport->endpoint, block, transport->read_grant, MICROS_BLK_MESSAGE_READ, false)) {
        return false;
    }
    micros_runtime_memcpy(output, transport->read_page, sizeof(transport->read_page));
    return true;
}

static bool service_write_block(void *context, uint32_t block, const uint8_t *input, bool fua)
{
    struct mfs_block_transport *transport = context;

    micros_runtime_memcpy(transport->write_page, input, sizeof(transport->write_page));
    return blk_transfer(transport->endpoint, block, transport->write_grant, MICROS_BLK_MESSAGE_WRITE, fua);
}

static bool service_flush(void *context)
{
    const struct mfs_block_transport *transport = context;
    struct micros_ipc_message message = {.type = MICROS_BLK_MESSAGE_FLUSH};

    return blk_call(transport->endpoint, &message)
        && mfs_bytes_are_zero(message.payload + 16, 32);
}

static bool service_copy_from(
    void *context, micros_endpoint_t caller, micros_grant_t grant, uint8_t *bytes, size_t size
)
{
    (void)context;
    return micros_runtime_grant_copy_from(caller, grant, 0, (uintptr_t)bytes, size) == MICROS_SYSCALL_ABI_OK;
}

static bool service_copy_to(
    void *context, micros_endpoint_t caller, micros_grant_t grant, const uint8_t *bytes, size_t size
)
{
    (void)context;
    return micros_runtime_grant_copy_to(caller, grant, 0, (uintptr_t)bytes, size) == MICROS_SYSCALL_ABI_OK;
}

static void release_block_grant(micros_grant_t *grant)
{
    if (*grant != MICROS_GRANT_NONE) {
        if (micros_runtime_grant_revoke(*grant) != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        *grant = MICROS_GRANT_NONE;
    }
}

static micros_runtime_result_t reserve_block_grants(struct mfs_block_transport *transport, bool writable)
{
    micros_runtime_result_t status = micros_runtime_grant_create(
        transport->endpoint, (uintptr_t)transport->read_page, sizeof(transport->read_page),
        MICROS_GRANT_PERMISSION_WRITE, &transport->read_grant
    );

    if (status == MICROS_SYSCALL_ABI_OK && writable) {
        status = micros_runtime_grant_create(
            transport->endpoint, (uintptr_t)transport->write_page, sizeof(transport->write_page),
            MICROS_GRANT_PERMISSION_READ, &transport->write_grant
        );
        if (status != MICROS_SYSCALL_ABI_OK) {
            release_block_grant(&transport->read_grant);
        }
    }
    return status;
}

enum block_grants_needed {
    BLOCK_GRANTS_NONE,
    BLOCK_GRANTS_READ,
    BLOCK_GRANTS_READ_WRITE,
};

static enum block_grants_needed request_block_grants(const struct micros_ipc_message *request)
{
    switch (request->type) {
    case MICROS_MFS_MESSAGE_LOOKUP:
    case MICROS_MFS_MESSAGE_GETDENTS:
    case MICROS_MFS_MESSAGE_READ:
    case MICROS_MFS_MESSAGE_READLINK:
    case MICROS_MFS_MESSAGE_STAT:
    case MICROS_MFS_MESSAGE_SWAP_MAP:
        return BLOCK_GRANTS_READ;
    case MICROS_MFS_MESSAGE_LOCK:
    case MICROS_MFS_MESSAGE_SWAP_UNPIN:
        return BLOCK_GRANTS_NONE;
    case MICROS_MFS_MESSAGE_PUTNODE: {
        struct mfs_request call = {.state = &service_state, .message = request};
        uint32_t inode;

        /* Only the last reference to an unlinked inode can require block I/O. */
        if (mfs_get_node(&call, 8, &inode) != MICROS_MFS_RESULT_OK
            || service_state.open_refs[inode] != 1 || mfs_inode(&call, inode)->nlink != 0) {
            return BLOCK_GRANTS_NONE;
        }
        return BLOCK_GRANTS_READ_WRITE;
    }
    default:
        return BLOCK_GRANTS_READ_WRITE;
    }
}

static void serve_request(
    const struct micros_mfs_backend *backend,
    const struct micros_ipc_message *request,
    struct micros_ipc_message *reply
)
{
    struct mfs_block_transport *transport = backend->context;
    micros_runtime_result_t status;
    enum block_grants_needed needed;

    /* The core rejects these requests before dispatch, without block I/O. */
    if (request->source != service_state.client || service_state.failed
        || mfs_read_u32_le(request->payload) != MICROS_MFS_PROTOCOL_VERSION
        || ((request->type < MICROS_MFS_MESSAGE_MKFS || request->type >= MICROS_MFS_MESSAGE_RESULT)
            && request->type != MICROS_MFS_MESSAGE_MKFIFO
            && request->type != MICROS_MFS_MESSAGE_MKSOCK
            && request->type != MICROS_MFS_MESSAGE_STATVFS
            && request->type != MICROS_MFS_MESSAGE_SWAP_MAP
            && request->type != MICROS_MFS_MESSAGE_SWAP_UNPIN)
        || (!service_state.mounted && request->type != MICROS_MFS_MESSAGE_MKFS
            && request->type != MICROS_MFS_MESSAGE_MOUNT)) {
        micros_mfs_handle_request(&service_state, backend, request, reply);
        return;
    }
    needed = request_block_grants(request);
    if (needed == BLOCK_GRANTS_NONE) {
        micros_mfs_handle_request(&service_state, backend, request, reply);
        return;
    }
    /* Reserve the exact directions before dispatch, including any journal writes. */
    status = reserve_block_grants(transport, needed == BLOCK_GRANTS_READ_WRITE);
    if (status == MICROS_SYSCALL_ABI_CAPACITY) {
        *reply = (struct micros_ipc_message){.type = MICROS_MFS_MESSAGE_RESULT};
        mfs_write_u32_le(reply->payload, MICROS_MFS_PROTOCOL_VERSION);
        mfs_write_u32_le(reply->payload + 4, request->type);
        mfs_write_u32_le(reply->payload + 8, (uint32_t)MICROS_MFS_RESULT_NO_SPACE);
        return;
    }
    if (status != MICROS_SYSCALL_ABI_OK) {
        __builtin_trap();
    }
    micros_mfs_handle_request(&service_state, backend, request, reply);
    release_block_grant(&transport->write_grant);
    release_block_grant(&transport->read_grant);
}

void micros_service_main(void)
{
    micros_endpoint_t blk;
    micros_endpoint_t client;
    const struct micros_mfs_backend backend = {
        .context = &block_transport, .copy_from_caller = service_copy_from, .copy_to_caller = service_copy_to,
        .read_block = service_read_block, .write_block = service_write_block, .flush = service_flush,
    };
    struct micros_ipc_message request = {0};
    struct micros_ipc_message reply;

    if (service_data != MICROS_MFS_MAGIC
        || micros_bootstrap_service_config.version != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_count > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        || micros_bootstrap_service_config.service_id != MICROS_MFS_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.manifest_view_address != 0
        || find_service(MICROS_MFS_CONFIGURED_SERVICE_ID) == MICROS_ENDPOINT_NONE
        || find_service(MICROS_MFS_CONFIGURED_SERVICE_ID) != micros_bootstrap_service_config.self_endpoint
        || find_service(1) == MICROS_ENDPOINT_NONE
        || find_service(1) != micros_bootstrap_service_config.launcher_endpoint) {
        __builtin_trap();
    }
    blk = find_service(MICROS_MFS_CONFIGURED_BLK_SERVICE_ID);
    client = find_service(MICROS_MFS_CONFIGURED_CLIENT_SERVICE_ID);
    if (blk == MICROS_ENDPOINT_NONE || client == MICROS_ENDPOINT_NONE
        || blk == client || blk == micros_bootstrap_service_config.self_endpoint
        || client == micros_bootstrap_service_config.self_endpoint
        || !micros_mfs_state_initialize(&service_state, blk_capacity(blk), client)) {
        __builtin_trap();
    }
    block_transport.endpoint = blk;
    block_transport.read_grant = MICROS_GRANT_NONE;
    block_transport.write_grant = MICROS_GRANT_NONE;
    if (MICROS_MFS_CONFIGURED_DS_SERVICE_ID != 0) {
        micros_endpoint_t ds = find_service(MICROS_MFS_CONFIGURED_DS_SERVICE_ID);

        if (ds == MICROS_ENDPOINT_NONE || !publish_service(ds)) {
            __builtin_trap();
        }
    }
    if (!bootstrap_ready()) {
        __builtin_trap();
    }
    for (;;) {
        micros_runtime_result_t status;

        if (request.reply_token != 0) {
            status = micros_runtime_reply_receive(request.reply_token, &reply, MICROS_ENDPOINT_ANY, &request);
        } else {
            status = micros_runtime_receive(MICROS_ENDPOINT_ANY, &request);
        }
        if (status != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        if (request.reply_token != 0) {
            serve_request(&backend, &request, &reply);
        }
    }
}

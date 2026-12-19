#include "servers/mfs/mfs_internal.h"

#include "micros/blk.h"
#include "micros/bootstrap_control.h"
#include "micros/ds.h"
#include "micros/rs.h"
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
#ifndef MICROS_MFS_CONFIGURED_RECOVERY_DS_SERVICE_ID
#define MICROS_MFS_CONFIGURED_RECOVERY_DS_SERVICE_ID 0
#endif
#ifndef MICROS_MFS_CONFIGURED_RECOVERY_RS_SERVICE_ID
#define MICROS_MFS_CONFIGURED_RECOVERY_RS_SERVICE_ID 0
#endif

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;

static struct micros_mfs_state service_state;
static volatile uint64_t service_data = MICROS_MFS_MAGIC;
static const uint8_t discovery_key[] = "service.mfs";

struct mfs_block_transport {
    micros_endpoint_t endpoint;
    micros_endpoint_t ds_endpoint;
    micros_endpoint_t rs_endpoint;
    micros_grant_t read_grant;
    micros_grant_t write_grant;
    bool has_read_grant;
    bool has_write_grant;
    uint8_t ds_key_buf[MICROS_DS_KEY_BUFFER_SIZE];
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
    struct micros_ipc_message message;

    micros_runtime_memset(&message, 0, sizeof(message));
    message.type = MICROS_BOOTSTRAP_MESSAGE_READY;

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
    struct micros_ipc_message message;
    bool ok;

    micros_runtime_memset(&message, 0, sizeof(message));
    message.type = MICROS_DS_MESSAGE_PUBLISH;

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

static bool mfs_endpoint_err_is_stale(micros_runtime_result_t status)
{
    return status == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || status == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING;
}

static bool mfs_ds_retrieve_blk(
    struct mfs_block_transport *transport,
    micros_endpoint_t *ep_out
)
{
    static const char key[] = "service.blk";
    const size_t key_len = sizeof(key) - 1U;
    micros_grant_t grant = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    micros_runtime_memset(&msg, 0, sizeof(msg));
    msg.type = MICROS_DS_MESSAGE_RETRIEVE;

    if (transport == NULL || transport->ds_endpoint == MICROS_ENDPOINT_NONE || ep_out == NULL) {
        return false;
    }
    micros_runtime_memset(transport->ds_key_buf, 0, sizeof(transport->ds_key_buf));
    micros_runtime_memcpy(transport->ds_key_buf, key, key_len);
    if (
        micros_runtime_grant_create(
            transport->ds_endpoint,
            (uintptr_t)transport->ds_key_buf,
            key_len,
            MICROS_GRANT_PERMISSION_READ,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    mfs_write_u32_le(msg.payload, MICROS_DS_PROTOCOL_VERSION);
    mfs_write_u32_le(msg.payload + 4, 0U);
    mfs_write_u32_le(msg.payload + 8, grant);
    mfs_write_u32_le(msg.payload + 12, (uint32_t)key_len);
    mfs_write_u32_le(msg.payload + 16, MICROS_GRANT_NONE);
    mfs_write_u32_le(msg.payload + 20, 0U);
    ok = micros_runtime_call(transport->ds_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == transport->ds_endpoint
        && msg.type == MICROS_DS_MESSAGE_RESULT
        && msg.reply_token == 0U
        && mfs_read_u32_le(msg.payload) == MICROS_DS_PROTOCOL_VERSION
        && mfs_read_u32_le(msg.payload + 4) == MICROS_DS_MESSAGE_RETRIEVE
        && (int32_t)mfs_read_u32_le(msg.payload + 8) == MICROS_DS_RESULT_OK
        && mfs_read_u32_le(msg.payload + 12) == MICROS_DS_TYPE_ENDPOINT;
    (void)micros_runtime_grant_revoke(grant);
    if (!ok) {
        return false;
    }
    {
        uint64_t val = mfs_read_u64_le(msg.payload + 40);

        if (val == 0U || val > UINT32_MAX) {
            return false;
        }
        *ep_out = (micros_endpoint_t)val;
        return true;
    }
}

static bool mfs_rs_query_blk(
    struct mfs_block_transport *transport,
    uint8_t *state_out,
    micros_endpoint_t *ep_out
)
{
    static const char label[] = "blk";
    const size_t label_len = sizeof(label) - 1U;
    micros_grant_t grant = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    micros_runtime_memset(&msg, 0, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_QUERY;

    if (transport == NULL || transport->rs_endpoint == MICROS_ENDPOINT_NONE) {
        return false;
    }
    micros_runtime_memset(transport->ds_key_buf, 0, sizeof(transport->ds_key_buf));
    micros_runtime_memcpy(transport->ds_key_buf, label, label_len);
    if (
        micros_runtime_grant_create(
            transport->rs_endpoint,
            (uintptr_t)transport->ds_key_buf,
            label_len,
            MICROS_GRANT_PERMISSION_READ,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    mfs_write_u32_le(msg.payload, MICROS_RS_PROTOCOL_VERSION);
    mfs_write_u32_le(msg.payload + 4, 0U);
    mfs_write_u32_le(msg.payload + 8, grant);
    mfs_write_u32_le(msg.payload + 12, (uint32_t)label_len);
    ok = micros_runtime_call(transport->rs_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == transport->rs_endpoint
        && msg.type == MICROS_RS_MESSAGE_RESULT
        && msg.reply_token == 0U
        && mfs_read_u32_le(msg.payload) == MICROS_RS_PROTOCOL_VERSION
        && mfs_read_u32_le(msg.payload + 4) == MICROS_RS_MESSAGE_QUERY
        && (int32_t)mfs_read_u32_le(msg.payload + 8) == MICROS_RS_RESULT_OK;
    (void)micros_runtime_grant_revoke(grant);
    if (!ok) {
        return false;
    }
    if (state_out != NULL) {
        *state_out = msg.payload[12];
    }
    if (ep_out != NULL) {
        *ep_out = mfs_read_u32_le(msg.payload + 16);
    }
    return true;
}

static micros_endpoint_t mfs_resolve_blk_endpoint(
    struct mfs_block_transport *transport,
    micros_endpoint_t stale_ep
)
{
    if (transport == NULL || transport->ds_endpoint == MICROS_ENDPOINT_NONE) {
        return MICROS_ENDPOINT_NONE;
    }
    for (unsigned attempt = 0U; attempt < 256U; ++attempt) {
        micros_endpoint_t ep = MICROS_ENDPOINT_NONE;

        if (mfs_ds_retrieve_blk(transport, &ep) && ep != MICROS_ENDPOINT_NONE && ep != stale_ep) {
            return ep;
        }
        if (transport->rs_endpoint != MICROS_ENDPOINT_NONE) {
            uint8_t rs_state = 0U;
            micros_endpoint_t rs_ep = MICROS_ENDPOINT_NONE;

            if (mfs_rs_query_blk(transport, &rs_state, &rs_ep)) {
                if (
                    rs_state == MICROS_RS_STATE_RUNNING
                    && rs_ep != MICROS_ENDPOINT_NONE
                    && rs_ep != stale_ep
                ) {
                    return rs_ep;
                }
                if (rs_state == MICROS_RS_STATE_FAILED || rs_state == MICROS_RS_STATE_STOPPED) {
                    return MICROS_ENDPOINT_NONE;
                }
            }
        }
        for (volatile int spin = 0; spin < 2048; ++spin) {
        }
    }
    return MICROS_ENDPOINT_NONE;
}

static void release_block_grant(micros_grant_t *grant)
{
    if (*grant != MICROS_GRANT_NONE) {
        micros_runtime_result_t status = micros_runtime_grant_revoke(*grant);

        if (status != MICROS_SYSCALL_ABI_OK && status != MICROS_SYSCALL_ABI_STALE_GRANT) {
            __builtin_trap();
        }
        *grant = MICROS_GRANT_NONE;
    }
}

static micros_runtime_result_t reserve_block_grants_once(
    struct mfs_block_transport *transport,
    bool writable
)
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

static bool mfs_reconnect_blk(
    struct mfs_block_transport *transport,
    micros_endpoint_t stale_ep
)
{
    micros_endpoint_t new_ep = mfs_resolve_blk_endpoint(transport, stale_ep);

    if (new_ep == MICROS_ENDPOINT_NONE) {
        return false;
    }
    release_block_grant(&transport->write_grant);
    release_block_grant(&transport->read_grant);
    transport->endpoint = new_ep;
    if (transport->has_read_grant) {
        if (
            reserve_block_grants_once(transport, transport->has_write_grant)
                != MICROS_SYSCALL_ABI_OK
        ) {
            return false;
        }
    }
    return true;
}

static bool blk_call_ex(
    micros_endpoint_t blk,
    struct micros_ipc_message *message,
    bool *stale_out
)
{
    uint32_t type = message->type;
    micros_runtime_result_t status;

    if (stale_out != NULL) {
        *stale_out = false;
    }
    mfs_write_u32_le(message->payload, MICROS_BLK_PROTOCOL_VERSION);
    status = micros_runtime_call(blk, message);
    if (mfs_endpoint_err_is_stale(status)) {
        if (stale_out != NULL) {
            *stale_out = true;
        }
        return false;
    }
    return status == MICROS_SYSCALL_ABI_OK
        && message->source == blk && message->type == MICROS_BLK_MESSAGE_RESULT && message->reply_token == 0
        && mfs_read_u32_le(message->payload) == MICROS_BLK_PROTOCOL_VERSION
        && mfs_read_u32_le(message->payload + 4) == type
        && (int32_t)mfs_read_u32_le(message->payload + 8) == MICROS_BLK_RESULT_OK;
}

static bool blk_transfer_once(
    micros_endpoint_t blk,
    uint32_t block,
    micros_grant_t grant,
    uint32_t type,
    bool fua,
    bool *stale_out
)
{
    uint64_t lba = (uint64_t)block * MICROS_BLK_SECTORS_PER_BLOCK;
    struct micros_ipc_message message;

    micros_runtime_memset(&message, 0, sizeof(message));
    message.type = type;

    if (stale_out != NULL) {
        *stale_out = false;
    }
    if (grant == MICROS_GRANT_NONE) {
        return false;
    }
    mfs_write_u32_le(message.payload + 4, fua ? MICROS_BLK_WRITE_FLAG_FUA : 0);
    mfs_write_u64_le(message.payload + 8, lba);
    mfs_write_u32_le(message.payload + 16, MICROS_BLK_SECTORS_PER_BLOCK);
    mfs_write_u32_le(message.payload + 20, grant);
    return blk_call_ex(blk, &message, stale_out)
        && mfs_read_u32_le(message.payload + 12) == MICROS_BLK_SECTORS_PER_BLOCK
        && mfs_read_u64_le(message.payload + 16) == lba
        && mfs_read_u64_le(message.payload + 24) == MICROS_MFS_BLOCK_SIZE
        && mfs_bytes_are_zero(message.payload + 32, 16);
}

static uint32_t blk_capacity(struct mfs_block_transport *transport)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        struct micros_ipc_message message;
        bool stale = false;
        uint64_t blocks;

        micros_runtime_memset(&message, 0, sizeof(message));
        message.type = MICROS_BLK_MESSAGE_INFO;

        /* This filesystem needs a real durability barrier for its commit record. */
        if (!blk_call_ex(transport->endpoint, &message, &stale)) {
            if (attempt == 0 && stale && mfs_reconnect_blk(transport, transport->endpoint)) {
                continue;
            }
            return 0;
        }
        if (mfs_read_u32_le(message.payload + 12) != MICROS_BLK_INFO_FLAG_FLUSH
            || mfs_read_u64_le(message.payload + 24) != MICROS_BLK_SECTOR_SIZE
            || mfs_read_u64_le(message.payload + 32) != MICROS_MFS_BLOCK_SIZE) {
            return 0;
        }
        blocks = mfs_read_u64_le(message.payload + 16) / MICROS_BLK_SECTORS_PER_BLOCK;
        return blocks > MICROS_MFS_MAX_TOTAL_BLOCKS ? MICROS_MFS_MAX_TOTAL_BLOCKS : (uint32_t)blocks;
    }
    return 0;
}

static bool service_read_block(void *context, uint32_t block, uint8_t *output)
{
    struct mfs_block_transport *transport = context;

    for (int attempt = 0; attempt < 2; ++attempt) {
        bool stale = false;

        if (blk_transfer_once(
                transport->endpoint, block, transport->read_grant,
                MICROS_BLK_MESSAGE_READ, false, &stale
            )) {
            micros_runtime_memcpy(output, transport->read_page, sizeof(transport->read_page));
            return true;
        }
        if (attempt == 0 && stale && mfs_reconnect_blk(transport, transport->endpoint)) {
            continue;
        }
        return false;
    }
    return false;
}

static bool service_write_block(void *context, uint32_t block, const uint8_t *input, bool fua)
{
    struct mfs_block_transport *transport = context;

    micros_runtime_memcpy(transport->write_page, input, sizeof(transport->write_page));
    for (int attempt = 0; attempt < 2; ++attempt) {
        bool stale = false;

        if (blk_transfer_once(
                transport->endpoint, block, transport->write_grant,
                MICROS_BLK_MESSAGE_WRITE, fua, &stale
            )) {
            return true;
        }
        if (attempt == 0 && stale && mfs_reconnect_blk(transport, transport->endpoint)) {
            continue;
        }
        return false;
    }
    return false;
}

static bool service_flush(void *context)
{
    struct mfs_block_transport *transport = context;

    for (int attempt = 0; attempt < 2; ++attempt) {
        struct micros_ipc_message message;
        bool stale = false;

        micros_runtime_memset(&message, 0, sizeof(message));
        message.type = MICROS_BLK_MESSAGE_FLUSH;

        if (blk_call_ex(transport->endpoint, &message, &stale)
            && mfs_bytes_are_zero(message.payload + 16, 32)) {
            return true;
        }
        if (attempt == 0 && stale && mfs_reconnect_blk(transport, transport->endpoint)) {
            continue;
        }
        return false;
    }
    return false;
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

static micros_runtime_result_t reserve_block_grants(struct mfs_block_transport *transport, bool writable)
{
    micros_runtime_result_t status;

    transport->has_read_grant = true;
    transport->has_write_grant = writable;
    status = reserve_block_grants_once(transport, writable);
    if (mfs_endpoint_err_is_stale(status) && mfs_reconnect_blk(transport, transport->endpoint)) {
        return MICROS_SYSCALL_ABI_OK;
    }
    if (status != MICROS_SYSCALL_ABI_OK) {
        transport->has_read_grant = false;
        transport->has_write_grant = false;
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
    case MICROS_MFS_MESSAGE_REOPEN:
    case MICROS_MFS_MESSAGE_REPIN_SWAP:
        return BLOCK_GRANTS_NONE;
    case MICROS_MFS_MESSAGE_PUTNODE: {
        struct mfs_request call;
        uint32_t inode;

        micros_runtime_memset(&call, 0, sizeof(call));
        call.state = &service_state;
        call.message = request;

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

    if (
        request->source == service_state.client
        && mfs_read_u32_le(request->payload) == MICROS_MFS_PROTOCOL_VERSION
        && mfs_bytes_are_zero(request->payload + 4, 44)
    ) {
        if (request->type == MICROS_MFS_MESSAGE_INJECT_FAULT) {
            /* Controlled root-only hardware Sv39 store page fault for RS self-healing test. */
#if defined(__riscv)
            uintptr_t fault_va = 0U;
            uint32_t fault_val = UINT32_C(0xdeadc0de);

            __asm__ volatile("sw %0, 0(%1)" :: "r"(fault_val), "r"(fault_va) : "memory");
#endif
            __builtin_trap();
        }
        if (request->type == MICROS_MFS_MESSAGE_INJECT_BLK_FAULT) {
            struct micros_ipc_message blk_msg;
            micros_endpoint_t old_blk = transport->endpoint;
            micros_endpoint_t new_blk = MICROS_ENDPOINT_NONE;
            enum micros_mfs_result res = MICROS_MFS_RESULT_IO;

            micros_runtime_memset(&blk_msg, 0, sizeof(blk_msg));
            blk_msg.type = MICROS_BLK_MESSAGE_INJECT_FAULT;
            mfs_write_u32_le(blk_msg.payload, MICROS_BLK_PROTOCOL_VERSION);
            if (mfs_endpoint_err_is_stale(micros_runtime_call(old_blk, &blk_msg))) {
                new_blk = mfs_resolve_blk_endpoint(transport, old_blk);
                if (new_blk != MICROS_ENDPOINT_NONE) {
                    transport->endpoint = new_blk;
                    res = MICROS_MFS_RESULT_OK;
                }
            }
            micros_runtime_memset(reply, 0, sizeof(*reply));
            reply->type = MICROS_MFS_MESSAGE_RESULT;
            mfs_write_u32_le(reply->payload, MICROS_MFS_PROTOCOL_VERSION);
            mfs_write_u32_le(reply->payload + 4, request->type);
            mfs_write_u32_le(reply->payload + 8, (uint32_t)(int32_t)res);
            return;
        }
    }

    /* The core rejects these requests before dispatch, without block I/O. */
    if (request->source != service_state.client || service_state.failed
        || mfs_read_u32_le(request->payload) != MICROS_MFS_PROTOCOL_VERSION
        || ((request->type < MICROS_MFS_MESSAGE_MKFS || request->type >= MICROS_MFS_MESSAGE_RESULT)
            && request->type != MICROS_MFS_MESSAGE_MKFIFO
            && request->type != MICROS_MFS_MESSAGE_MKSOCK
            && request->type != MICROS_MFS_MESSAGE_STATVFS
            && request->type != MICROS_MFS_MESSAGE_SWAP_MAP
            && request->type != MICROS_MFS_MESSAGE_SWAP_UNPIN
            && request->type != MICROS_MFS_MESSAGE_REOPEN
            && request->type != MICROS_MFS_MESSAGE_REPIN_SWAP)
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
        micros_runtime_memset(reply, 0, sizeof(*reply));
        reply->type = MICROS_MFS_MESSAGE_RESULT;
        mfs_write_u32_le(reply->payload, MICROS_MFS_PROTOCOL_VERSION);
        mfs_write_u32_le(reply->payload + 4, request->type);
        mfs_write_u32_le(reply->payload + 8, (uint32_t)MICROS_MFS_RESULT_NO_SPACE);
        return;
    }
    if (status != MICROS_SYSCALL_ABI_OK) {
        __builtin_trap();
    }
    micros_mfs_handle_request(&service_state, backend, request, reply);
    transport->has_write_grant = false;
    transport->has_read_grant = false;
    release_block_grant(&transport->write_grant);
    release_block_grant(&transport->read_grant);
}

void micros_service_main(void)
{
    micros_endpoint_t blk;
    micros_endpoint_t client;
    uint64_t cfg_flags = micros_bootstrap_service_config.reserved[0];
    bool reincarnated = (cfg_flags & MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U;
    struct micros_mfs_backend backend;
    struct micros_ipc_message request;
    struct micros_ipc_message reply;

    backend.context = &block_transport;
    backend.copy_from_caller = service_copy_from;
    backend.copy_to_caller = service_copy_to;
    backend.read_block = service_read_block;
    backend.write_block = service_write_block;
    backend.flush = service_flush;
    micros_runtime_memset(&request, 0, sizeof(request));

    if (service_data != MICROS_MFS_MAGIC
        || micros_bootstrap_service_config.version != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_count > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        || micros_bootstrap_service_config.service_id != MICROS_MFS_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.manifest_view_address != 0
        || (cfg_flags & ~MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U
        || find_service(MICROS_MFS_CONFIGURED_SERVICE_ID) == MICROS_ENDPOINT_NONE
        || find_service(MICROS_MFS_CONFIGURED_SERVICE_ID) != micros_bootstrap_service_config.self_endpoint
        || find_service(1) == MICROS_ENDPOINT_NONE
        || find_service(1) != micros_bootstrap_service_config.launcher_endpoint) {
        __builtin_trap();
    }
    blk = find_service(MICROS_MFS_CONFIGURED_BLK_SERVICE_ID);
    client = find_service(MICROS_MFS_CONFIGURED_CLIENT_SERVICE_ID);
    block_transport.endpoint = blk;
    block_transport.ds_endpoint = MICROS_MFS_CONFIGURED_RECOVERY_DS_SERVICE_ID != 0
        ? find_service(MICROS_MFS_CONFIGURED_RECOVERY_DS_SERVICE_ID)
        : MICROS_ENDPOINT_NONE;
    block_transport.rs_endpoint = MICROS_MFS_CONFIGURED_RECOVERY_RS_SERVICE_ID != 0
        ? find_service(MICROS_MFS_CONFIGURED_RECOVERY_RS_SERVICE_ID)
        : MICROS_ENDPOINT_NONE;
    block_transport.read_grant = MICROS_GRANT_NONE;
    block_transport.write_grant = MICROS_GRANT_NONE;
    block_transport.has_read_grant = false;
    block_transport.has_write_grant = false;
    if (blk == MICROS_ENDPOINT_NONE || client == MICROS_ENDPOINT_NONE
        || blk == client || blk == micros_bootstrap_service_config.self_endpoint
        || client == micros_bootstrap_service_config.self_endpoint
        || !micros_mfs_state_initialize(&service_state, blk_capacity(&block_transport), client)) {
        __builtin_trap();
    }
    if (MICROS_MFS_CONFIGURED_DS_SERVICE_ID != 0) {
        micros_endpoint_t ds = find_service(MICROS_MFS_CONFIGURED_DS_SERVICE_ID);

        if (ds == MICROS_ENDPOINT_NONE || !publish_service(ds)) {
            __builtin_trap();
        }
    }
    if (!reincarnated && !bootstrap_ready()) {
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

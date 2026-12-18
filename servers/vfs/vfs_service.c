#include "micros/runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/runtime/memory.h"
#include "lib/runtime/raw_syscall.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/ds.h"
#include "micros/perf.h"
#include "micros/rs.h"
#include "micros/sched.h"
#include "micros/vm_dynamic.h"
#include "servers/vfs/vfs_service_core.h"
#ifdef MICROS_VFS_MFS_ROOT
#include "servers/vfs/vfs_file.h"
#include "servers/vfs/vfs_mfs.h"
#endif

#define MICROS_VFS_SERVICE_DATA_MAGIC \
    UINT64_C(0x5646535345525643)
enum {
    MICROS_VFS_SERVICE_DATA_WORDS =
        (4096 - sizeof(struct micros_bootstrap_service_config)) / sizeof(uint64_t),
};

__attribute__((section(".data")))
volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config = {0};

static struct micros_vfs_state vfs_state;
/* Close initialized data before the page-aligned VFS state BSS. */
static volatile uint64_t
    vfs_service_data[MICROS_VFS_SERVICE_DATA_WORDS] = {
        MICROS_VFS_SERVICE_DATA_MAGIC,
    };

struct vfs_service_runtime {
    struct micros_vfs_service_endpoints endpoints;
    micros_endpoint_t sched_endpoint;
    const struct micros_vfs_io *io;
#ifdef MICROS_VFS_MFS_ROOT
    struct micros_vfs_mfs mfs;
    struct micros_vfs_file_pending file;
#endif
};

#ifdef MICROS_VFS_MFS_ROOT
static bool file_exit(void *context, micros_endpoint_t application)
{
    struct vfs_service_runtime *runtime = context;

    return micros_vfs_file_release_process(&vfs_state, &runtime->file, application);
}

static bool file_pending(void *context, micros_endpoint_t application)
{
    struct vfs_service_runtime *runtime = context;

    return runtime->file.application.reply_token != 0
        && runtime->file.application.source == application;
}
#endif

static void runtime_clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

static bool runtime_bytes_are_zero(
    const uint8_t *bytes,
    size_t size
)
{
    size_t index;

    for (index = 0; index < size; ++index) {
        if (bytes[index] != 0) {
            return false;
        }
    }
    return true;
}

static void runtime_write_u32_le(
    uint8_t *bytes,
    uint32_t value
)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static uint32_t runtime_read_u32_le(const uint8_t *bytes)
{
    return (
        (uint32_t)bytes[0]
        | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16
        | (uint32_t)bytes[3] << 24
    );
}

static bool send_ready(
    const struct micros_vfs_service_endpoints *endpoints
)
{
    struct micros_ipc_message message;

    if (endpoints == NULL) {
        return false;
    }
    runtime_clear_bytes(&message, sizeof(message));
    message.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    runtime_write_u32_le(
        &message.payload[0],
        MICROS_BOOTSTRAP_MANIFEST_VERSION
    );
    runtime_write_u32_le(
        &message.payload[4],
        micros_bootstrap_service_config.service_id
    );
    runtime_write_u32_le(
        &message.payload[8],
        MICROS_BOOTSTRAP_MANIFEST_VERSION
    );
    runtime_write_u32_le(
        &message.payload[16],
        endpoints->self
    );
    if (
        micros_runtime_call(
            endpoints->launcher,
            &message
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    return (
        message.source == endpoints->launcher
        && message.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK
        && message.reply_token == 0
        && runtime_read_u32_le(&message.payload[0])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && runtime_read_u32_le(&message.payload[4])
            == MICROS_VFS_SERVICE_ID
        && runtime_read_u32_le(&message.payload[8])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && runtime_read_u32_le(&message.payload[12]) == 0
        && runtime_read_u32_le(&message.payload[16])
            == endpoints->self
        && runtime_bytes_are_zero(
            &message.payload[20],
            sizeof(message.payload) - 20
        )
    );
}

static enum micros_vfs_client_result classify_client_result(
    micros_runtime_result_t result
)
{
    switch (result) {
    case MICROS_SYSCALL_ABI_OK:
        return MICROS_VFS_CLIENT_OK;
    case MICROS_SYSCALL_ABI_ARGUMENT:
    case MICROS_SYSCALL_ABI_DEAD_ENDPOINT:
    case MICROS_SYSCALL_ABI_UNAUTHORIZED:
    case MICROS_SYSCALL_ABI_STATE:
    case MICROS_SYSCALL_ABI_MEMORY_FAULT:
    case MICROS_SYSCALL_ABI_STALE_GRANT:
    case MICROS_SYSCALL_ABI_RANGE:
        return MICROS_VFS_CLIENT_REJECTED;
    case MICROS_SYSCALL_ABI_DEADLOCK:
    case MICROS_SYSCALL_ABI_REPLY_TOKEN:
    case MICROS_SYSCALL_ABI_REPLY_TOKEN_EXHAUSTED:
    case MICROS_SYSCALL_ABI_ENDPOINT_CLOSING:
    case MICROS_SYSCALL_ABI_CAPACITY:
    default:
        return MICROS_VFS_CLIENT_INVARIANT;
    }
}

static enum micros_vfs_client_result client_validate(
    void *context,
    micros_endpoint_t endpoint,
    micros_grant_t grant,
    uint64_t offset,
    size_t length,
    uint32_t permission
)
{
    (void)context;
    if (
        offset > SIZE_MAX
        || (
            permission != MICROS_GRANT_PERMISSION_READ
            && permission != MICROS_GRANT_PERMISSION_WRITE
        )
    ) {
        return MICROS_VFS_CLIENT_INVARIANT;
    }
    return classify_client_result(
        micros_runtime_grant_validate(
            endpoint,
            grant,
            (size_t)offset,
            length,
            permission
        )
    );
}

static enum micros_vfs_client_result client_copy(
    void *context,
    enum micros_vfs_client_direction direction,
    micros_endpoint_t endpoint,
    micros_grant_t grant,
    uint64_t offset,
    uint8_t *local,
    size_t length
)
{
    micros_runtime_result_t result;

    (void)context;
    if (
        offset > SIZE_MAX
        || (length != 0 && local == NULL)
    ) {
        return MICROS_VFS_CLIENT_INVARIANT;
    }
    if (direction == MICROS_VFS_CLIENT_FROM_APPLICATION) {
        result = micros_runtime_grant_copy_from(
            endpoint,
            grant,
            (size_t)offset,
            (uintptr_t)local,
            length
        );
    } else if (
        direction == MICROS_VFS_CLIENT_TO_APPLICATION
    ) {
        result = micros_runtime_grant_copy_to(
            endpoint,
            grant,
            (size_t)offset,
            (uintptr_t)local,
            length
        );
    } else {
        return MICROS_VFS_CLIENT_INVARIANT;
    }
    return classify_client_result(result);
}

static enum micros_vfs_backend_grant_result backend_grant_create(
    void *context,
    micros_endpoint_t endpoint,
    uint8_t *local,
    size_t length,
    uint32_t permission,
    micros_grant_t *grant
)
{
    struct vfs_service_runtime *runtime = context;
    micros_endpoint_t net_ep = vfs_state.net_endpoint != 0U
        ? vfs_state.net_endpoint
        : (runtime != NULL ? runtime->endpoints.net : 0U);
    micros_runtime_result_t result;

    if (runtime != NULL && net_ep != 0U) {
        runtime->endpoints.net = net_ep;
    }
    if (
        runtime == NULL
        || grant == NULL
        || local == NULL
        || length == 0
        || (
            endpoint != runtime->endpoints.ramfs
            && endpoint != runtime->endpoints.tty
            && endpoint != runtime->endpoints.vm
            && (net_ep == 0U || endpoint != net_ep)
        )
        || (
            permission != MICROS_GRANT_PERMISSION_READ
            && permission != MICROS_GRANT_PERMISSION_WRITE
        )
        || (
            endpoint == runtime->endpoints.vm
            && (
                permission != MICROS_GRANT_PERMISSION_READ
                || length
                    > MICROS_APPLICATION_EXECUTABLE_SIZE_MAX
            )
        )
        || (
            endpoint != runtime->endpoints.vm
            && length > MICROS_VFS_TRANSFER_MAX
        )
    ) {
        return MICROS_VFS_BACKEND_GRANT_INVARIANT;
    }
    result = micros_runtime_grant_create(
        endpoint,
        (uintptr_t)local,
        length,
        permission,
        grant
    );
    if (result == MICROS_SYSCALL_ABI_OK) {
        return (
            *grant != MICROS_GRANT_NONE
            ? MICROS_VFS_BACKEND_GRANT_OK
            : MICROS_VFS_BACKEND_GRANT_INVARIANT
        );
    }
    if (result == MICROS_SYSCALL_ABI_CAPACITY) {
        return MICROS_VFS_BACKEND_GRANT_CAPACITY;
    }
    if (
        net_ep != 0U
        && endpoint == net_ep
        && (result == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
            || result == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING)
    ) {
        return MICROS_VFS_BACKEND_GRANT_DEAD_ENDPOINT;
    }
    return MICROS_VFS_BACKEND_GRANT_INVARIANT;
}

static enum micros_vfs_backend_status backend_grant_revoke(
    void *context,
    micros_grant_t grant
)
{
    (void)context;
    return (
        grant != MICROS_GRANT_NONE
        && micros_runtime_grant_revoke(grant)
            == MICROS_SYSCALL_ABI_OK
        ? MICROS_VFS_BACKEND_OK
        : MICROS_VFS_BACKEND_INVARIANT
    );
}

static enum micros_vfs_backend_status ramfs_call(
    void *context,
    const struct micros_vfs_ramfs_request *request,
    struct micros_vfs_ramfs_response *response
)
{
    const struct vfs_service_runtime *runtime = context;
#ifdef MICROS_VFS_MFS_ROOT
    return micros_vfs_mfs_call(runtime == NULL ? NULL : &runtime->mfs, request, response);
#else
    struct micros_ipc_message message;

    if (
        runtime == NULL
        || request == NULL
        || response == NULL
        || micros_vfs_service_build_ramfs_call(
            request,
            &message
        ) != MICROS_VFS_SERVICE_OK
        || micros_runtime_call(
            runtime->endpoints.ramfs,
            &message
        ) != MICROS_SYSCALL_ABI_OK
        || micros_vfs_service_decode_ramfs_result(
            runtime->endpoints.ramfs,
            request,
            &message,
            response
        ) != MICROS_VFS_SERVICE_OK
    ) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    return MICROS_VFS_BACKEND_OK;
#endif
}

static enum micros_vfs_backend_status tty_call(
    void *context,
    const struct micros_vfs_tty_request *request,
    struct micros_vfs_tty_response *response
)
{
    const struct vfs_service_runtime *runtime = context;
    struct micros_ipc_message message;

    if (
        runtime == NULL
        || request == NULL
        || response == NULL
        || micros_vfs_service_build_tty_call(
            request,
            &message
        ) != MICROS_VFS_SERVICE_OK
        || micros_runtime_call(
            runtime->endpoints.tty,
            &message
        ) != MICROS_SYSCALL_ABI_OK
        || micros_vfs_service_decode_tty_result(
            runtime->endpoints.tty,
            request,
            &message,
            response
        ) != MICROS_VFS_SERVICE_OK
    ) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    return MICROS_VFS_BACKEND_OK;
}

static bool notify_pm(void *context, uint64_t events)
{
    const struct vfs_service_runtime *runtime = context;

    if (runtime == NULL || runtime->endpoints.pm == MICROS_ENDPOINT_NONE || events == 0) {
        return false;
    }
    return micros_runtime_notify(runtime->endpoints.pm, events) == MICROS_SYSCALL_ABI_OK;
}

static enum micros_vfs_backend_status reply_application(
    void *context, const struct micros_vfs_result_action *result
)
{
    struct micros_ipc_message message;
    micros_runtime_result_t res;

    (void)context;
    if (micros_vfs_service_build_result(result, &message) != MICROS_VFS_SERVICE_OK) {
        return MICROS_VFS_BACKEND_INVARIANT;
    }
    res = micros_runtime_reply(result->reply_token, &message);
    return (res == MICROS_SYSCALL_ABI_OK || res == MICROS_SYSCALL_ABI_REPLY_TOKEN)
        ? MICROS_VFS_BACKEND_OK : MICROS_VFS_BACKEND_INVARIANT;
}

static bool vfs_call_vm_user(
    const struct vfs_service_runtime *runtime,
    struct micros_ipc_message *message,
    int32_t *result_out
)
{
    uint32_t req_type = message->type;
    uint32_t ver;
    uint32_t cmd;

    if (micros_runtime_call(runtime->endpoints.vm, message) != MICROS_SYSCALL_ABI_OK
        || message->source != runtime->endpoints.vm
        || message->reply_token != 0
        || message->type != MICROS_VM_MESSAGE_USER_RESULT) {
        return false;
    }
    ver = (uint32_t)message->payload[0] | ((uint32_t)message->payload[1] << 8)
        | ((uint32_t)message->payload[2] << 16) | ((uint32_t)message->payload[3] << 24);
    cmd = (uint32_t)message->payload[4] | ((uint32_t)message->payload[5] << 8)
        | ((uint32_t)message->payload[6] << 16) | ((uint32_t)message->payload[7] << 24);
    if (ver != MICROS_VM_DYNAMIC_PROTOCOL_VERSION || cmd != req_type) {
        return false;
    }
    *result_out = (int32_t)((uint32_t)message->payload[8] | ((uint32_t)message->payload[9] << 8)
        | ((uint32_t)message->payload[10] << 16) | ((uint32_t)message->payload[11] << 24));
    return true;
}

static bool vm_authorize_shared(
    void *context,
    micros_endpoint_t caller,
    uint64_t backing_key,
    uint32_t max_prot
)
{
    const struct vfs_service_runtime *runtime = context;
    struct micros_ipc_message message;
    int32_t res = MICROS_VM_USER_RESULT_STATE;

    runtime_clear_bytes(&message, sizeof(message));
    message.type = MICROS_VM_MESSAGE_AUTHORIZE_SHARED;
    message.payload[0] = (uint8_t)MICROS_VM_DYNAMIC_PROTOCOL_VERSION;
    for (size_t i = 0; i < 4; ++i) {
        message.payload[4 + i] = (uint8_t)(caller >> (i * 8));
        message.payload[16 + i] = (uint8_t)(max_prot >> (i * 8));
    }
    for (size_t i = 0; i < 8; ++i) {
        message.payload[8 + i] = (uint8_t)(backing_key >> (i * 8));
    }
    return vfs_call_vm_user(runtime, &message, &res) && res == MICROS_VM_USER_RESULT_OK;
}

static bool vm_populate_shared(
    void *context,
    micros_endpoint_t caller,
    uint64_t virtual_address,
    micros_grant_t grant,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t file_page_index,
    int32_t *vm_result
)
{
    const struct vfs_service_runtime *runtime = context;
    struct micros_ipc_message message;

    runtime_clear_bytes(&message, sizeof(message));
    message.type = MICROS_VM_MESSAGE_POPULATE_PAGE;
    message.payload[0] = (uint8_t)MICROS_VM_DYNAMIC_PROTOCOL_VERSION;
    for (size_t i = 0; i < 4; ++i) {
        message.payload[4 + i] = (uint8_t)(flags >> (i * 8));
        message.payload[16 + i] = (uint8_t)(grant >> (i * 8));
        message.payload[20 + i] = (uint8_t)(caller >> (i * 8));
    }
    for (size_t i = 0; i < 8; ++i) {
        message.payload[8 + i] = (uint8_t)(virtual_address >> (i * 8));
        message.payload[24 + i] = (uint8_t)(backing_key >> (i * 8));
        message.payload[32 + i] = (uint8_t)(file_page_index >> (i * 8));
    }
    return vfs_call_vm_user(runtime, &message, vm_result);
}

static bool net_call(void *context, struct micros_ipc_message *message)
{
    struct vfs_service_runtime *runtime = context;
    micros_endpoint_t net_ep = vfs_state.net_endpoint != 0U
        ? vfs_state.net_endpoint
        : (runtime != NULL ? runtime->endpoints.net : 0U);

    if (runtime == NULL || net_ep == 0U || message == NULL) {
        return false;
    }
    runtime->endpoints.net = net_ep;
    return micros_runtime_call(net_ep, message) == MICROS_SYSCALL_ABI_OK
        && message->source == net_ep
        && message->reply_token == 0U;
}

static _Alignas(2048) uint8_t vfs_cp_scratch[
    MICROS_RS_SERVICE_CAPACITY * MICROS_RS_SERVICE_INFO_SIZE
];

static uint32_t cp_read_u32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static uint64_t cp_read_u64_le(const uint8_t *b)
{
    return (uint64_t)cp_read_u32_le(b)
        | ((uint64_t)cp_read_u32_le(b + 4) << 32);
}

static void cp_write_u32_le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static bool cp_ds_retrieve_scalar(
    micros_endpoint_t ds_endpoint,
    const char *key,
    size_t key_len,
    uint32_t expected_type,
    uint64_t *value_out,
    bool *responded_out
)
{
    micros_grant_t grant = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool responded;
    bool ok;

    if (ds_endpoint == 0U || key_len == 0U || key_len > MICROS_DS_KEY_MAX || key_len > sizeof(vfs_cp_scratch)) {
        return false;
    }
    runtime_clear_bytes(vfs_cp_scratch, key_len);
    for (size_t i = 0; i < key_len; ++i) {
        vfs_cp_scratch[i] = (uint8_t)key[i];
    }
    if (
        micros_runtime_grant_create(
            ds_endpoint,
            (uintptr_t)vfs_cp_scratch,
            key_len,
            MICROS_GRANT_PERMISSION_READ,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_DS_MESSAGE_RETRIEVE;
    cp_write_u32_le(&msg.payload[0], MICROS_DS_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], 0U);
    cp_write_u32_le(&msg.payload[8], grant);
    cp_write_u32_le(&msg.payload[12], (uint32_t)key_len);
    cp_write_u32_le(&msg.payload[16], MICROS_GRANT_NONE);
    cp_write_u32_le(&msg.payload[20], 0U);

    responded = micros_runtime_call(ds_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == ds_endpoint
        && msg.type == MICROS_DS_MESSAGE_RESULT
        && msg.reply_token == 0U
        && cp_read_u32_le(&msg.payload[0]) == MICROS_DS_PROTOCOL_VERSION
        && cp_read_u32_le(&msg.payload[4]) == MICROS_DS_MESSAGE_RETRIEVE;
    if (responded && responded_out != NULL) {
        *responded_out = true;
    }
    ok = responded
        && (int32_t)cp_read_u32_le(&msg.payload[8]) == MICROS_DS_RESULT_OK
        && cp_read_u32_le(&msg.payload[12]) == expected_type;
    if (ok && value_out != NULL) {
        *value_out = cp_read_u64_le(&msg.payload[40]);
    }
    (void)micros_runtime_grant_revoke(grant);
    return ok;
}

static bool cp_rs_query_list_count(micros_endpoint_t rs_endpoint, uint32_t *count_out)
{
    micros_grant_t grant = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    if (rs_endpoint == 0U) {
        return false;
    }
    runtime_clear_bytes(vfs_cp_scratch, sizeof(vfs_cp_scratch));
    if (
        micros_runtime_grant_create(
            rs_endpoint,
            (uintptr_t)vfs_cp_scratch,
            sizeof(vfs_cp_scratch),
            MICROS_GRANT_PERMISSION_WRITE,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_LIST;
    cp_write_u32_le(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], 0U);
    cp_write_u32_le(&msg.payload[8], grant);
    cp_write_u32_le(&msg.payload[12], (uint32_t)sizeof(vfs_cp_scratch));

    ok = micros_runtime_call(rs_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == rs_endpoint
        && msg.type == MICROS_RS_MESSAGE_RESULT
        && msg.reply_token == 0U
        && cp_read_u32_le(&msg.payload[0]) == MICROS_RS_PROTOCOL_VERSION
        && cp_read_u32_le(&msg.payload[4]) == MICROS_RS_MESSAGE_LIST
        && (int32_t)cp_read_u32_le(&msg.payload[8]) == MICROS_RS_RESULT_OK;
    if (ok && count_out != NULL) {
        *count_out = cp_read_u32_le(&msg.payload[32]);
    }
    (void)micros_runtime_grant_revoke(grant);
    return ok;
}

static bool query_control_plane(
    void *context,
    struct micros_vfs_control_plane_status *out
)
{
    const struct vfs_service_runtime *runtime = context;
    uint64_t val = 0;

    if (runtime == NULL || out == NULL) {
        return false;
    }
    runtime_clear_bytes(out, sizeof(*out));
    if (runtime->endpoints.ds != 0U) {
        bool ds_responded = false;

        if (cp_ds_retrieve_scalar(
                runtime->endpoints.ds, "service.sched", 13U, MICROS_DS_TYPE_ENDPOINT,
                &val, &ds_responded
            )) {
            out->sched_online = true;
            out->sched_endpoint = (micros_endpoint_t)val;
        }
        (void)cp_ds_retrieve_scalar(
            runtime->endpoints.ds, "sched.load.samples", 18U, MICROS_DS_TYPE_U64,
            &out->sched_load_samples, &ds_responded
        );
        (void)cp_ds_retrieve_scalar(
            runtime->endpoints.ds, "sched.load.runnable", 19U, MICROS_DS_TYPE_U64,
            &out->sched_load_runnable, &ds_responded
        );
        if (cp_ds_retrieve_scalar(
                runtime->endpoints.ds, "service.rs", 10U, MICROS_DS_TYPE_ENDPOINT,
                &val, &ds_responded
            )) {
            out->rs_endpoint = (micros_endpoint_t)val;
        }
        out->ds_online = ds_responded;
    }
    if (runtime->endpoints.rs != 0U) {
        uint32_t managed = 0U;

        if (cp_rs_query_list_count(runtime->endpoints.rs, &managed)
            && (out->rs_endpoint == 0U || out->rs_endpoint == runtime->endpoints.rs)) {
            out->rs_online = true;
            out->rs_endpoint = runtime->endpoints.rs;
            out->rs_managed_count = managed;
            out->rs_service_count = managed <= MICROS_RS_SERVICE_CAPACITY
                ? managed : MICROS_RS_SERVICE_CAPACITY;
            out->rs_services = out->rs_service_count > 0U
                ? (const struct micros_rs_service_info *)vfs_cp_scratch : NULL;
        }
    }
    return true;
}

static bool cp_rs_query_service(
    micros_endpoint_t rs_endpoint,
    const char *label,
    size_t label_len,
    uint8_t *state_out,
    micros_endpoint_t *endpoint_out
)
{
    micros_grant_t grant = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    if (
        rs_endpoint == 0U
        || label == NULL
        || label_len == 0U
        || label_len > MICROS_RS_LABEL_MAX_LENGTH
        || label_len > sizeof(vfs_cp_scratch)
    ) {
        return false;
    }
    runtime_clear_bytes(vfs_cp_scratch, label_len);
    for (size_t i = 0U; i < label_len; ++i) {
        vfs_cp_scratch[i] = (uint8_t)label[i];
    }
    if (
        micros_runtime_grant_create(
            rs_endpoint,
            (uintptr_t)vfs_cp_scratch,
            label_len,
            MICROS_GRANT_PERMISSION_READ,
            &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        return false;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_QUERY;
    cp_write_u32_le(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], 0U);
    cp_write_u32_le(&msg.payload[8], grant);
    cp_write_u32_le(&msg.payload[12], (uint32_t)label_len);

    ok = micros_runtime_call(rs_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == rs_endpoint
        && msg.type == MICROS_RS_MESSAGE_RESULT
        && msg.reply_token == 0U
        && cp_read_u32_le(&msg.payload[0]) == MICROS_RS_PROTOCOL_VERSION
        && cp_read_u32_le(&msg.payload[4]) == MICROS_RS_MESSAGE_QUERY
        && (int32_t)cp_read_u32_le(&msg.payload[8]) == MICROS_RS_RESULT_OK;
    (void)micros_runtime_grant_revoke(grant);
    if (!ok) {
        return false;
    }
    if (state_out != NULL) {
        *state_out = msg.payload[12];
    }
    if (endpoint_out != NULL) {
        *endpoint_out = cp_read_u32_le(&msg.payload[16]);
    }
    return true;
}

static bool endpoint_err_is_stale(micros_runtime_result_t r)
{
    return r == MICROS_SYSCALL_ABI_DEAD_ENDPOINT
        || r == MICROS_SYSCALL_ABI_ENDPOINT_CLOSING;
}

static micros_endpoint_t resolve_core_endpoint_via_ds_rs(
    const struct vfs_service_runtime *runtime,
    const char *ds_key,
    size_t ds_key_len,
    const char *rs_label,
    size_t rs_label_len,
    micros_endpoint_t stale_ep
)
{
    uint64_t val = 0U;

    if (runtime == NULL || runtime->endpoints.ds == 0U) {
        return MICROS_ENDPOINT_NONE;
    }
    if (
        cp_ds_retrieve_scalar(
            runtime->endpoints.ds, ds_key, ds_key_len, MICROS_DS_TYPE_ENDPOINT,
            &val, NULL
        )
        && val != 0U
        && val <= UINT32_MAX
        && (micros_endpoint_t)val != stale_ep
    ) {
        return (micros_endpoint_t)val;
    }
    if (runtime->endpoints.rs == 0U) {
        return (val != 0U && val <= UINT32_MAX && (micros_endpoint_t)val != stale_ep)
            ? (micros_endpoint_t)val
            : MICROS_ENDPOINT_NONE;
    }
    unsigned stale_running_polls = 0U;

    for (unsigned iter = 0U; iter < 4096U; ++iter) {
        uint8_t rs_state = 0U;
        micros_endpoint_t rs_ep = MICROS_ENDPOINT_NONE;

        if (!cp_rs_query_service(
                runtime->endpoints.rs, rs_label, rs_label_len, &rs_state, &rs_ep
            )) {
            break;
        }
        if (
            rs_state == MICROS_RS_STATE_RUNNING
            && rs_ep != 0U
            && rs_ep != MICROS_ENDPOINT_NONE
            && rs_ep != stale_ep
        ) {
            return rs_ep;
        }
        if (rs_state == MICROS_RS_STATE_FAILED || rs_state == MICROS_RS_STATE_STOPPED) {
            return MICROS_ENDPOINT_NONE;
        }
        if (
            rs_state == MICROS_RS_STATE_RUNNING
            && rs_ep == stale_ep
            && stale_ep != 0U
            && stale_ep != MICROS_ENDPOINT_NONE
        ) {
            /* Kernel fault teardown closes old_endpoint before PM calls RS CRASH_REPORT;
             * allow a bounded poll window for PM -> RS rotation, then break promptly so a
             * concurrent PM -> VFS caller is never starved. */
            if (++stale_running_polls >= 256U) {
                break;
            }
        }
    }
    if (
        cp_ds_retrieve_scalar(
            runtime->endpoints.ds, ds_key, ds_key_len, MICROS_DS_TYPE_ENDPOINT,
            &val, NULL
        )
        && val != 0U
        && val <= UINT32_MAX
        && (micros_endpoint_t)val != stale_ep
    ) {
        return (micros_endpoint_t)val;
    }
    return MICROS_ENDPOINT_NONE;
}

static micros_endpoint_t resolve_net_endpoint(
    struct vfs_service_runtime *runtime,
    bool force_refresh,
    micros_endpoint_t stale_ep
)
{
    micros_endpoint_t cur_ep;

    if (runtime == NULL) {
        return MICROS_ENDPOINT_NONE;
    }
    cur_ep = vfs_state.net_endpoint != 0U
        ? vfs_state.net_endpoint : runtime->endpoints.net;
    if (
        !force_refresh
        && cur_ep != 0U
        && cur_ep != MICROS_ENDPOINT_NONE
        && cur_ep != stale_ep
    ) {
        runtime->endpoints.net = cur_ep;
        return cur_ep;
    }
    if (runtime->endpoints.ds == 0U) {
        return (cur_ep != 0U && cur_ep != stale_ep) ? cur_ep : MICROS_ENDPOINT_NONE;
    }
    {
        micros_endpoint_t ep = resolve_core_endpoint_via_ds_rs(
            runtime, "service.net", 11U, "net", 3U, stale_ep
        );

        if (ep != 0U && ep != MICROS_ENDPOINT_NONE) {
            runtime->endpoints.net = ep;
            return ep;
        }
    }
    return MICROS_ENDPOINT_NONE;
}

static void sync_vfs_net_endpoint(
    struct vfs_service_runtime *runtime,
    micros_endpoint_t new_ep
)
{
    if (runtime == NULL || new_ep == 0U || new_ep == MICROS_ENDPOINT_NONE) {
        return;
    }
    runtime->endpoints.net = new_ep;
    if (vfs_state.net_endpoint != new_ep) {
        (void)micros_vfs_handle_net_endpoint_rotated(&vfs_state, new_ep, runtime->io);
    }
}

static micros_endpoint_t net_refresh_endpoint(void *context, bool force_refresh)
{
    struct vfs_service_runtime *runtime = context;
    micros_endpoint_t cur_ep;

    if (runtime == NULL) {
        return MICROS_ENDPOINT_NONE;
    }
    cur_ep = vfs_state.net_endpoint != 0U
        ? vfs_state.net_endpoint : runtime->endpoints.net;
    if (!force_refresh) {
        uint64_t val = 0U;

        if (
            runtime->endpoints.ds != 0U
            && cp_ds_retrieve_scalar(
                runtime->endpoints.ds, "service.net", 11U, MICROS_DS_TYPE_ENDPOINT,
                &val, NULL
            )
            && val != 0U
            && val <= UINT32_MAX
        ) {
            runtime->endpoints.net = (micros_endpoint_t)val;
            return runtime->endpoints.net;
        }
        return cur_ep;
    }
    return resolve_net_endpoint(runtime, true, cur_ep);
}

static bool query_net_subinfo_ns(
    struct vfs_service_runtime *runtime,
    uint32_t subkind,
    uint8_t caller_ns,
    void *out,
    size_t out_len
)
{
    micros_endpoint_t stale_ep = MICROS_ENDPOINT_NONE;

    if (runtime == NULL || out == NULL || out_len == 0U
        || (runtime->endpoints.net == 0U && vfs_state.net_endpoint == 0U)
        || caller_ns >= MICROS_NET_NS_MAX) {
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        micros_endpoint_t net_ep = resolve_net_endpoint(runtime, attempt > 0, stale_ep);
        micros_grant_t grant = MICROS_GRANT_NONE;
        struct micros_ipc_message msg;
        micros_runtime_result_t gres;
        micros_runtime_result_t call_res;
        bool ok;

        if (net_ep == 0U || net_ep == MICROS_ENDPOINT_NONE) {
            return false;
        }
        sync_vfs_net_endpoint(runtime, net_ep);
        runtime_clear_bytes(out, out_len);
        gres = micros_runtime_grant_create(
            net_ep,
            (uintptr_t)out,
            out_len,
            MICROS_GRANT_PERMISSION_WRITE,
            &grant
        );
        if (endpoint_err_is_stale(gres)) {
            stale_ep = net_ep;
            continue;
        }
        if (gres != MICROS_SYSCALL_ABI_OK || grant == MICROS_GRANT_NONE) {
            return false;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = MICROS_NET_MESSAGE_INFO;
        cp_write_u32_le(&msg.payload[0], MICROS_NET_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], grant);
        cp_write_u32_le(&msg.payload[8], (uint32_t)out_len);
        cp_write_u32_le(&msg.payload[12], subkind);
        cp_write_u32_le(&msg.payload[16], (uint32_t)caller_ns);

        call_res = micros_runtime_call(net_ep, &msg);
        (void)micros_runtime_grant_revoke(grant);
        if (endpoint_err_is_stale(call_res)) {
            stale_ep = net_ep;
            continue;
        }
        ok = call_res == MICROS_SYSCALL_ABI_OK
            && msg.source == net_ep
            && msg.type == MICROS_NET_MESSAGE_RESULT
            && msg.reply_token == 0U
            && cp_read_u32_le(&msg.payload[0]) == MICROS_NET_PROTOCOL_VERSION
            && (int32_t)cp_read_u32_le(&msg.payload[4]) == MICROS_VFS_RESULT_OK;
        return ok;
    }
    return false;
}

static bool query_net_subinfo(
    struct vfs_service_runtime *runtime,
    uint32_t subkind,
    void *out,
    size_t out_len
)
{
    return query_net_subinfo_ns(runtime, subkind, 0U, out, out_len);
}

static bool query_net_info(
    void *context,
    struct micros_net_info_snapshot *out
)
{
    return query_net_subinfo(context, MICROS_NET_INFO_SUBKIND_MAIN, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->socket_count <= MICROS_NET_SOCKET_CAPACITY
        && out->arp_count <= MICROS_NET_ARP_SNAP_CAPACITY;
}

static bool query_net_routes(
    void *context,
    struct micros_net_route_snapshot *out
)
{
    return query_net_subinfo(context, MICROS_NET_INFO_SUBKIND_ROUTES, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->count <= MICROS_NET_ROUTE_CAPACITY;
}

static bool query_net_fw(
    void *context,
    struct micros_net_fw_snapshot *out
)
{
    return query_net_subinfo(context, MICROS_NET_INFO_SUBKIND_FW, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->rule_count <= MICROS_NET_FW_RULE_CAPACITY;
}

static bool query_net_conntrack(
    void *context,
    struct micros_net_conntrack_snapshot *out
)
{
    return query_net_subinfo(context, MICROS_NET_INFO_SUBKIND_CONNTRACK, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->count <= MICROS_NET_CONNTRACK_CAPACITY;
}

static bool query_net_wg(
    void *context,
    struct micros_net_wg_snapshot *out
)
{
    return query_net_subinfo(context, MICROS_NET_INFO_SUBKIND_WG, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->peer_count <= MICROS_NET_WG_PEER_CAPACITY;
}

static bool query_net_info_ns(
    void *context,
    uint8_t caller_ns,
    struct micros_net_info_snapshot *out
)
{
    return query_net_subinfo_ns(context, MICROS_NET_INFO_SUBKIND_MAIN, caller_ns, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->socket_count <= MICROS_NET_SOCKET_CAPACITY
        && out->arp_count <= MICROS_NET_ARP_SNAP_CAPACITY;
}

static bool query_net_routes_ns(
    void *context,
    uint8_t caller_ns,
    struct micros_net_route_snapshot *out
)
{
    return query_net_subinfo_ns(context, MICROS_NET_INFO_SUBKIND_ROUTES, caller_ns, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->count <= MICROS_NET_ROUTE_CAPACITY;
}

static bool query_net_routes6_ns(
    void *context,
    uint8_t caller_ns,
    struct micros_net_route6_snapshot *out
)
{
    return query_net_subinfo_ns(context, MICROS_NET_INFO_SUBKIND_ROUTES6, caller_ns, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->count <= MICROS_NET_ROUTE6_CAPACITY;
}

static bool query_net_fw_ns(
    void *context,
    uint8_t caller_ns,
    struct micros_net_fw_snapshot *out
)
{
    return query_net_subinfo_ns(context, MICROS_NET_INFO_SUBKIND_FW, caller_ns, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->rule_count <= MICROS_NET_FW_RULE_CAPACITY;
}

static bool query_net_conntrack_ns(
    void *context,
    uint8_t caller_ns,
    struct micros_net_conntrack_snapshot *out
)
{
    return query_net_subinfo_ns(context, MICROS_NET_INFO_SUBKIND_CONNTRACK, caller_ns, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->count <= MICROS_NET_CONNTRACK_CAPACITY;
}

static bool query_net_bridge(
    void *context,
    uint8_t caller_ns,
    struct micros_net_bridge_snapshot *out
)
{
    return query_net_subinfo_ns(context, MICROS_NET_INFO_SUBKIND_BRIDGE, caller_ns, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->bridge_count <= MICROS_NET_BRIDGE_CAPACITY;
}

static bool query_net_netns(
    void *context,
    uint8_t caller_ns,
    struct micros_net_netns_snapshot *out
)
{
    return query_net_subinfo_ns(context, MICROS_NET_INFO_SUBKIND_NETNS, caller_ns, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->ns_count <= MICROS_NET_NS_MAX
        && out->veth_count <= MICROS_NET_VETH_EP_CAPACITY;
}

static bool query_net_nat(
    void *context,
    uint8_t caller_ns,
    struct micros_net_nat_snapshot *out
)
{
    return query_net_subinfo_ns(context, MICROS_NET_INFO_SUBKIND_NAT, caller_ns, out, sizeof(*out))
        && out->version == MICROS_NET_PROTOCOL_VERSION
        && out->dnat_rule_count <= MICROS_NET_DNAT_RULE_CAPACITY
        && out->entry_count <= MICROS_NET_NAT_ENTRY_CAPACITY;
}

static enum micros_vfs_result net_config(
    void *context,
    const struct micros_net_config_req *req,
    uint32_t *val_out
)
{
    struct vfs_service_runtime *runtime = context;
    micros_endpoint_t stale_ep = MICROS_ENDPOINT_NONE;
    bool is_fault;

    if (val_out != NULL) {
        *val_out = 0U;
    }
    if (
        runtime == NULL
        || req == NULL
        || (runtime->endpoints.net == 0U && vfs_state.net_endpoint == 0U)
    ) {
        return MICROS_VFS_RESULT_NOT_SUPPORTED;
    }
    is_fault = (req->cmd == MICROS_NET_CFG_INJECT_FAULT);
    for (int attempt = 0; attempt < 2; ++attempt) {
        micros_endpoint_t net_ep = resolve_net_endpoint(
            runtime, is_fault || attempt > 0, stale_ep
        );
        micros_grant_t grant = MICROS_GRANT_NONE;
        struct micros_ipc_message msg;
        micros_runtime_result_t gres;
        micros_runtime_result_t call_res;
        bool ok;

        if (net_ep == 0U || net_ep == MICROS_ENDPOINT_NONE) {
            return MICROS_VFS_RESULT_NOT_SUPPORTED;
        }
        sync_vfs_net_endpoint(runtime, net_ep);
        gres = micros_runtime_grant_create(
            net_ep,
            (uintptr_t)req,
            sizeof(*req),
            MICROS_GRANT_PERMISSION_READ,
            &grant
        );
        if (endpoint_err_is_stale(gres)) {
            stale_ep = net_ep;
            continue;
        }
        if (gres != MICROS_SYSCALL_ABI_OK || grant == MICROS_GRANT_NONE) {
            return MICROS_VFS_RESULT_GRANT;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = MICROS_NET_MESSAGE_CONFIG;
        cp_write_u32_le(&msg.payload[0], MICROS_NET_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], grant);
        cp_write_u32_le(&msg.payload[8], (uint32_t)sizeof(*req));

        call_res = micros_runtime_call(net_ep, &msg);
        (void)micros_runtime_grant_revoke(grant);
        if (endpoint_err_is_stale(call_res)) {
            if (is_fault) {
                micros_endpoint_t new_ep = resolve_net_endpoint(runtime, true, net_ep);

                if (new_ep != 0U && new_ep != MICROS_ENDPOINT_NONE && new_ep != net_ep) {
                    sync_vfs_net_endpoint(runtime, new_ep);
                } else {
                    (void)micros_vfs_reset_net_sockets(&vfs_state, runtime->io);
                }
                return MICROS_VFS_RESULT_OK;
            }
            stale_ep = net_ep;
            continue;
        }
        ok = call_res == MICROS_SYSCALL_ABI_OK
            && msg.source == net_ep
            && msg.type == MICROS_NET_MESSAGE_RESULT
            && msg.reply_token == 0U
            && cp_read_u32_le(&msg.payload[0]) == MICROS_NET_PROTOCOL_VERSION;
        if (!ok) {
            return MICROS_VFS_RESULT_IO;
        }
        if (val_out != NULL) {
            *val_out = cp_read_u32_le(&msg.payload[8]);
        }
        return (enum micros_vfs_result)(int32_t)cp_read_u32_le(&msg.payload[4]);
    }
    return MICROS_VFS_RESULT_IO;
}

static bool sched_err_is_stale(micros_runtime_result_t r)
{
    return endpoint_err_is_stale(r);
}

static micros_endpoint_t resolve_sched_endpoint(
    struct vfs_service_runtime *runtime,
    bool force_refresh,
    micros_endpoint_t stale_ep
)
{
    if (runtime == NULL || runtime->endpoints.ds == 0U) {
        return MICROS_ENDPOINT_NONE;
    }
    if (
        !force_refresh
        && runtime->sched_endpoint != 0U
        && runtime->sched_endpoint != MICROS_ENDPOINT_NONE
        && runtime->sched_endpoint != stale_ep
    ) {
        return runtime->sched_endpoint;
    }
    runtime->sched_endpoint = resolve_core_endpoint_via_ds_rs(
        runtime, "service.sched", 13U, "sched", 5U, stale_ep
    );
    return runtime->sched_endpoint;
}

static bool query_perf_snapshot(
    void *context,
    struct micros_perf_snapshot *out
)
{
    struct vfs_service_runtime *runtime = context;

    micros_endpoint_t stale_ep = MICROS_ENDPOINT_NONE;

    if (runtime == NULL || out == NULL) {
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        micros_endpoint_t sched = resolve_sched_endpoint(runtime, attempt > 0, stale_ep);
        micros_grant_t grant = MICROS_GRANT_NONE;
        struct micros_ipc_message msg;
        micros_runtime_result_t call_res;

        if (sched == MICROS_ENDPOINT_NONE) {
            return false;
        }
        runtime_clear_bytes(out, sizeof(*out));
        micros_runtime_result_t gres = micros_runtime_grant_create(
            sched, (uintptr_t)out, sizeof(*out),
            MICROS_GRANT_PERMISSION_WRITE, &grant
        );

        if (sched_err_is_stale(gres)) {
            runtime->sched_endpoint = MICROS_ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        if (gres != MICROS_SYSCALL_ABI_OK || grant == MICROS_GRANT_NONE) {
            return false;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = MICROS_SCHED_MESSAGE_PERF_QUERY;
        cp_write_u32_le(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], 0U);
        cp_write_u32_le(&msg.payload[8], grant);
        cp_write_u32_le(&msg.payload[12], (uint32_t)sizeof(*out));
        call_res = micros_runtime_call(sched, &msg);
        (void)micros_runtime_grant_revoke(grant);
        if (sched_err_is_stale(call_res)) {
            runtime->sched_endpoint = MICROS_ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        return call_res == MICROS_SYSCALL_ABI_OK
            && msg.source == sched
            && msg.type == MICROS_SCHED_MESSAGE_RESULT
            && msg.reply_token == 0U
            && cp_read_u32_le(&msg.payload[0]) == MICROS_SCHED_PROTOCOL_VERSION
            && cp_read_u32_le(&msg.payload[4]) == MICROS_SCHED_MESSAGE_PERF_QUERY
            && (int32_t)cp_read_u32_le(&msg.payload[8]) == MICROS_SCHED_RESULT_OK
            && out->version == MICROS_PERF_VERSION
            && out->size == MICROS_PERF_SNAPSHOT_SIZE;
    }
    return false;
}

static bool query_lockstat(
    void *context,
    struct micros_lockstat_snapshot *out
)
{
    struct vfs_service_runtime *runtime = context;

    micros_endpoint_t stale_ep = MICROS_ENDPOINT_NONE;

    if (runtime == NULL || out == NULL) {
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        micros_endpoint_t sched = resolve_sched_endpoint(runtime, attempt > 0, stale_ep);
        struct micros_ipc_message msg;
        micros_grant_t grant = MICROS_GRANT_NONE;
        micros_runtime_result_t call_res;

        if (sched == MICROS_ENDPOINT_NONE) {
            return false;
        }
        micros_runtime_result_t gres = micros_runtime_grant_create(
            sched, (uintptr_t)out, sizeof(*out),
            MICROS_GRANT_PERMISSION_WRITE, &grant
        );

        if (sched_err_is_stale(gres)) {
            runtime->sched_endpoint = MICROS_ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        if (gres != MICROS_SYSCALL_ABI_OK || grant == MICROS_GRANT_NONE) {
            return false;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = MICROS_SCHED_MESSAGE_LOCKSTAT;
        cp_write_u32_le(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], 0U);
        cp_write_u32_le(&msg.payload[8], grant);
        cp_write_u32_le(&msg.payload[12], (uint32_t)sizeof(*out));
        call_res = micros_runtime_call(sched, &msg);
        (void)micros_runtime_grant_revoke(grant);
        if (sched_err_is_stale(call_res)) {
            runtime->sched_endpoint = MICROS_ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        return call_res == MICROS_SYSCALL_ABI_OK
            && msg.source == sched
            && msg.type == MICROS_SCHED_MESSAGE_RESULT
            && msg.reply_token == 0U
            && cp_read_u32_le(&msg.payload[0]) == MICROS_SCHED_PROTOCOL_VERSION
            && cp_read_u32_le(&msg.payload[4]) == MICROS_SCHED_MESSAGE_LOCKSTAT
            && (int32_t)cp_read_u32_le(&msg.payload[8]) == MICROS_SCHED_RESULT_OK
            && out->version == MICROS_LOCKSTAT_VERSION
            && out->size == sizeof(*out);
    }
    return false;
}

static enum micros_vfs_result perf_control(
    void *context,
    const struct micros_perf_control_req *req
)
{
    struct vfs_service_runtime *runtime = context;
    micros_endpoint_t stale_ep = MICROS_ENDPOINT_NONE;
    bool is_fault;

    if (runtime == NULL || req == NULL) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    is_fault = (req->op == MICROS_PERF_CTL_INJECT_FAULT);
    for (int attempt = 0; attempt < 2; ++attempt) {
        micros_endpoint_t sched = resolve_sched_endpoint(
            runtime, is_fault || attempt > 0, stale_ep
        );
        struct micros_ipc_message msg;
        micros_runtime_result_t call_res;

        if (sched == MICROS_ENDPOINT_NONE) {
            return MICROS_VFS_RESULT_NOT_SUPPORTED;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = MICROS_SCHED_MESSAGE_PERF_CONTROL;
        cp_write_u32_le(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], req->op);
        cp_write_u32_le(&msg.payload[8], req->period_ticks);
        cp_write_u32_le(&msg.payload[12], req->flags);
        cp_write_u32_le(&msg.payload[16], req->target_endpoint);
        call_res = micros_runtime_call(sched, &msg);
        if (sched_err_is_stale(call_res)) {
            runtime->sched_endpoint = MICROS_ENDPOINT_NONE;
            if (is_fault) {
                (void)resolve_sched_endpoint(runtime, true, sched);
                return MICROS_VFS_RESULT_OK;
            }
            stale_ep = sched;
            continue;
        }
        if (
            call_res != MICROS_SYSCALL_ABI_OK
            || msg.source != sched
            || msg.type != MICROS_SCHED_MESSAGE_RESULT
            || msg.reply_token != 0U
            || cp_read_u32_le(&msg.payload[0]) != MICROS_SCHED_PROTOCOL_VERSION
            || cp_read_u32_le(&msg.payload[4]) != MICROS_SCHED_MESSAGE_PERF_CONTROL
        ) {
            return MICROS_VFS_RESULT_IO;
        }
        int32_t sres = (int32_t)cp_read_u32_le(&msg.payload[8]);

        if (sres == MICROS_SCHED_RESULT_OK) {
            return MICROS_VFS_RESULT_OK;
        }
        if (sres == MICROS_SCHED_RESULT_MALFORMED) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        return MICROS_VFS_RESULT_STATE;
    }
    return MICROS_VFS_RESULT_NOT_SUPPORTED;
}

static bool drain_perf_samples(
    void *context,
    uint32_t max_samples,
    struct micros_perf_sample_batch *out
)
{
    struct vfs_service_runtime *runtime = context;

    micros_endpoint_t stale_ep = MICROS_ENDPOINT_NONE;

    if (
        runtime == NULL
        || out == NULL
        || max_samples == 0U
        || max_samples > MICROS_PERF_DRAIN_MAX
    ) {
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        micros_endpoint_t sched = resolve_sched_endpoint(runtime, attempt > 0, stale_ep);
        micros_grant_t grant = MICROS_GRANT_NONE;
        struct micros_ipc_message msg;
        micros_runtime_result_t call_res;

        if (sched == MICROS_ENDPOINT_NONE) {
            return false;
        }
        runtime_clear_bytes(out, sizeof(*out));
        micros_runtime_result_t gres = micros_runtime_grant_create(
            sched, (uintptr_t)out, sizeof(*out),
            MICROS_GRANT_PERMISSION_WRITE, &grant
        );

        if (sched_err_is_stale(gres)) {
            runtime->sched_endpoint = MICROS_ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        if (gres != MICROS_SYSCALL_ABI_OK || grant == MICROS_GRANT_NONE) {
            return false;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = MICROS_SCHED_MESSAGE_PERF_DRAIN;
        cp_write_u32_le(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], max_samples);
        cp_write_u32_le(&msg.payload[8], grant);
        cp_write_u32_le(&msg.payload[12], (uint32_t)sizeof(*out));
        call_res = micros_runtime_call(sched, &msg);
        (void)micros_runtime_grant_revoke(grant);
        if (sched_err_is_stale(call_res)) {
            runtime->sched_endpoint = MICROS_ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        return call_res == MICROS_SYSCALL_ABI_OK
            && msg.source == sched
            && msg.type == MICROS_SCHED_MESSAGE_RESULT
            && msg.reply_token == 0U
            && cp_read_u32_le(&msg.payload[0]) == MICROS_SCHED_PROTOCOL_VERSION
            && cp_read_u32_le(&msg.payload[4]) == MICROS_SCHED_MESSAGE_PERF_DRAIN
            && (int32_t)cp_read_u32_le(&msg.payload[8]) == MICROS_SCHED_RESULT_OK
            && out->version == MICROS_PERF_VERSION
            && out->size == MICROS_PERF_SAMPLE_BATCH_SIZE
            && out->count <= MICROS_PERF_DRAIN_MAX;
    }
    return false;
}

static bool query_vm_stats(
    void *context,
    struct micros_vm_stats_snapshot *out
)
{
    const struct vfs_service_runtime *runtime = context;
    micros_grant_t grant = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    int32_t res = MICROS_VM_USER_RESULT_STATE;

    if (
        runtime == NULL
        || out == NULL
        || runtime->endpoints.vm == 0U
        || runtime->endpoints.vm == MICROS_ENDPOINT_NONE
    ) {
        return false;
    }
    runtime_clear_bytes(out, sizeof(*out));
    if (
        micros_runtime_grant_create(
            runtime->endpoints.vm, (uintptr_t)out, sizeof(*out),
            MICROS_GRANT_PERMISSION_WRITE, &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        return false;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_VM_MESSAGE_QUERY_STATS;
    cp_write_u32_le(&msg.payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], grant);
    cp_write_u32_le(&msg.payload[8], (uint32_t)sizeof(*out));
    bool ok = vfs_call_vm_user(runtime, &msg, &res)
        && res == MICROS_VM_USER_RESULT_OK
        && out->version == MICROS_VM_STATS_VERSION
        && out->size == MICROS_VM_STATS_SNAPSHOT_SIZE;

    (void)micros_runtime_grant_revoke(grant);
    return ok;
}

static bool query_vm_maps(
    void *context,
    micros_endpoint_t target,
    struct micros_vm_maps_snapshot *out
)
{
    const struct vfs_service_runtime *runtime = context;
    micros_grant_t grant = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    int32_t res = MICROS_VM_USER_RESULT_STATE;

    if (
        runtime == NULL
        || out == NULL
        || target == MICROS_ENDPOINT_NONE
        || target == MICROS_ENDPOINT_ANY
        || runtime->endpoints.vm == 0U
        || runtime->endpoints.vm == MICROS_ENDPOINT_NONE
    ) {
        return false;
    }
    runtime_clear_bytes(out, sizeof(*out));
    if (
        micros_runtime_grant_create(
            runtime->endpoints.vm, (uintptr_t)out, sizeof(*out),
            MICROS_GRANT_PERMISSION_WRITE, &grant
        ) != MICROS_SYSCALL_ABI_OK
        || grant == MICROS_GRANT_NONE
    ) {
        return false;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_VM_MESSAGE_QUERY_MAPS;
    cp_write_u32_le(&msg.payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], target);
    cp_write_u32_le(&msg.payload[8], grant);
    cp_write_u32_le(&msg.payload[12], (uint32_t)sizeof(*out));
    bool ok = vfs_call_vm_user(runtime, &msg, &res)
        && res == MICROS_VM_USER_RESULT_OK
        && out->version == MICROS_VM_MAPS_VERSION
        && out->size == MICROS_VM_MAPS_SNAPSHOT_SIZE
        && out->entry_count <= MICROS_VM_MAPS_MAX_ENTRIES;

    (void)micros_runtime_grant_revoke(grant);
    return ok;
}

static enum micros_vfs_result vm_aslr_ctl(
    void *context,
    uint32_t op,
    uint32_t mode,
    uint32_t *mode_out
)
{
    const struct vfs_service_runtime *runtime = context;
    struct micros_ipc_message msg;
    int32_t res = MICROS_VM_USER_RESULT_STATE;

    if (
        runtime == NULL
        || runtime->endpoints.vm == 0U
        || runtime->endpoints.vm == MICROS_ENDPOINT_NONE
    ) {
        return MICROS_VFS_RESULT_NOT_SUPPORTED;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_VM_MESSAGE_ASLR_CTL;
    cp_write_u32_le(&msg.payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], op);
    cp_write_u32_le(&msg.payload[8], mode);
    if (!vfs_call_vm_user(runtime, &msg, &res)) {
        return MICROS_VFS_RESULT_IO;
    }
    if (res == MICROS_VM_USER_RESULT_RANGE || res == MICROS_VM_USER_RESULT_MALFORMED) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
    if (res != MICROS_VM_USER_RESULT_OK) {
        return MICROS_VFS_RESULT_ACCESS;
    }
    if (mode_out != NULL) {
        *mode_out = cp_read_u32_le(&msg.payload[16]);
    }
    return MICROS_VFS_RESULT_OK;
}

static enum micros_vfs_result vm_swap_ctl(
    void *context,
    uint32_t op,
    const struct micros_vm_swap_chunk_desc *chunk,
    uint32_t arg,
    uint32_t *val_out
)
{
    const struct vfs_service_runtime *runtime = context;
    struct micros_ipc_message msg;
    int32_t res = MICROS_VM_USER_RESULT_STATE;
    micros_grant_t grant = MICROS_GRANT_NONE;

    if (
        runtime == NULL
        || runtime->endpoints.vm == 0U
        || runtime->endpoints.vm == MICROS_ENDPOINT_NONE
    ) {
        return MICROS_VFS_RESULT_NOT_SUPPORTED;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    if (op == MICROS_VM_SWAP_CTL_LOAD_CHUNK) {
        uint32_t byte_len;

        if (
            chunk == NULL
            || chunk->disk_blocks == NULL
            || chunk->slot_count == 0U
            || chunk->slot_count > MICROS_VM_SWAP_CHUNK_MAX_SLOTS
        ) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        byte_len = chunk->slot_count * 4U;
        if (
            micros_runtime_grant_create(
                runtime->endpoints.vm, (uintptr_t)chunk->disk_blocks, byte_len,
                MICROS_GRANT_PERMISSION_READ, &grant
            ) != MICROS_SYSCALL_ABI_OK
        ) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
        msg.type = MICROS_VM_MESSAGE_SWAP_CTL;
        cp_write_u32_le(&msg.payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], op);
        cp_write_u32_le(&msg.payload[8], grant);
        cp_write_u32_le(&msg.payload[12], byte_len);
        cp_write_u32_le(&msg.payload[16], chunk->start_slot);
        cp_write_u32_le(&msg.payload[20], chunk->total_slots);
    } else {
        msg.type = MICROS_VM_MESSAGE_SWAP_CTL;
        cp_write_u32_le(&msg.payload[0], MICROS_VM_DYNAMIC_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], op);
        cp_write_u32_le(&msg.payload[8], arg);
        cp_write_u32_le(&msg.payload[12], 0U);
    }
    bool ok = vfs_call_vm_user(runtime, &msg, &res);
    if (grant != MICROS_GRANT_NONE) {
        (void)micros_runtime_grant_revoke(grant);
    }
    if (!ok) {
        return MICROS_VFS_RESULT_IO;
    }
    switch (res) {
    case MICROS_VM_USER_RESULT_OK:
        if (val_out != NULL) {
            *val_out = cp_read_u32_le(&msg.payload[16]);
        }
        return MICROS_VFS_RESULT_OK;
    case MICROS_VM_USER_RESULT_EXISTS:
        return MICROS_VFS_RESULT_BUSY;
    case MICROS_VM_USER_RESULT_NO_SPACE:
        return MICROS_VFS_RESULT_NO_SPACE;
    case MICROS_VM_USER_RESULT_RANGE:
    case MICROS_VM_USER_RESULT_MALFORMED:
    case MICROS_VM_USER_RESULT_NOT_MAPPED:
        return MICROS_VFS_RESULT_MALFORMED;
    default:
        return MICROS_VFS_RESULT_IO;
    }
}

static bool query_platform_info(
    void *context,
    struct micros_platform_snapshot *out
)
{
    (void)context;
    if (out == NULL) {
        return false;
    }
    runtime_clear_bytes(out, sizeof(*out));
    return micros_runtime_raw_syscall(
        MICROS_PLATFORM_CONTROL_QUERY_INFO,
        (uintptr_t)out,
        0U, 0U, 0U, 0U, 0U,
        MICROS_SYSCALL_ABI_PLATFORM_CONTROL
    ) == MICROS_SYSCALL_ABI_OK
        && out->version == MICROS_PLATFORM_SNAPSHOT_VERSION
        && out->size == sizeof(*out);
}

static bool read_hw_entropy(
    void *context,
    uint8_t *buf,
    size_t len
)
{
    (void)context;
    if (buf == NULL || len == 0U || len > MICROS_PLATFORM_ENTROPY_MAX_BYTES) {
        return false;
    }
    return micros_runtime_raw_syscall(
        MICROS_PLATFORM_CONTROL_READ_ENTROPY,
        (uintptr_t)buf,
        (uint64_t)len,
        0U, 0U, 0U, 0U,
        MICROS_SYSCALL_ABI_PLATFORM_CONTROL
    ) == MICROS_SYSCALL_ABI_OK;
}

static bool p9_info(
    void *context,
    uint32_t device_index,
    struct micros_p9_device_info *out
)
{
    (void)context;
    if (out == NULL) {
        return false;
    }
    runtime_clear_bytes(out, sizeof(*out));
    return micros_runtime_raw_syscall(
        MICROS_PLATFORM_CONTROL_P9_INFO,
        (uint64_t)device_index,
        (uintptr_t)out,
        0U, 0U, 0U, 0U,
        MICROS_SYSCALL_ABI_PLATFORM_CONTROL
    ) == MICROS_SYSCALL_ABI_OK
        && out->version == MICROS_PLATFORM_CONTROL_VERSION;
}

static bool p9_transact(
    void *context,
    uint32_t device_index,
    const uint8_t *tx,
    uint32_t tx_len,
    uint8_t *rx,
    uint32_t rx_cap,
    uint32_t *rx_len_out
)
{
    (void)context;
    if (tx == NULL || rx == NULL || rx_len_out == NULL) {
        return false;
    }
    *rx_len_out = 0U;
    return micros_runtime_raw_syscall(
        MICROS_PLATFORM_CONTROL_P9_TRANSACT,
        (uint64_t)device_index,
        (uintptr_t)tx,
        (uint64_t)tx_len,
        (uintptr_t)rx,
        (uint64_t)rx_cap,
        (uintptr_t)rx_len_out,
        MICROS_SYSCALL_ABI_PLATFORM_CONTROL
    ) == MICROS_SYSCALL_ABI_OK;
}

static bool platform_blk_info(
    void *context,
    uint32_t device_index,
    struct micros_platform_blk_info *out
)
{
    (void)context;
    if (out == NULL) {
        return false;
    }
    runtime_clear_bytes(out, sizeof(*out));
    return micros_runtime_raw_syscall(
        MICROS_PLATFORM_CONTROL_BLK_INFO,
        (uint64_t)device_index,
        (uintptr_t)out,
        0U, 0U, 0U, 0U,
        MICROS_SYSCALL_ABI_PLATFORM_CONTROL
    ) == MICROS_SYSCALL_ABI_OK
        && out->version == MICROS_PLATFORM_BLK_INFO_VERSION;
}

static bool platform_blk_transfer(
    void *context,
    uint32_t device_index,
    uint32_t direction,
    uint64_t lba,
    uint32_t sector_count,
    uint8_t *buf
)
{
    (void)context;
    if (buf == NULL || sector_count == 0U || sector_count > MICROS_BLK_MAX_TRANSFER_SECTORS) {
        return false;
    }
    return micros_runtime_raw_syscall(
        MICROS_PLATFORM_CONTROL_BLK_TRANSFER,
        (uint64_t)device_index,
        (uint64_t)direction,
        lba,
        (uint64_t)sector_count,
        (uintptr_t)buf,
        0U,
        MICROS_SYSCALL_ABI_PLATFORM_CONTROL
    ) == MICROS_SYSCALL_ABI_OK;
}

static bool platform_blk_flush(
    void *context,
    uint32_t device_index
)
{
    (void)context;
    return micros_runtime_raw_syscall(
        MICROS_PLATFORM_CONTROL_BLK_FLUSH,
        (uint64_t)device_index,
        0U, 0U, 0U, 0U, 0U,
        MICROS_SYSCALL_ABI_PLATFORM_CONTROL
    ) == MICROS_SYSCALL_ABI_OK;
}

void micros_service_main(void)
{
    static struct vfs_service_runtime runtime;
    static const struct micros_vfs_io io = {
        .client_validate = client_validate,
        .client_copy = client_copy,
        .backend_grant_create = backend_grant_create,
        .backend_grant_revoke = backend_grant_revoke,
        .ramfs_call = ramfs_call,
        .tty_call = tty_call,
        .notify_pm = notify_pm,
        .reply_application = reply_application,
        .vm_authorize_shared = vm_authorize_shared,
        .vm_populate_shared = vm_populate_shared,
        .net_call = net_call,
        .net_refresh_endpoint = net_refresh_endpoint,
        .query_control_plane = query_control_plane,
        .query_net_info = query_net_info,
        .query_net_routes = query_net_routes,
        .query_net_fw = query_net_fw,
        .query_net_conntrack = query_net_conntrack,
        .query_net_wg = query_net_wg,
        .query_net_info_ns = query_net_info_ns,
        .query_net_routes_ns = query_net_routes_ns,
        .query_net_routes6_ns = query_net_routes6_ns,
        .query_net_fw_ns = query_net_fw_ns,
        .query_net_conntrack_ns = query_net_conntrack_ns,
        .query_net_netns = query_net_netns,
        .query_net_nat = query_net_nat,
        .query_net_bridge = query_net_bridge,
        .net_config = net_config,
        .query_perf_snapshot = query_perf_snapshot,
        .query_lockstat = query_lockstat,
        .perf_control = perf_control,
        .drain_perf_samples = drain_perf_samples,
        .query_vm_stats = query_vm_stats,
        .query_vm_maps = query_vm_maps,
        .vm_aslr_ctl = vm_aslr_ctl,
        .vm_swap_ctl = vm_swap_ctl,
        .query_platform_info = query_platform_info,
        .read_hw_entropy = read_hw_entropy,
        .p9_info = p9_info,
        .p9_transact = p9_transact,
        .blk_info = platform_blk_info,
        .blk_transfer = platform_blk_transfer,
        .blk_flush = platform_blk_flush,
#ifdef MICROS_VFS_MFS_ROOT
        .file_exit = file_exit,
        .file_pending = file_pending,
#endif
        .context = &runtime,
    };
    static struct micros_ipc_message message;
    static struct micros_vfs_service_reply_action action;
    static struct micros_ipc_message next;
#if defined(MICROS_BUILD_VFS_SERVICE_TEST)
    enum micros_vfs_trusted_result attach_result;
    micros_endpoint_t application_endpoint;
#endif
    bool configuration_is_valid;

    runtime_clear_bytes(&runtime, sizeof(runtime));
    runtime.sched_endpoint = MICROS_ENDPOINT_NONE;
    runtime.io = &io;

#if defined(MICROS_BUILD_VFS_SERVICE_TEST)
    configuration_is_valid =
        micros_vfs_service_validate_test_configuration(
            &micros_bootstrap_service_config,
            &runtime.endpoints,
            &application_endpoint
        );
#elif defined(MICROS_BUILD_FULL_OS)
    configuration_is_valid = micros_vfs_service_validate_full_os_configuration(
        &micros_bootstrap_service_config, &runtime.endpoints
    );
#elif defined(MICROS_VFS_MFS_ROOT)
    configuration_is_valid = micros_vfs_service_validate_mfs_configuration(
        &micros_bootstrap_service_config, &runtime.endpoints
    );
#elif defined(MICROS_BUILD_NET_TEST)
    configuration_is_valid = micros_vfs_service_validate_net_configuration(
        &micros_bootstrap_service_config, &runtime.endpoints
    );
#else
    configuration_is_valid =
        micros_vfs_service_validate_configuration(
            &micros_bootstrap_service_config,
            &runtime.endpoints
        );
#endif

    if (
        vfs_service_data[0] != MICROS_VFS_SERVICE_DATA_MAGIC
        || !configuration_is_valid
        || micros_vfs_state_initialize(
            &vfs_state,
            runtime.endpoints.self,
            runtime.endpoints.vm,
            runtime.endpoints.pm,
            runtime.endpoints.ramfs,
            runtime.endpoints.tty
        ) != MICROS_VFS_CORE_OK
    ) {
        __builtin_trap();
    }
    vfs_state.net_endpoint = runtime.endpoints.net;
    vfs_state.rs_endpoint = runtime.endpoints.rs;
#ifdef MICROS_VFS_MFS_ROOT
    runtime.mfs = (struct micros_vfs_mfs){
        .io = &io,
        .exchange = micros_runtime_call,
        .endpoint = runtime.endpoints.ramfs,
    };
    runtime.file = (struct micros_vfs_file_pending){0};
    vfs_state.mfs_root = true;
#endif
    if (
        micros_vfs_mount(&vfs_state, &io)
            != MICROS_VFS_CORE_OK
#if defined(MICROS_BUILD_VFS_SERVICE_TEST)
        || micros_vfs_attach_console(
            &vfs_state,
            application_endpoint,
            0,
            &attach_result
        ) != MICROS_VFS_CORE_OK
        || attach_result != MICROS_VFS_TRUSTED_OK
#endif
        || micros_vfs_state_validate(&vfs_state)
            != MICROS_VFS_CORE_OK
        || !send_ready(&runtime.endpoints)
    ) {
        __builtin_trap();
    }

    runtime_clear_bytes(&message, sizeof(message));
    if (
        micros_runtime_receive(
            MICROS_ENDPOINT_ANY,
            &message
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        __builtin_trap();
    }
    for (;;) {
        micros_runtime_result_t result;

#ifdef MICROS_VFS_MFS_ROOT
        if (message.type == MICROS_VFS_MESSAGE_MAP_FILE || message.type == MICROS_VFS_MESSAGE_UNMAP_FILE
            || (message.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION && message.source == runtime.endpoints.vm)) {
            if (!micros_vfs_file_handle(&vfs_state, &runtime.file, &io, vfs_state.client_page, &message, &action)) {
                __builtin_trap();
            }
        } else
#endif
        if (micros_vfs_service_handle_message(
                &vfs_state,
                &message,
                &io,
                &action
            ) != MICROS_VFS_SERVICE_OK
        ) {
            __builtin_trap();
        }
        runtime_clear_bytes(&next, sizeof(next));
        if (action.active) {
            result = micros_runtime_reply_receive(
                action.reply_token,
                &action.message,
                MICROS_ENDPOINT_ANY,
                &next
            );
            if (result == MICROS_SYSCALL_ABI_REPLY_TOKEN) {
                runtime_clear_bytes(&next, sizeof(next));
                result = micros_runtime_receive(
                    MICROS_ENDPOINT_ANY,
                    &next
                );
            }
        } else {
            result = micros_runtime_receive(
                MICROS_ENDPOINT_ANY,
                &next
            );
        }
        if (result != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        message = next;
    }
}

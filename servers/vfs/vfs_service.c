#include "micros/runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/runtime/memory.h"
#include "lib/runtime/raw_syscall.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/ds.h"
#include "micros/mfs.h"
#include "micros/perf.h"
#include "micros/rs.h"
#include "micros/sched.h"
#include "micros/vm_dynamic.h"
#include "servers/vfs/vfs_service_core.h"
#include "servers/vfs/vfs_virtio_periph.h"
#ifdef MICROS_VFS_MFS_ROOT
#include "servers/vfs/vfs_file.h"
#include "servers/vfs/vfs_mfs.h"
#endif

#define VFS_SERVICE_DATA_MAGIC \
    UINT64_C(0x5646535345525643)
enum {
    VFS_SERVICE_DATA_WORDS =
        (4096 - sizeof(struct micros_bootstrap_service_config)) / sizeof(uint64_t),
};

__attribute__((section(".data")))
volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config = {0};

static struct vfs_state vfs_state;
/* Close initialized data before the page-aligned VFS state BSS. */
static volatile uint64_t
    vfs_service_data[VFS_SERVICE_DATA_WORDS] = {
        VFS_SERVICE_DATA_MAGIC,
    };

struct vfs_grant_rebind_entry {
    bool active;
    const void *local;
    size_t length;
    uint32_t permission;
    grant_t orig_grant;
    grant_t live_grant;
};

enum {
    VFS_GRANT_CACHE_CAPACITY = 16,
};

struct vfs_service_runtime {
    struct vfs_service_endpoints endpoints;
    endpoint_t sched_endpoint;
    const struct vfs_io *io;
    bool recovering_mfs;
    bool recovering_tty;
    bool in_mfs_call;
    bool mfs_exchange_stale;
    struct vfs_grant_rebind_entry grant_cache[VFS_GRANT_CACHE_CAPACITY];
#ifdef MICROS_VFS_MFS_ROOT
    struct vfs_mfs mfs;
    struct vfs_file_pending file;
#endif
};

static struct vfs_service_runtime *vfs_active_runtime;

#ifdef MICROS_VFS_MFS_ROOT
static bool vfs_recover_mfs(
    struct vfs_service_runtime *runtime,
    endpoint_t stale_ep
);
#endif
static bool vfs_recover_tty(
    struct vfs_service_runtime *runtime,
    endpoint_t stale_ep,
    endpoint_t observed_source,
    bool resubmit_pending
);

static void grant_cache_record(
    struct vfs_service_runtime *runtime,
    const void *local,
    size_t length,
    uint32_t permission,
    grant_t grant
)
{
    if (runtime == NULL || grant == GRANT_NONE) {
        return;
    }
    for (size_t i = 0U; i < VFS_GRANT_CACHE_CAPACITY; ++i) {
        if (!runtime->grant_cache[i].active) {
            runtime->grant_cache[i] = (struct vfs_grant_rebind_entry){
                .active = true,
                .local = local,
                .length = length,
                .permission = permission,
                .orig_grant = grant,
                .live_grant = grant,
            };
            return;
        }
    }
}

static bool grant_cache_rebind(
    struct vfs_service_runtime *runtime,
    grant_t orig_grant,
    endpoint_t new_endpoint,
    grant_t *new_grant_out
)
{
    if (runtime == NULL || orig_grant == GRANT_NONE || new_grant_out == NULL) {
        return false;
    }
    for (size_t i = 0U; i < VFS_GRANT_CACHE_CAPACITY; ++i) {
        struct vfs_grant_rebind_entry *e = &runtime->grant_cache[i];

        if (e->active && e->orig_grant == orig_grant) {
            grant_t fresh = GRANT_NONE;

            if (e->live_grant != GRANT_NONE) {
                (void)micros_runtime_grant_revoke(e->live_grant);
                e->live_grant = GRANT_NONE;
            }
            if (
                micros_runtime_grant_create(
                    new_endpoint,
                    (uintptr_t)e->local,
                    e->length,
                    e->permission,
                    &fresh
                ) != SYSCALL_ABI_OK
                || fresh == GRANT_NONE
            ) {
                return false;
            }
            e->live_grant = fresh;
            *new_grant_out = fresh;
            return true;
        }
    }
    return false;
}

#ifdef MICROS_VFS_MFS_ROOT
static void runtime_clear_bytes(void *storage, size_t size);
static void runtime_copy_bytes(void *destination, const void *source, size_t size);
static enum vfs_backend_status mfs_drain_async(void *context);

static micros_runtime_result_t vfs_mfs_exchange(
    endpoint_t endpoint,
    struct ipc_message *message
)
{
    micros_runtime_result_t res;

    if (
        vfs_active_runtime != NULL
        && !vfs_active_runtime->recovering_mfs
        && vfs_state.async_mfs_inflight != 0U
    ) {
        if (mfs_drain_async(vfs_active_runtime) != VFS_BACKEND_OK) {
            return SYSCALL_ABI_STATE;
        }
    }
    res = micros_runtime_call(endpoint, message);
    if (
        (res == SYSCALL_ABI_DEAD_ENDPOINT
            || res == SYSCALL_ABI_ENDPOINT_CLOSING)
        && vfs_active_runtime != NULL
    ) {
        vfs_active_runtime->mfs_exchange_stale = true;
    }
    return res;
}

static enum vfs_backend_status mfs_send_async(
    void *context,
    const struct vfs_ramfs_request *request,
    uint32_t async_id
)
{
    struct vfs_service_runtime *runtime = context;
    struct ipc_async_entry entry;
    int64_t submitted;

    if (runtime == NULL || request == NULL || async_id == 0U) {
        return VFS_BACKEND_INVARIANT;
    }
    runtime_clear_bytes(&entry, sizeof(entry));
    if (!vfs_mfs_build_async_io(&runtime->mfs, request, async_id, &entry.message)) {
        return VFS_BACKEND_INVARIANT;
    }
    entry.destination = runtime->endpoints.ramfs;
    entry.flags = IPC_ASYNC_FLAG_VALID;
    submitted = micros_runtime_senda(&entry, 1U);
    if (submitted == 1 && entry.result == SYSCALL_ABI_OK) {
        return VFS_BACKEND_OK;
    }
    if (
        entry.result == SYSCALL_ABI_DEAD_ENDPOINT
        || entry.result == SYSCALL_ABI_ENDPOINT_CLOSING
    ) {
        runtime->mfs_exchange_stale = true;
        if (runtime->endpoints.ds != 0U && !runtime->recovering_mfs) {
            endpoint_t old_ep = runtime->endpoints.ramfs;

            if (vfs_recover_mfs(runtime, old_ep)) {
                struct vfs_ramfs_request retry_req;
                grant_t fresh = GRANT_NONE;

                runtime_copy_bytes(&retry_req, request, sizeof(retry_req));
                if (
                    retry_req.grant != GRANT_NONE
                    && !grant_cache_rebind(
                        runtime, retry_req.grant, runtime->endpoints.ramfs, &fresh
                    )
                ) {
                    return VFS_BACKEND_INVARIANT;
                }
                if (retry_req.grant != GRANT_NONE) {
                    retry_req.grant = fresh;
                }
                runtime_clear_bytes(&entry, sizeof(entry));
                if (!vfs_mfs_build_async_io(&runtime->mfs, &retry_req, async_id, &entry.message)) {
                    return VFS_BACKEND_INVARIANT;
                }
                entry.destination = runtime->endpoints.ramfs;
                entry.flags = IPC_ASYNC_FLAG_VALID;
                submitted = micros_runtime_senda(&entry, 1U);
                if (submitted == 1 && entry.result == SYSCALL_ABI_OK) {
                    return VFS_BACKEND_OK;
                }
            }
        }
    }
    return VFS_BACKEND_INVARIANT;
}

static bool mfs_handle_async_message(
    struct vfs_service_runtime *runtime,
    const struct ipc_message *message,
    struct vfs_service_reply_action *action_out
)
{
    uint32_t async_id = 0U;
    uint32_t req_type = 0U;
    struct vfs_ramfs_response resp;
    struct vfs_result_action core_action;

    runtime_clear_bytes(&resp, sizeof(resp));
    runtime_clear_bytes(&core_action, sizeof(core_action));
    runtime_clear_bytes(action_out, sizeof(*action_out));
    if (
        !vfs_mfs_decode_async_result(
            runtime->endpoints.ramfs,
            message,
            &async_id,
            &req_type,
            &resp
        )
        || vfs_handle_mfs_async_result(
            &vfs_state,
            async_id,
            req_type,
            &resp,
            runtime->io,
            &core_action
        ) != VFS_CORE_OK
    ) {
        return false;
    }
    if (core_action.active) {
        action_out->active = true;
        action_out->reply_token = core_action.reply_token;
        if (vfs_service_build_result(&core_action, &action_out->message) != VFS_SERVICE_OK) {
            return false;
        }
    }
    return true;
}

static enum vfs_backend_status mfs_drain_async(void *context)
{
    struct vfs_service_runtime *runtime = context;

    if (runtime == NULL) {
        return VFS_BACKEND_INVARIANT;
    }
    while (vfs_state.async_mfs_inflight != 0U) {
        struct ipc_message async_msg;
        struct vfs_service_reply_action reply_act;
        micros_runtime_result_t r;

        runtime_clear_bytes(&async_msg, sizeof(async_msg));
        r = micros_runtime_receive(runtime->endpoints.ramfs, &async_msg);
        if (r == SYSCALL_ABI_DEAD_ENDPOINT || r == SYSCALL_ABI_ENDPOINT_CLOSING) {
            (void)vfs_abort_all_mfs_async(&vfs_state, runtime->io);
            runtime->mfs_exchange_stale = true;
            return VFS_BACKEND_OK;
        }
        if (r != SYSCALL_ABI_OK) {
            return VFS_BACKEND_INVARIANT;
        }
        if (!mfs_handle_async_message(runtime, &async_msg, &reply_act)) {
            return VFS_BACKEND_INVARIANT;
        }
        if (reply_act.active) {
            micros_runtime_result_t rep = micros_runtime_reply(
                reply_act.reply_token,
                &reply_act.message
            );
            if (rep != SYSCALL_ABI_OK && rep != SYSCALL_ABI_REPLY_TOKEN) {
                return VFS_BACKEND_INVARIANT;
            }
        }
    }
    return VFS_BACKEND_OK;
}
#endif

#ifdef MICROS_VFS_MFS_ROOT
static bool file_exit(void *context, endpoint_t application)
{
    struct vfs_service_runtime *runtime = context;

    return vfs_file_release_process(&vfs_state, &runtime->file, application);
}

static bool file_pending(void *context, endpoint_t application)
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

static void runtime_copy_bytes(void *destination, const void *source, size_t size)
{
    if (destination != source) {
        (void)micros_runtime_memcpy(destination, source, size);
    }
}

static bool runtime_bytes_are_zero(
    const uint8_t *bytes,
    size_t size
)
{
    while (size >= 8U) {
        if ((bytes[0] | bytes[1] | bytes[2] | bytes[3]
             | bytes[4] | bytes[5] | bytes[6] | bytes[7]) != 0U) {
            return false;
        }
        bytes += 8U;
        size -= 8U;
    }
    while (size != 0U) {
        if (*bytes++ != 0U) {
            return false;
        }
        --size;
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
    const struct vfs_service_endpoints *endpoints
)
{
    struct ipc_message message;

    if (endpoints == NULL) {
        return false;
    }
    runtime_clear_bytes(&message, sizeof(message));
    message.type = BOOTSTRAP_MESSAGE_READY;
    runtime_write_u32_le(
        &message.payload[0],
        BOOTSTRAP_MANIFEST_VERSION
    );
    runtime_write_u32_le(
        &message.payload[4],
        micros_bootstrap_service_config.service_id
    );
    runtime_write_u32_le(
        &message.payload[8],
        BOOTSTRAP_MANIFEST_VERSION
    );
    runtime_write_u32_le(
        &message.payload[16],
        endpoints->self
    );
    if (
        micros_runtime_call(
            endpoints->launcher,
            &message
        ) != SYSCALL_ABI_OK
    ) {
        return false;
    }
    return (
        message.source == endpoints->launcher
        && message.type == BOOTSTRAP_MESSAGE_READY_ACK
        && message.reply_token == 0
        && runtime_read_u32_le(&message.payload[0])
            == BOOTSTRAP_MANIFEST_VERSION
        && runtime_read_u32_le(&message.payload[4])
            == VFS_SERVICE_ID
        && runtime_read_u32_le(&message.payload[8])
            == BOOTSTRAP_MANIFEST_VERSION
        && runtime_read_u32_le(&message.payload[12]) == 0
        && runtime_read_u32_le(&message.payload[16])
            == endpoints->self
        && runtime_bytes_are_zero(
            &message.payload[20],
            sizeof(message.payload) - 20
        )
    );
}

static enum vfs_client_result classify_client_result(
    micros_runtime_result_t result
)
{
    switch (result) {
    case SYSCALL_ABI_OK:
        return VFS_CLIENT_OK;
    case SYSCALL_ABI_ARGUMENT:
    case SYSCALL_ABI_DEAD_ENDPOINT:
    case SYSCALL_ABI_UNAUTHORIZED:
    case SYSCALL_ABI_STATE:
    case SYSCALL_ABI_MEMORY_FAULT:
    case SYSCALL_ABI_STALE_GRANT:
    case SYSCALL_ABI_RANGE:
        return VFS_CLIENT_REJECTED;
    case SYSCALL_ABI_DEADLOCK:
    case SYSCALL_ABI_REPLY_TOKEN:
    case SYSCALL_ABI_REPLY_TOKEN_EXHAUSTED:
    case SYSCALL_ABI_ENDPOINT_CLOSING:
    case SYSCALL_ABI_CAPACITY:
    default:
        return VFS_CLIENT_INVARIANT;
    }
}

static enum vfs_client_result client_validate(
    void *context,
    endpoint_t endpoint,
    grant_t grant,
    uint64_t offset,
    size_t length,
    uint32_t permission
)
{
    (void)context;
    if (
        offset > SIZE_MAX
        || (
            permission != GRANT_PERMISSION_READ
            && permission != GRANT_PERMISSION_WRITE
        )
    ) {
        return VFS_CLIENT_INVARIANT;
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

static enum vfs_client_result client_copy(
    void *context,
    enum vfs_client_direction direction,
    endpoint_t endpoint,
    grant_t grant,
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
        return VFS_CLIENT_INVARIANT;
    }
    if (direction == VFS_CLIENT_FROM_APPLICATION) {
        result = micros_runtime_grant_copy_from(
            endpoint,
            grant,
            (size_t)offset,
            (uintptr_t)local,
            length
        );
    } else if (
        direction == VFS_CLIENT_TO_APPLICATION
    ) {
        result = micros_runtime_grant_copy_to(
            endpoint,
            grant,
            (size_t)offset,
            (uintptr_t)local,
            length
        );
    } else {
        return VFS_CLIENT_INVARIANT;
    }
    return classify_client_result(result);
}

static enum vfs_backend_grant_result backend_grant_create(
    void *context,
    endpoint_t endpoint,
    uint8_t *local,
    size_t length,
    uint32_t permission,
    grant_t *grant
)
{
    struct vfs_service_runtime *runtime = context;
    endpoint_t net_ep = vfs_state.net_endpoint != 0U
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
            permission != GRANT_PERMISSION_READ
            && permission != GRANT_PERMISSION_WRITE
        )
        || (
            endpoint == runtime->endpoints.vm
            && (
                (permission == GRANT_PERMISSION_READ && length > SPAWN_APP_EXECUTABLE_SIZE_MAX)
                || (permission == GRANT_PERMISSION_WRITE && length > VFS_TRANSFER_MAX)
            )
        )
        || (
            endpoint != runtime->endpoints.vm
            && length > VFS_TRANSFER_MAX
        )
    ) {
        return VFS_BACKEND_GRANT_INVARIANT;
    }
    result = micros_runtime_grant_create(
        endpoint,
        (uintptr_t)local,
        length,
        permission,
        grant
    );
    if (
        (result == SYSCALL_ABI_DEAD_ENDPOINT
            || result == SYSCALL_ABI_ENDPOINT_CLOSING)
        && runtime->endpoints.ds != 0U
    ) {
#ifdef MICROS_VFS_MFS_ROOT
        if (endpoint == runtime->endpoints.ramfs && !runtime->recovering_mfs) {
            if (runtime->in_mfs_call) {
                /* Defer MFS recovery to ramfs_call() so multi-grant / multi-step operations
                 * (rename, symlink, multi-component lookup) unwind cleanly and retry atomically. */
                runtime->mfs_exchange_stale = true;
                return VFS_BACKEND_GRANT_INVARIANT;
            }
            if (vfs_recover_mfs(runtime, endpoint)) {
                endpoint = runtime->endpoints.ramfs;
                result = micros_runtime_grant_create(
                    endpoint, (uintptr_t)local, length, permission, grant
                );
            }
        } else
#endif
        if (endpoint == runtime->endpoints.tty && !runtime->recovering_tty) {
            if (vfs_recover_tty(runtime, endpoint, ENDPOINT_NONE, true)) {
                endpoint = runtime->endpoints.tty;
                result = micros_runtime_grant_create(
                    endpoint, (uintptr_t)local, length, permission, grant
                );
            }
        }
    }
    if (result == SYSCALL_ABI_OK) {
        if (*grant == GRANT_NONE) {
            return VFS_BACKEND_GRANT_INVARIANT;
        }
        if (endpoint == runtime->endpoints.ramfs || endpoint == runtime->endpoints.tty) {
            grant_cache_record(runtime, local, length, permission, *grant);
        }
        return VFS_BACKEND_GRANT_OK;
    }
    if (result == SYSCALL_ABI_CAPACITY) {
        return VFS_BACKEND_GRANT_CAPACITY;
    }
    if (
        net_ep != 0U
        && endpoint == net_ep
        && (result == SYSCALL_ABI_DEAD_ENDPOINT
            || result == SYSCALL_ABI_ENDPOINT_CLOSING)
    ) {
        return VFS_BACKEND_GRANT_DEAD_ENDPOINT;
    }
    return VFS_BACKEND_GRANT_INVARIANT;
}

static enum vfs_backend_status backend_grant_revoke(
    void *context,
    grant_t grant
)
{
    struct vfs_service_runtime *runtime = context;
    grant_t target = grant;
    micros_runtime_result_t status;

    if (grant == GRANT_NONE) {
        return VFS_BACKEND_INVARIANT;
    }
    if (runtime != NULL) {
        for (size_t i = 0U; i < VFS_GRANT_CACHE_CAPACITY; ++i) {
            if (runtime->grant_cache[i].active && runtime->grant_cache[i].orig_grant == grant) {
                target = runtime->grant_cache[i].live_grant;
                runtime->grant_cache[i].active = false;
                runtime->grant_cache[i].orig_grant = GRANT_NONE;
                runtime->grant_cache[i].live_grant = GRANT_NONE;
                break;
            }
        }
    }
    if (target == GRANT_NONE) {
        return VFS_BACKEND_OK;
    }
    status = micros_runtime_grant_revoke(target);
    return (status == SYSCALL_ABI_OK || status == SYSCALL_ABI_STALE_GRANT)
        ? VFS_BACKEND_OK
        : VFS_BACKEND_INVARIANT;
}

static enum vfs_backend_status ramfs_call(
    void *context,
    const struct vfs_ramfs_request *request,
    struct vfs_ramfs_response *response
)
{
    struct vfs_service_runtime *runtime = context;
#ifdef MICROS_VFS_MFS_ROOT
    enum vfs_backend_status status;

    if (runtime == NULL || request == NULL || response == NULL) {
        return VFS_BACKEND_INVARIANT;
    }
    if (
        !runtime->recovering_mfs
        && vfs_state.async_mfs_inflight != 0U
        && mfs_drain_async(runtime) != VFS_BACKEND_OK
    ) {
        return VFS_BACKEND_INVARIANT;
    }
    runtime->mfs_exchange_stale = false;
    runtime->in_mfs_call = true;
    status = vfs_mfs_call(&runtime->mfs, request, response);
    runtime->in_mfs_call = false;
    if (
        status != VFS_BACKEND_OK
        && runtime->mfs_exchange_stale
        && runtime->endpoints.ds != 0U
        && !runtime->recovering_mfs
    ) {
        endpoint_t old_ep = runtime->endpoints.ramfs;
        struct vfs_ramfs_request retry_req;

        runtime_copy_bytes(&retry_req, request, sizeof(retry_req));

        runtime->mfs_exchange_stale = false;
        if (!vfs_recover_mfs(runtime, old_ep)) {
            return VFS_BACKEND_INVARIANT;
        }
        if (retry_req.grant != GRANT_NONE) {
            grant_t fresh = GRANT_NONE;

            if (!grant_cache_rebind(runtime, retry_req.grant, runtime->endpoints.ramfs, &fresh)) {
                return VFS_BACKEND_INVARIANT;
            }
            retry_req.grant = fresh;
        }
        runtime->in_mfs_call = true;
        status = vfs_mfs_call(&runtime->mfs, &retry_req, response);
        runtime->in_mfs_call = false;
    }
    return status;
#else
    struct ipc_message message;

    if (
        runtime == NULL
        || request == NULL
        || response == NULL
        || vfs_service_build_ramfs_call(
            request,
            &message
        ) != VFS_SERVICE_OK
        || micros_runtime_call(
            runtime->endpoints.ramfs,
            &message
        ) != SYSCALL_ABI_OK
        || vfs_service_decode_ramfs_result(
            runtime->endpoints.ramfs,
            request,
            &message,
            response
        ) != VFS_SERVICE_OK
    ) {
        return VFS_BACKEND_INVARIANT;
    }
    return VFS_BACKEND_OK;
#endif
}

static enum vfs_backend_status tty_call(
    void *context,
    const struct vfs_tty_request *request,
    struct vfs_tty_response *response
)
{
    struct vfs_service_runtime *runtime = context;
    struct vfs_tty_request active_req;

    if (runtime == NULL || request == NULL || response == NULL) {
        return VFS_BACKEND_INVARIANT;
    }
    runtime_copy_bytes(&active_req, request, sizeof(active_req));
    for (int attempt = 0; attempt < 2; ++attempt) {
        struct ipc_message message;
        micros_runtime_result_t call_res;

        if (vfs_service_build_tty_call(&active_req, &message) != VFS_SERVICE_OK) {
            return VFS_BACKEND_INVARIANT;
        }
        call_res = micros_runtime_call(runtime->endpoints.tty, &message);
        if (
            attempt == 0
            && (call_res == SYSCALL_ABI_DEAD_ENDPOINT
                || call_res == SYSCALL_ABI_ENDPOINT_CLOSING)
            && runtime->endpoints.ds != 0U
            && !runtime->recovering_tty
        ) {
            endpoint_t old_tty = runtime->endpoints.tty;

            if (active_req.operation == VFS_TTY_CANCEL) {
                /* The crashed TTY already dropped the pending op; rotate to the reincarnated
                 * TTY without re-submitting and synthesize OK so VFS cleans up state->pending. */
                if (!vfs_recover_tty(runtime, old_tty, ENDPOINT_NONE, false)) {
                    return VFS_BACKEND_INVARIANT;
                }
                runtime_clear_bytes(response, sizeof(*response));
                response->result = TTY_RESULT_OK;
                response->request_id = active_req.request_id;
                response->transferred_count = 0U;
                return VFS_BACKEND_OK;
            }
            if (!vfs_recover_tty(runtime, old_tty, ENDPOINT_NONE, true)) {
                return VFS_BACKEND_INVARIANT;
            }
            if (active_req.grant != GRANT_NONE) {
                grant_t fresh = GRANT_NONE;

                if (!grant_cache_rebind(runtime, active_req.grant, runtime->endpoints.tty, &fresh)) {
                    return VFS_BACKEND_INVARIANT;
                }
                active_req.grant = fresh;
            }
            continue;
        }
        if (
            call_res != SYSCALL_ABI_OK
            || vfs_service_decode_tty_result(
                runtime->endpoints.tty, &active_req, &message, response
            ) != VFS_SERVICE_OK
        ) {
            return VFS_BACKEND_INVARIANT;
        }
        return VFS_BACKEND_OK;
    }
    return VFS_BACKEND_INVARIANT;
}

static bool notify_pm(void *context, uint64_t events)
{
    const struct vfs_service_runtime *runtime = context;

    if (runtime == NULL || runtime->endpoints.pm == ENDPOINT_NONE || events == 0) {
        return false;
    }
    return micros_runtime_notify(runtime->endpoints.pm, events) == SYSCALL_ABI_OK;
}

static enum vfs_backend_status reply_application(
    void *context, const struct vfs_result_action *result
)
{
    struct ipc_message message;
    micros_runtime_result_t res;

    (void)context;
    if (vfs_service_build_result(result, &message) != VFS_SERVICE_OK) {
        return VFS_BACKEND_INVARIANT;
    }
    res = micros_runtime_reply(result->reply_token, &message);
    return (res == SYSCALL_ABI_OK || res == SYSCALL_ABI_REPLY_TOKEN)
        ? VFS_BACKEND_OK : VFS_BACKEND_INVARIANT;
}

static bool vfs_call_vm_user(
    const struct vfs_service_runtime *runtime,
    struct ipc_message *message,
    int32_t *result_out
)
{
    uint32_t req_type = message->type;
    uint32_t ver;
    uint32_t cmd;

    if (micros_runtime_call(runtime->endpoints.vm, message) != SYSCALL_ABI_OK
        || message->source != runtime->endpoints.vm
        || message->reply_token != 0
        || message->type != VM_MESSAGE_USER_RESULT) {
        return false;
    }
    ver = (uint32_t)message->payload[0] | ((uint32_t)message->payload[1] << 8)
        | ((uint32_t)message->payload[2] << 16) | ((uint32_t)message->payload[3] << 24);
    cmd = (uint32_t)message->payload[4] | ((uint32_t)message->payload[5] << 8)
        | ((uint32_t)message->payload[6] << 16) | ((uint32_t)message->payload[7] << 24);
    if (ver != VM_DYNAMIC_PROTOCOL_VERSION || cmd != req_type) {
        return false;
    }
    *result_out = (int32_t)((uint32_t)message->payload[8] | ((uint32_t)message->payload[9] << 8)
        | ((uint32_t)message->payload[10] << 16) | ((uint32_t)message->payload[11] << 24));
    return true;
}

static bool vm_authorize_shared(
    void *context,
    endpoint_t caller,
    uint64_t backing_key,
    uint32_t max_prot,
    uint32_t auth_flags
)
{
    const struct vfs_service_runtime *runtime = context;
    struct ipc_message message;
    int32_t res = VM_USER_RESULT_STATE;

    runtime_clear_bytes(&message, sizeof(message));
    message.type = VM_MESSAGE_AUTHORIZE_SHARED;
    message.payload[0] = (uint8_t)VM_DYNAMIC_PROTOCOL_VERSION;
    for (size_t i = 0; i < 4; ++i) {
        message.payload[4 + i] = (uint8_t)(caller >> (i * 8));
        message.payload[16 + i] = (uint8_t)(max_prot >> (i * 8));
        message.payload[20 + i] = (uint8_t)(auth_flags >> (i * 8));
    }
    for (size_t i = 0; i < 8; ++i) {
        message.payload[8 + i] = (uint8_t)(backing_key >> (i * 8));
    }
    return vfs_call_vm_user(runtime, &message, &res) && res == VM_USER_RESULT_OK;
}

static bool vm_populate_shared(
    void *context,
    endpoint_t caller,
    uint64_t virtual_address,
    grant_t grant,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t file_page_index,
    int32_t *vm_result
)
{
    const struct vfs_service_runtime *runtime = context;
    struct ipc_message message;

    runtime_clear_bytes(&message, sizeof(message));
    message.type = VM_MESSAGE_POPULATE_PAGE;
    message.payload[0] = (uint8_t)VM_DYNAMIC_PROTOCOL_VERSION;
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

static bool vm_pcache(
    void *context,
    uint32_t op,
    grant_t grant,
    uint32_t slice_desc,
    uint64_t backing_key,
    uint64_t page_index,
    int32_t *vm_result
)
{
    const struct vfs_service_runtime *runtime = context;
    struct ipc_message message;

    runtime_clear_bytes(&message, sizeof(message));
    message.type = VM_MESSAGE_PCACHE;
    message.payload[0] = (uint8_t)VM_DYNAMIC_PROTOCOL_VERSION;
    for (size_t i = 0; i < 4; ++i) {
        message.payload[4 + i] = (uint8_t)(op >> (i * 8));
        message.payload[8 + i] = (uint8_t)(grant >> (i * 8));
        message.payload[12 + i] = (uint8_t)(slice_desc >> (i * 8));
    }
    for (size_t i = 0; i < 8; ++i) {
        message.payload[16 + i] = (uint8_t)(backing_key >> (i * 8));
        message.payload[24 + i] = (uint8_t)(page_index >> (i * 8));
    }
    return vfs_call_vm_user(runtime, &message, vm_result);
}

static bool net_call(void *context, struct ipc_message *message)
{
    struct vfs_service_runtime *runtime = context;
    endpoint_t net_ep = vfs_state.net_endpoint != 0U
        ? vfs_state.net_endpoint
        : (runtime != NULL ? runtime->endpoints.net : 0U);

    if (runtime == NULL || net_ep == 0U || message == NULL) {
        return false;
    }
    runtime->endpoints.net = net_ep;
    return micros_runtime_call(net_ep, message) == SYSCALL_ABI_OK
        && message->source == net_ep
        && message->reply_token == 0U;
}

static _Alignas(2048) uint8_t vfs_cp_scratch[
    RS_SERVICE_CAPACITY * RS_SERVICE_INFO_SIZE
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
    endpoint_t ds_endpoint,
    const char *key,
    size_t key_len,
    uint32_t expected_type,
    uint64_t *value_out,
    bool *responded_out
)
{
    grant_t grant = GRANT_NONE;
    struct ipc_message msg;
    bool responded;
    bool ok;

    if (ds_endpoint == 0U || key_len == 0U || key_len > DS_KEY_MAX || key_len > sizeof(vfs_cp_scratch)) {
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
            GRANT_PERMISSION_READ,
            &grant
        ) != SYSCALL_ABI_OK
    ) {
        return false;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = DS_MESSAGE_RETRIEVE;
    cp_write_u32_le(&msg.payload[0], DS_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], 0U);
    cp_write_u32_le(&msg.payload[8], grant);
    cp_write_u32_le(&msg.payload[12], (uint32_t)key_len);
    cp_write_u32_le(&msg.payload[16], GRANT_NONE);
    cp_write_u32_le(&msg.payload[20], 0U);

    responded = micros_runtime_call(ds_endpoint, &msg) == SYSCALL_ABI_OK
        && msg.source == ds_endpoint
        && msg.type == DS_MESSAGE_RESULT
        && msg.reply_token == 0U
        && cp_read_u32_le(&msg.payload[0]) == DS_PROTOCOL_VERSION
        && cp_read_u32_le(&msg.payload[4]) == DS_MESSAGE_RETRIEVE;
    if (responded && responded_out != NULL) {
        *responded_out = true;
    }
    ok = responded
        && (int32_t)cp_read_u32_le(&msg.payload[8]) == DS_RESULT_OK
        && cp_read_u32_le(&msg.payload[12]) == expected_type;
    if (ok && value_out != NULL) {
        *value_out = cp_read_u64_le(&msg.payload[40]);
    }
    (void)micros_runtime_grant_revoke(grant);
    return ok;
}

static bool cp_rs_query_list_count(endpoint_t rs_endpoint, uint32_t *count_out)
{
    grant_t grant = GRANT_NONE;
    struct ipc_message msg;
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
            GRANT_PERMISSION_WRITE,
            &grant
        ) != SYSCALL_ABI_OK
    ) {
        return false;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = RS_MESSAGE_LIST;
    cp_write_u32_le(&msg.payload[0], RS_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], 0U);
    cp_write_u32_le(&msg.payload[8], grant);
    cp_write_u32_le(&msg.payload[12], (uint32_t)sizeof(vfs_cp_scratch));

    ok = micros_runtime_call(rs_endpoint, &msg) == SYSCALL_ABI_OK
        && msg.source == rs_endpoint
        && msg.type == RS_MESSAGE_RESULT
        && msg.reply_token == 0U
        && cp_read_u32_le(&msg.payload[0]) == RS_PROTOCOL_VERSION
        && cp_read_u32_le(&msg.payload[4]) == RS_MESSAGE_LIST
        && (int32_t)cp_read_u32_le(&msg.payload[8]) == RS_RESULT_OK;
    if (ok && count_out != NULL) {
        *count_out = cp_read_u32_le(&msg.payload[32]);
    }
    (void)micros_runtime_grant_revoke(grant);
    return ok;
}

static bool query_control_plane(
    void *context,
    struct vfs_control_plane_status *out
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
                runtime->endpoints.ds, "service.sched", 13U, DS_TYPE_ENDPOINT,
                &val, &ds_responded
            )) {
            out->sched_online = true;
            out->sched_endpoint = (endpoint_t)val;
        }
        (void)cp_ds_retrieve_scalar(
            runtime->endpoints.ds, "sched.load.samples", 18U, DS_TYPE_U64,
            &out->sched_load_samples, &ds_responded
        );
        (void)cp_ds_retrieve_scalar(
            runtime->endpoints.ds, "sched.load.runnable", 19U, DS_TYPE_U64,
            &out->sched_load_runnable, &ds_responded
        );
        if (cp_ds_retrieve_scalar(
                runtime->endpoints.ds, "service.rs", 10U, DS_TYPE_ENDPOINT,
                &val, &ds_responded
            )) {
            out->rs_endpoint = (endpoint_t)val;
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
            out->rs_service_count = managed <= RS_SERVICE_CAPACITY
                ? managed : RS_SERVICE_CAPACITY;
            out->rs_services = out->rs_service_count > 0U
                ? (const struct rs_service_info *)vfs_cp_scratch : NULL;
        }
    }
    return true;
}

static bool cp_rs_query_service(
    endpoint_t rs_endpoint,
    const char *label,
    size_t label_len,
    uint8_t *state_out,
    endpoint_t *endpoint_out
)
{
    grant_t grant = GRANT_NONE;
    struct ipc_message msg;
    bool ok;

    if (
        rs_endpoint == 0U
        || label == NULL
        || label_len == 0U
        || label_len > RS_LABEL_MAX_LENGTH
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
            GRANT_PERMISSION_READ,
            &grant
        ) != SYSCALL_ABI_OK
        || grant == GRANT_NONE
    ) {
        return false;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = RS_MESSAGE_QUERY;
    cp_write_u32_le(&msg.payload[0], RS_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], 0U);
    cp_write_u32_le(&msg.payload[8], grant);
    cp_write_u32_le(&msg.payload[12], (uint32_t)label_len);

    ok = micros_runtime_call(rs_endpoint, &msg) == SYSCALL_ABI_OK
        && msg.source == rs_endpoint
        && msg.type == RS_MESSAGE_RESULT
        && msg.reply_token == 0U
        && cp_read_u32_le(&msg.payload[0]) == RS_PROTOCOL_VERSION
        && cp_read_u32_le(&msg.payload[4]) == RS_MESSAGE_QUERY
        && (int32_t)cp_read_u32_le(&msg.payload[8]) == RS_RESULT_OK;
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
    return r == SYSCALL_ABI_DEAD_ENDPOINT
        || r == SYSCALL_ABI_ENDPOINT_CLOSING;
}

static endpoint_t resolve_core_endpoint_via_ds_rs(
    const struct vfs_service_runtime *runtime,
    const char *ds_key,
    size_t ds_key_len,
    const char *rs_label,
    size_t rs_label_len,
    endpoint_t stale_ep
)
{
    uint64_t val = 0U;

    if (runtime == NULL || runtime->endpoints.ds == 0U) {
        return ENDPOINT_NONE;
    }
    if (
        cp_ds_retrieve_scalar(
            runtime->endpoints.ds, ds_key, ds_key_len, DS_TYPE_ENDPOINT,
            &val, NULL
        )
        && val != 0U
        && val <= UINT32_MAX
        && (endpoint_t)val != stale_ep
    ) {
        return (endpoint_t)val;
    }
    if (runtime->endpoints.rs == 0U) {
        return (val != 0U && val <= UINT32_MAX && (endpoint_t)val != stale_ep)
            ? (endpoint_t)val
            : ENDPOINT_NONE;
    }
    unsigned stale_running_polls = 0U;

    for (unsigned iter = 0U; iter < 4096U; ++iter) {
        uint8_t rs_state = 0U;
        endpoint_t rs_ep = ENDPOINT_NONE;

        if (!cp_rs_query_service(
                runtime->endpoints.rs, rs_label, rs_label_len, &rs_state, &rs_ep
            )) {
            break;
        }
        if (
            rs_state == RS_STATE_RUNNING
            && rs_ep != 0U
            && rs_ep != ENDPOINT_NONE
            && rs_ep != stale_ep
        ) {
            return rs_ep;
        }
        if (rs_state == RS_STATE_FAILED || rs_state == RS_STATE_STOPPED) {
            return ENDPOINT_NONE;
        }
        if (
            rs_state == RS_STATE_RUNNING
            && rs_ep == stale_ep
            && stale_ep != 0U
            && stale_ep != ENDPOINT_NONE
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
            runtime->endpoints.ds, ds_key, ds_key_len, DS_TYPE_ENDPOINT,
            &val, NULL
        )
        && val != 0U
        && val <= UINT32_MAX
        && (endpoint_t)val != stale_ep
    ) {
        return (endpoint_t)val;
    }
    return ENDPOINT_NONE;
}

#ifdef MICROS_VFS_MFS_ROOT
static bool vfs_recover_mfs(
    struct vfs_service_runtime *runtime,
    endpoint_t stale_ep
)
{
    endpoint_t new_mfs;
    struct ipc_message msg;
    micros_runtime_result_t call_res;
    int32_t mfs_res;

    if (runtime == NULL || runtime->endpoints.ds == 0U || runtime->recovering_mfs) {
        return false;
    }
    runtime->recovering_mfs = true;
    (void)vfs_abort_all_mfs_async(&vfs_state, runtime->io);
    new_mfs = resolve_core_endpoint_via_ds_rs(
        runtime, "service.mfs", 11U, "mfs", 3U, stale_ep
    );
    if (new_mfs == 0U || new_mfs == ENDPOINT_NONE) {
        runtime->recovering_mfs = false;
        return false;
    }

    /* Update all three cached MFS endpoints atomically before remounting. */
    runtime->endpoints.ramfs = new_mfs;
    runtime->mfs.endpoint = new_mfs;
    vfs_state.ramfs_endpoint = new_mfs;

    /* Automatically remount MFS (replaying durable MFS v2 journal while preserving
     * any unlinked-while-open inodes until REOPEN restores their open_refs[]). */
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = MFS_MESSAGE_MOUNT;
    cp_write_u32_le(&msg.payload[0], MFS_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], MFS_MOUNT_REQ_LIVE_RECOVERY);
    call_res = micros_runtime_call(new_mfs, &msg);
    if (
        call_res != SYSCALL_ABI_OK
        || msg.source != new_mfs
        || msg.type != MFS_MESSAGE_RESULT
        || msg.reply_token != 0U
        || cp_read_u32_le(&msg.payload[0]) != MFS_PROTOCOL_VERSION
        || cp_read_u32_le(&msg.payload[4]) != MFS_MESSAGE_MOUNT
    ) {
        runtime->recovering_mfs = false;
        return false;
    }
    mfs_res = (int32_t)cp_read_u32_le(&msg.payload[8]);
    if (mfs_res != MFS_RESULT_OK && mfs_res != MFS_RESULT_BUSY) {
        runtime->recovering_mfs = false;
        return false;
    }

    /* Resynchronize open_refs[] for every active root-MFS vnode held by VFS. */
    bool swap_reopened = false;

    for (size_t i = 0U; i < VFS_VNODE_CAPACITY; ++i) {
        const struct vfs_vnode *v = &vfs_state.vnodes[i];
        uint32_t ino;
        uint32_t gen;
        uint32_t refs;

        if (
            v->state != VFS_VNODE_ACTIVE
            || v->backend_reference_count == 0U
            || v->node == 0U
            || (v->node & VFS_TMPFS_NODE_TAG) != 0U
        ) {
            continue;
        }
        ino = (uint32_t)v->node + 1U;
        gen = (uint32_t)(v->node >> 32);
        if (ino == 0U || gen == 0U
            || (vfs_state.ext2_root ? ino > vfs_state.ext2_inode_count
                                    : ino >= MFS_INODE_CAPACITY)) {
            continue;
        }
        refs = v->backend_reference_count;
        if (vfs_state.swap_active && vfs_state.swap_node == v->node) {
            if (refs < UINT32_MAX) {
                ++refs;
            }
            swap_reopened = true;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = MFS_MESSAGE_REOPEN;
        cp_write_u32_le(&msg.payload[0], MFS_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[8], ino);
        cp_write_u32_le(&msg.payload[12], gen);
        cp_write_u32_le(&msg.payload[16], refs);
        call_res = micros_runtime_call(new_mfs, &msg);
        if (
            call_res != SYSCALL_ABI_OK
            || msg.source != new_mfs
            || msg.type != MFS_MESSAGE_RESULT
            || msg.reply_token != 0U
            || cp_read_u32_le(&msg.payload[0]) != MFS_PROTOCOL_VERSION
            || cp_read_u32_le(&msg.payload[4]) != MFS_MESSAGE_REOPEN
            || (int32_t)cp_read_u32_le(&msg.payload[8]) != MFS_RESULT_OK
        ) {
            runtime->recovering_mfs = false;
            return false;
        }
    }

    /* Resynchronize active swap file reference and pin on root MFS. */
    if (
        vfs_state.swap_active
        && vfs_state.swap_node != 0U
        && (vfs_state.swap_node & VFS_TMPFS_NODE_TAG) == 0U
    ) {
        uint32_t ino = (uint32_t)vfs_state.swap_node + 1U;
        uint32_t gen = (uint32_t)(vfs_state.swap_node >> 32);

        if (ino > 0U && gen != 0U
            && (vfs_state.ext2_root ? ino <= vfs_state.ext2_inode_count
                                    : ino < MFS_INODE_CAPACITY)) {
            if (!swap_reopened) {
                runtime_clear_bytes(&msg, sizeof(msg));
                msg.type = MFS_MESSAGE_REOPEN;
                cp_write_u32_le(&msg.payload[0], MFS_PROTOCOL_VERSION);
                cp_write_u32_le(&msg.payload[8], ino);
                cp_write_u32_le(&msg.payload[12], gen);
                cp_write_u32_le(&msg.payload[16], 1U);
                call_res = micros_runtime_call(new_mfs, &msg);
                if (
                    call_res != SYSCALL_ABI_OK
                    || msg.source != new_mfs
                    || msg.type != MFS_MESSAGE_RESULT
                    || msg.reply_token != 0U
                    || cp_read_u32_le(&msg.payload[0]) != MFS_PROTOCOL_VERSION
                    || cp_read_u32_le(&msg.payload[4]) != MFS_MESSAGE_REOPEN
                    || (int32_t)cp_read_u32_le(&msg.payload[8]) != MFS_RESULT_OK
                ) {
                    runtime->recovering_mfs = false;
                    return false;
                }
            }
            runtime_clear_bytes(&msg, sizeof(msg));
            msg.type = MFS_MESSAGE_REPIN_SWAP;
            cp_write_u32_le(&msg.payload[0], MFS_PROTOCOL_VERSION);
            cp_write_u32_le(&msg.payload[8], ino);
            cp_write_u32_le(&msg.payload[12], gen);
            call_res = micros_runtime_call(new_mfs, &msg);
            if (
                call_res != SYSCALL_ABI_OK
                || msg.source != new_mfs
                || msg.type != MFS_MESSAGE_RESULT
                || msg.reply_token != 0U
                || cp_read_u32_le(&msg.payload[0]) != MFS_PROTOCOL_VERSION
                || cp_read_u32_le(&msg.payload[4]) != MFS_MESSAGE_REPIN_SWAP
                || (int32_t)cp_read_u32_le(&msg.payload[8]) != MFS_RESULT_OK
            ) {
                runtime->recovering_mfs = false;
                return false;
            }
        }
    }

    {
        int32_t drop_res = 0;

        (void)vm_pcache(runtime, VM_PCACHE_OP_DROP_CLEAN, 0U, 0U, 0U, 0U, &drop_res);
    }
    runtime->recovering_mfs = false;
    return true;
}
#endif

static bool vfs_recover_tty(
    struct vfs_service_runtime *runtime,
    endpoint_t stale_ep,
    endpoint_t observed_source,
    bool resubmit_pending
)
{
    endpoint_t new_tty = ENDPOINT_NONE;

    if (runtime == NULL || runtime->recovering_tty) {
        return false;
    }
    runtime->recovering_tty = true;
    if (
        observed_source != 0U
        && observed_source != ENDPOINT_NONE
        && observed_source != stale_ep
    ) {
        new_tty = observed_source;
    } else {
        new_tty = resolve_core_endpoint_via_ds_rs(
            runtime, "service.tty", 11U, "tty", 3U, stale_ep
        );
    }
    if (new_tty == 0U || new_tty == ENDPOINT_NONE) {
        runtime->recovering_tty = false;
        return false;
    }

    runtime->endpoints.tty = new_tty;
    vfs_state.tty_endpoint = new_tty;

    /* Replay cached console termios to the reincarnated TTY. */
    if (vfs_state.console_termios_cached) {
        grant_t g = GRANT_NONE;

        if (
            micros_runtime_grant_create(
                new_tty,
                (uintptr_t)&vfs_state.console_termios,
                sizeof(vfs_state.console_termios),
                GRANT_PERMISSION_READ,
                &g
            ) == SYSCALL_ABI_OK
            && g != GRANT_NONE
        ) {
            struct vfs_tty_request req = {
                .operation = VFS_TTY_SET_TERMIOS,
                .flags = 0U,
                .grant = g,
                .count = sizeof(vfs_state.console_termios),
                .request_id = UINT64_MAX,
            };
            struct ipc_message msg;

            if (vfs_service_build_tty_call(&req, &msg) == VFS_SERVICE_OK) {
                (void)micros_runtime_call(new_tty, &msg);
            }
            (void)micros_runtime_grant_revoke(g);
        }
    }

    /* Replay cached console winsize to the reincarnated TTY. */
    if (vfs_state.console_winsize_cached) {
        struct vfs_tty_request req = {
            .operation = VFS_TTY_SET_WINSIZE,
            .flags = 0U,
            .grant = GRANT_NONE,
            .count = tty_winsize_pack(&vfs_state.console_winsize),
            .request_id = UINT64_MAX,
        };
        struct ipc_message msg;

        if (vfs_service_build_tty_call(&req, &msg) == VFS_SERVICE_OK) {
            (void)micros_runtime_call(new_tty, &msg);
        }
    }

    /* Recover any in-flight pending console read or write against the new TTY. */
    {
        size_t active_tty = vfs_find_active_tty_pending(&vfs_state);

        if (active_tty < VFS_PENDING_OPERATION_CAPACITY) {
            struct vfs_pending_operation *tp = &vfs_state.pending_ops[active_tty];

            if (tp->state == VFS_PENDING_TTY_COMPLETION_NOTICE_DEBT) {
                runtime_clear_bytes(tp, sizeof(*tp));
                (void)vfs_console_pump_queued(&vfs_state, runtime->io);
            } else if (
                resubmit_pending
                && (tp->state == VFS_PENDING_TTY_READ_WAIT_COMPLETION
                    || tp->state == VFS_PENDING_TTY_WRITE_WAIT_COMPLETION)
            ) {
                bool is_read = tp->state == VFS_PENDING_TTY_READ_WAIT_COMPLETION;
                grant_t old_g = tp->tty_grant;
                grant_t fresh_g = GRANT_NONE;
                uint64_t keep_id = tp->request_id != 0U ? tp->request_id : 1U;
                struct vfs_tty_request req;
                struct ipc_message msg;
                struct vfs_tty_response resp = {0};

                if (
                    micros_runtime_grant_create(
                        new_tty,
                        (uintptr_t)vfs_state.tty_page,
                        (size_t)tp->count,
                        is_read ? GRANT_PERMISSION_WRITE : GRANT_PERMISSION_READ,
                        &fresh_g
                    ) != SYSCALL_ABI_OK
                    || fresh_g == GRANT_NONE
                ) {
                    runtime->recovering_tty = false;
                    return false;
                }
                req = (struct vfs_tty_request){
                    .operation = is_read ? VFS_TTY_SUBMIT_READ : VFS_TTY_SUBMIT_WRITE,
                    .flags = 0U,
                    .grant = fresh_g,
                    .count = tp->count,
                    .request_id = keep_id,
                };
                if (
                    vfs_service_build_tty_call(&req, &msg) != VFS_SERVICE_OK
                    || micros_runtime_call(new_tty, &msg) != SYSCALL_ABI_OK
                    || vfs_service_decode_tty_result(new_tty, &req, &msg, &resp)
                        != VFS_SERVICE_OK
                    || resp.result != TTY_RESULT_OK
                ) {
                    (void)micros_runtime_grant_revoke(fresh_g);
                    runtime->recovering_tty = false;
                    return false;
                }
                if (old_g != GRANT_NONE) {
                    (void)backend_grant_revoke(runtime, old_g);
                }
                tp->tty_grant = fresh_g;
                tp->request_id = keep_id;
                grant_cache_record(
                    runtime,
                    vfs_state.tty_page,
                    (size_t)tp->count,
                    is_read ? GRANT_PERMISSION_WRITE : GRANT_PERMISSION_READ,
                    fresh_g
                );
            }
        }
    }

    runtime->recovering_tty = false;
    return true;
}

static bool tty_refresh_endpoint(void *context, endpoint_t observed_source)
{
    struct vfs_service_runtime *runtime = context;

    if (runtime == NULL) {
        return false;
    }
    return vfs_recover_tty(runtime, runtime->endpoints.tty, observed_source, true);
}

static endpoint_t resolve_net_endpoint(
    struct vfs_service_runtime *runtime,
    bool force_refresh,
    endpoint_t stale_ep
)
{
    endpoint_t cur_ep;

    if (runtime == NULL) {
        return ENDPOINT_NONE;
    }
    cur_ep = vfs_state.net_endpoint != 0U
        ? vfs_state.net_endpoint : runtime->endpoints.net;
    if (
        !force_refresh
        && cur_ep != 0U
        && cur_ep != ENDPOINT_NONE
        && cur_ep != stale_ep
    ) {
        runtime->endpoints.net = cur_ep;
        return cur_ep;
    }
    if (runtime->endpoints.ds == 0U) {
        return (cur_ep != 0U && cur_ep != stale_ep) ? cur_ep : ENDPOINT_NONE;
    }
    {
        endpoint_t ep = resolve_core_endpoint_via_ds_rs(
            runtime, "service.net", 11U, "net", 3U, stale_ep
        );

        if (ep != 0U && ep != ENDPOINT_NONE) {
            runtime->endpoints.net = ep;
            return ep;
        }
    }
    return ENDPOINT_NONE;
}

static void sync_vfs_net_endpoint(
    struct vfs_service_runtime *runtime,
    endpoint_t new_ep
)
{
    if (runtime == NULL || new_ep == 0U || new_ep == ENDPOINT_NONE) {
        return;
    }
    runtime->endpoints.net = new_ep;
    if (vfs_state.net_endpoint != new_ep) {
        (void)vfs_handle_net_endpoint_rotated(&vfs_state, new_ep, runtime->io);
    }
}

static endpoint_t net_refresh_endpoint(void *context, bool force_refresh)
{
    struct vfs_service_runtime *runtime = context;
    endpoint_t cur_ep;

    if (runtime == NULL) {
        return ENDPOINT_NONE;
    }
    cur_ep = vfs_state.net_endpoint != 0U
        ? vfs_state.net_endpoint : runtime->endpoints.net;
    if (!force_refresh) {
        uint64_t val = 0U;

        if (
            runtime->endpoints.ds != 0U
            && cp_ds_retrieve_scalar(
                runtime->endpoints.ds, "service.net", 11U, DS_TYPE_ENDPOINT,
                &val, NULL
            )
            && val != 0U
            && val <= UINT32_MAX
        ) {
            runtime->endpoints.net = (endpoint_t)val;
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
    endpoint_t stale_ep = ENDPOINT_NONE;

    if (runtime == NULL || out == NULL || out_len == 0U
        || (runtime->endpoints.net == 0U && vfs_state.net_endpoint == 0U)
        || caller_ns >= NET_NS_MAX) {
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        endpoint_t net_ep = resolve_net_endpoint(runtime, attempt > 0, stale_ep);
        grant_t grant = GRANT_NONE;
        struct ipc_message msg;
        micros_runtime_result_t gres;
        micros_runtime_result_t call_res;
        bool ok;

        if (net_ep == 0U || net_ep == ENDPOINT_NONE) {
            return false;
        }
        sync_vfs_net_endpoint(runtime, net_ep);
        runtime_clear_bytes(out, out_len);
        gres = micros_runtime_grant_create(
            net_ep,
            (uintptr_t)out,
            out_len,
            GRANT_PERMISSION_WRITE,
            &grant
        );
        if (endpoint_err_is_stale(gres)) {
            stale_ep = net_ep;
            continue;
        }
        if (gres != SYSCALL_ABI_OK || grant == GRANT_NONE) {
            return false;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = NET_MESSAGE_INFO;
        cp_write_u32_le(&msg.payload[0], NET_PROTOCOL_VERSION);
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
        ok = call_res == SYSCALL_ABI_OK
            && msg.source == net_ep
            && msg.type == NET_MESSAGE_RESULT
            && msg.reply_token == 0U
            && cp_read_u32_le(&msg.payload[0]) == NET_PROTOCOL_VERSION
            && (int32_t)cp_read_u32_le(&msg.payload[4]) == VFS_RESULT_OK;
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
    struct net_info_snapshot *out
)
{
    return query_net_subinfo(context, NET_INFO_SUBKIND_MAIN, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->socket_count <= NET_SOCKET_CAPACITY
        && out->arp_count <= NET_ARP_SNAP_CAPACITY;
}

static bool query_net_routes(
    void *context,
    struct net_route_snapshot *out
)
{
    return query_net_subinfo(context, NET_INFO_SUBKIND_ROUTES, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->count <= NET_ROUTE_CAPACITY;
}

static bool query_net_fw(
    void *context,
    struct net_fw_snapshot *out
)
{
    return query_net_subinfo(context, NET_INFO_SUBKIND_FW, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->rule_count <= NET_FW_RULE_CAPACITY;
}

static bool query_net_conntrack(
    void *context,
    struct net_conntrack_snapshot *out
)
{
    return query_net_subinfo(context, NET_INFO_SUBKIND_CONNTRACK, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->count <= NET_CONNTRACK_CAPACITY;
}

static bool query_net_wg(
    void *context,
    struct net_wg_snapshot *out
)
{
    return query_net_subinfo(context, NET_INFO_SUBKIND_WG, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->peer_count <= NET_WG_PEER_CAPACITY;
}

static bool query_net_info_ns(
    void *context,
    uint8_t caller_ns,
    struct net_info_snapshot *out
)
{
    return query_net_subinfo_ns(context, NET_INFO_SUBKIND_MAIN, caller_ns, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->socket_count <= NET_SOCKET_CAPACITY
        && out->arp_count <= NET_ARP_SNAP_CAPACITY;
}

static bool query_net_routes_ns(
    void *context,
    uint8_t caller_ns,
    struct net_route_snapshot *out
)
{
    return query_net_subinfo_ns(context, NET_INFO_SUBKIND_ROUTES, caller_ns, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->count <= NET_ROUTE_CAPACITY;
}

static bool query_net_routes6_ns(
    void *context,
    uint8_t caller_ns,
    struct net_route6_snapshot *out
)
{
    return query_net_subinfo_ns(context, NET_INFO_SUBKIND_ROUTES6, caller_ns, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->count <= NET_ROUTE6_CAPACITY;
}

static bool query_net_fw_ns(
    void *context,
    uint8_t caller_ns,
    struct net_fw_snapshot *out
)
{
    return query_net_subinfo_ns(context, NET_INFO_SUBKIND_FW, caller_ns, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->rule_count <= NET_FW_RULE_CAPACITY;
}

static bool query_net_conntrack_ns(
    void *context,
    uint8_t caller_ns,
    struct net_conntrack_snapshot *out
)
{
    return query_net_subinfo_ns(context, NET_INFO_SUBKIND_CONNTRACK, caller_ns, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->count <= NET_CONNTRACK_CAPACITY;
}

static bool query_net_bridge(
    void *context,
    uint8_t caller_ns,
    struct net_bridge_snapshot *out
)
{
    return query_net_subinfo_ns(context, NET_INFO_SUBKIND_BRIDGE, caller_ns, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->bridge_count <= NET_BRIDGE_CAPACITY;
}

static bool query_net_netns(
    void *context,
    uint8_t caller_ns,
    struct net_netns_snapshot *out
)
{
    return query_net_subinfo_ns(context, NET_INFO_SUBKIND_NETNS, caller_ns, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->ns_count <= NET_NS_MAX
        && out->veth_count <= NET_VETH_EP_CAPACITY;
}

static bool query_net_nat(
    void *context,
    uint8_t caller_ns,
    struct net_nat_snapshot *out
)
{
    return query_net_subinfo_ns(context, NET_INFO_SUBKIND_NAT, caller_ns, out, sizeof(*out))
        && out->version == NET_PROTOCOL_VERSION
        && out->dnat_rule_count <= NET_DNAT_RULE_CAPACITY
        && out->entry_count <= NET_NAT_ENTRY_CAPACITY;
}

static enum vfs_result net_config(
    void *context,
    const struct net_config_req *req,
    uint32_t *val_out
)
{
    struct vfs_service_runtime *runtime = context;
    endpoint_t stale_ep = ENDPOINT_NONE;
    bool is_fault;

    if (val_out != NULL) {
        *val_out = 0U;
    }
    if (
        runtime == NULL
        || req == NULL
        || (runtime->endpoints.net == 0U && vfs_state.net_endpoint == 0U)
    ) {
        return VFS_RESULT_NOT_SUPPORTED;
    }
    is_fault = (req->cmd == NET_CFG_INJECT_FAULT);
    for (int attempt = 0; attempt < 2; ++attempt) {
        endpoint_t net_ep = resolve_net_endpoint(
            runtime, is_fault || attempt > 0, stale_ep
        );
        grant_t grant = GRANT_NONE;
        struct ipc_message msg;
        micros_runtime_result_t gres;
        micros_runtime_result_t call_res;
        bool ok;

        if (net_ep == 0U || net_ep == ENDPOINT_NONE) {
            return VFS_RESULT_NOT_SUPPORTED;
        }
        sync_vfs_net_endpoint(runtime, net_ep);
        gres = micros_runtime_grant_create(
            net_ep,
            (uintptr_t)req,
            sizeof(*req),
            GRANT_PERMISSION_READ,
            &grant
        );
        if (endpoint_err_is_stale(gres)) {
            stale_ep = net_ep;
            continue;
        }
        if (gres != SYSCALL_ABI_OK || grant == GRANT_NONE) {
            return VFS_RESULT_GRANT;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = NET_MESSAGE_CONFIG;
        cp_write_u32_le(&msg.payload[0], NET_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], grant);
        cp_write_u32_le(&msg.payload[8], (uint32_t)sizeof(*req));

        call_res = micros_runtime_call(net_ep, &msg);
        (void)micros_runtime_grant_revoke(grant);
        if (endpoint_err_is_stale(call_res)) {
            if (is_fault) {
                endpoint_t new_ep = resolve_net_endpoint(runtime, true, net_ep);

                if (new_ep != 0U && new_ep != ENDPOINT_NONE && new_ep != net_ep) {
                    sync_vfs_net_endpoint(runtime, new_ep);
                } else {
                    (void)vfs_reset_net_sockets(&vfs_state, runtime->io);
                }
                return VFS_RESULT_OK;
            }
            stale_ep = net_ep;
            continue;
        }
        ok = call_res == SYSCALL_ABI_OK
            && msg.source == net_ep
            && msg.type == NET_MESSAGE_RESULT
            && msg.reply_token == 0U
            && cp_read_u32_le(&msg.payload[0]) == NET_PROTOCOL_VERSION;
        if (!ok) {
            return VFS_RESULT_IO;
        }
        if (val_out != NULL) {
            *val_out = cp_read_u32_le(&msg.payload[8]);
        }
        return (enum vfs_result)(int32_t)cp_read_u32_le(&msg.payload[4]);
    }
    return VFS_RESULT_IO;
}

static bool sched_err_is_stale(micros_runtime_result_t r)
{
    return endpoint_err_is_stale(r);
}

static endpoint_t resolve_sched_endpoint(
    struct vfs_service_runtime *runtime,
    bool force_refresh,
    endpoint_t stale_ep
)
{
    if (runtime == NULL || runtime->endpoints.ds == 0U) {
        return ENDPOINT_NONE;
    }
    if (
        !force_refresh
        && runtime->sched_endpoint != 0U
        && runtime->sched_endpoint != ENDPOINT_NONE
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
    struct perf_snapshot *out
)
{
    struct vfs_service_runtime *runtime = context;

    endpoint_t stale_ep = ENDPOINT_NONE;

    if (runtime == NULL || out == NULL) {
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        endpoint_t sched = resolve_sched_endpoint(runtime, attempt > 0, stale_ep);
        grant_t grant = GRANT_NONE;
        struct ipc_message msg;
        micros_runtime_result_t call_res;

        if (sched == ENDPOINT_NONE) {
            return false;
        }
        runtime_clear_bytes(out, sizeof(*out));
        micros_runtime_result_t gres = micros_runtime_grant_create(
            sched, (uintptr_t)out, sizeof(*out),
            GRANT_PERMISSION_WRITE, &grant
        );

        if (sched_err_is_stale(gres)) {
            runtime->sched_endpoint = ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        if (gres != SYSCALL_ABI_OK || grant == GRANT_NONE) {
            return false;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = SCHED_MESSAGE_PERF_QUERY;
        cp_write_u32_le(&msg.payload[0], SCHED_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], 0U);
        cp_write_u32_le(&msg.payload[8], grant);
        cp_write_u32_le(&msg.payload[12], (uint32_t)sizeof(*out));
        call_res = micros_runtime_call(sched, &msg);
        (void)micros_runtime_grant_revoke(grant);
        if (sched_err_is_stale(call_res)) {
            runtime->sched_endpoint = ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        return call_res == SYSCALL_ABI_OK
            && msg.source == sched
            && msg.type == SCHED_MESSAGE_RESULT
            && msg.reply_token == 0U
            && cp_read_u32_le(&msg.payload[0]) == SCHED_PROTOCOL_VERSION
            && cp_read_u32_le(&msg.payload[4]) == SCHED_MESSAGE_PERF_QUERY
            && (int32_t)cp_read_u32_le(&msg.payload[8]) == SCHED_RESULT_OK
            && out->version == PERF_VERSION
            && out->size == PERF_SNAPSHOT_SIZE;
    }
    return false;
}

static bool query_lockstat(
    void *context,
    struct lockstat_snapshot *out
)
{
    struct vfs_service_runtime *runtime = context;

    endpoint_t stale_ep = ENDPOINT_NONE;

    if (runtime == NULL || out == NULL) {
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        endpoint_t sched = resolve_sched_endpoint(runtime, attempt > 0, stale_ep);
        struct ipc_message msg;
        grant_t grant = GRANT_NONE;
        micros_runtime_result_t call_res;

        if (sched == ENDPOINT_NONE) {
            return false;
        }
        micros_runtime_result_t gres = micros_runtime_grant_create(
            sched, (uintptr_t)out, sizeof(*out),
            GRANT_PERMISSION_WRITE, &grant
        );

        if (sched_err_is_stale(gres)) {
            runtime->sched_endpoint = ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        if (gres != SYSCALL_ABI_OK || grant == GRANT_NONE) {
            return false;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = SCHED_MESSAGE_LOCKSTAT;
        cp_write_u32_le(&msg.payload[0], SCHED_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], 0U);
        cp_write_u32_le(&msg.payload[8], grant);
        cp_write_u32_le(&msg.payload[12], (uint32_t)sizeof(*out));
        call_res = micros_runtime_call(sched, &msg);
        (void)micros_runtime_grant_revoke(grant);
        if (sched_err_is_stale(call_res)) {
            runtime->sched_endpoint = ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        return call_res == SYSCALL_ABI_OK
            && msg.source == sched
            && msg.type == SCHED_MESSAGE_RESULT
            && msg.reply_token == 0U
            && cp_read_u32_le(&msg.payload[0]) == SCHED_PROTOCOL_VERSION
            && cp_read_u32_le(&msg.payload[4]) == SCHED_MESSAGE_LOCKSTAT
            && (int32_t)cp_read_u32_le(&msg.payload[8]) == SCHED_RESULT_OK
            && out->version == LOCKSTAT_VERSION
            && out->size == sizeof(*out);
    }
    return false;
}

static enum vfs_result perf_control(
    void *context,
    const struct perf_control_req *req
)
{
    struct vfs_service_runtime *runtime = context;
    endpoint_t stale_ep = ENDPOINT_NONE;
    bool is_fault;

    if (runtime == NULL || req == NULL) {
        return VFS_RESULT_MALFORMED;
    }
    is_fault = (req->op == PERF_CTL_INJECT_FAULT);
    for (int attempt = 0; attempt < 2; ++attempt) {
        endpoint_t sched = resolve_sched_endpoint(
            runtime, is_fault || attempt > 0, stale_ep
        );
        struct ipc_message msg;
        micros_runtime_result_t call_res;

        if (sched == ENDPOINT_NONE) {
            return VFS_RESULT_NOT_SUPPORTED;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = SCHED_MESSAGE_PERF_CONTROL;
        cp_write_u32_le(&msg.payload[0], SCHED_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], req->op);
        cp_write_u32_le(&msg.payload[8], req->period_ticks);
        cp_write_u32_le(&msg.payload[12], req->flags);
        cp_write_u32_le(&msg.payload[16], req->target_endpoint);
        call_res = micros_runtime_call(sched, &msg);
        if (sched_err_is_stale(call_res)) {
            runtime->sched_endpoint = ENDPOINT_NONE;
            if (is_fault) {
                (void)resolve_sched_endpoint(runtime, true, sched);
                return VFS_RESULT_OK;
            }
            stale_ep = sched;
            continue;
        }
        if (
            call_res != SYSCALL_ABI_OK
            || msg.source != sched
            || msg.type != SCHED_MESSAGE_RESULT
            || msg.reply_token != 0U
            || cp_read_u32_le(&msg.payload[0]) != SCHED_PROTOCOL_VERSION
            || cp_read_u32_le(&msg.payload[4]) != SCHED_MESSAGE_PERF_CONTROL
        ) {
            return VFS_RESULT_IO;
        }
        int32_t sres = (int32_t)cp_read_u32_le(&msg.payload[8]);

        if (sres == SCHED_RESULT_OK) {
            return VFS_RESULT_OK;
        }
        if (sres == SCHED_RESULT_MALFORMED) {
            return VFS_RESULT_MALFORMED;
        }
        return VFS_RESULT_STATE;
    }
    return VFS_RESULT_NOT_SUPPORTED;
}

static bool drain_perf_samples(
    void *context,
    uint32_t max_samples,
    struct perf_sample_batch *out
)
{
    struct vfs_service_runtime *runtime = context;

    endpoint_t stale_ep = ENDPOINT_NONE;

    if (
        runtime == NULL
        || out == NULL
        || max_samples == 0U
        || max_samples > PERF_DRAIN_MAX
    ) {
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        endpoint_t sched = resolve_sched_endpoint(runtime, attempt > 0, stale_ep);
        grant_t grant = GRANT_NONE;
        struct ipc_message msg;
        micros_runtime_result_t call_res;

        if (sched == ENDPOINT_NONE) {
            return false;
        }
        runtime_clear_bytes(out, sizeof(*out));
        micros_runtime_result_t gres = micros_runtime_grant_create(
            sched, (uintptr_t)out, sizeof(*out),
            GRANT_PERMISSION_WRITE, &grant
        );

        if (sched_err_is_stale(gres)) {
            runtime->sched_endpoint = ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        if (gres != SYSCALL_ABI_OK || grant == GRANT_NONE) {
            return false;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = SCHED_MESSAGE_PERF_DRAIN;
        cp_write_u32_le(&msg.payload[0], SCHED_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], max_samples);
        cp_write_u32_le(&msg.payload[8], grant);
        cp_write_u32_le(&msg.payload[12], (uint32_t)sizeof(*out));
        call_res = micros_runtime_call(sched, &msg);
        (void)micros_runtime_grant_revoke(grant);
        if (sched_err_is_stale(call_res)) {
            runtime->sched_endpoint = ENDPOINT_NONE;
            stale_ep = sched;
            continue;
        }
        return call_res == SYSCALL_ABI_OK
            && msg.source == sched
            && msg.type == SCHED_MESSAGE_RESULT
            && msg.reply_token == 0U
            && cp_read_u32_le(&msg.payload[0]) == SCHED_PROTOCOL_VERSION
            && cp_read_u32_le(&msg.payload[4]) == SCHED_MESSAGE_PERF_DRAIN
            && (int32_t)cp_read_u32_le(&msg.payload[8]) == SCHED_RESULT_OK
            && out->version == PERF_VERSION
            && out->size == PERF_SAMPLE_BATCH_SIZE
            && out->count <= PERF_DRAIN_MAX;
    }
    return false;
}

static bool query_vm_stats(
    void *context,
    struct vm_stats_snapshot *out
)
{
    const struct vfs_service_runtime *runtime = context;
    grant_t grant = GRANT_NONE;
    struct ipc_message msg;
    int32_t res = VM_USER_RESULT_STATE;

    if (
        runtime == NULL
        || out == NULL
        || runtime->endpoints.vm == 0U
        || runtime->endpoints.vm == ENDPOINT_NONE
    ) {
        return false;
    }
    runtime_clear_bytes(out, sizeof(*out));
    if (
        micros_runtime_grant_create(
            runtime->endpoints.vm, (uintptr_t)out, sizeof(*out),
            GRANT_PERMISSION_WRITE, &grant
        ) != SYSCALL_ABI_OK
        || grant == GRANT_NONE
    ) {
        return false;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = VM_MESSAGE_QUERY_STATS;
    cp_write_u32_le(&msg.payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], grant);
    cp_write_u32_le(&msg.payload[8], (uint32_t)sizeof(*out));
    bool ok = vfs_call_vm_user(runtime, &msg, &res)
        && res == VM_USER_RESULT_OK
        && out->version == VM_STATS_VERSION
        && out->size == VM_STATS_SNAPSHOT_SIZE;

    (void)micros_runtime_grant_revoke(grant);
    return ok;
}

static bool query_vm_maps(
    void *context,
    endpoint_t target,
    struct vm_maps_snapshot *out
)
{
    const struct vfs_service_runtime *runtime = context;
    grant_t grant = GRANT_NONE;
    struct ipc_message msg;
    int32_t res = VM_USER_RESULT_STATE;

    if (
        runtime == NULL
        || out == NULL
        || target == ENDPOINT_NONE
        || target == ENDPOINT_ANY
        || runtime->endpoints.vm == 0U
        || runtime->endpoints.vm == ENDPOINT_NONE
    ) {
        return false;
    }
    runtime_clear_bytes(out, sizeof(*out));
    if (
        micros_runtime_grant_create(
            runtime->endpoints.vm, (uintptr_t)out, sizeof(*out),
            GRANT_PERMISSION_WRITE, &grant
        ) != SYSCALL_ABI_OK
        || grant == GRANT_NONE
    ) {
        return false;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = VM_MESSAGE_QUERY_MAPS;
    cp_write_u32_le(&msg.payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], target);
    cp_write_u32_le(&msg.payload[8], grant);
    cp_write_u32_le(&msg.payload[12], (uint32_t)sizeof(*out));
    bool ok = vfs_call_vm_user(runtime, &msg, &res)
        && res == VM_USER_RESULT_OK
        && out->version == VM_MAPS_VERSION
        && out->size == VM_MAPS_SNAPSHOT_SIZE
        && out->entry_count <= VM_MAPS_MAX_ENTRIES;

    (void)micros_runtime_grant_revoke(grant);
    return ok;
}

static enum vfs_result vm_aslr_ctl(
    void *context,
    uint32_t op,
    uint32_t mode,
    uint32_t *mode_out
)
{
    const struct vfs_service_runtime *runtime = context;
    struct ipc_message msg;
    int32_t res = VM_USER_RESULT_STATE;

    if (
        runtime == NULL
        || runtime->endpoints.vm == 0U
        || runtime->endpoints.vm == ENDPOINT_NONE
    ) {
        return VFS_RESULT_NOT_SUPPORTED;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    msg.type = VM_MESSAGE_ASLR_CTL;
    cp_write_u32_le(&msg.payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
    cp_write_u32_le(&msg.payload[4], op);
    cp_write_u32_le(&msg.payload[8], mode);
    if (!vfs_call_vm_user(runtime, &msg, &res)) {
        return VFS_RESULT_IO;
    }
    if (res == VM_USER_RESULT_RANGE || res == VM_USER_RESULT_MALFORMED) {
        return VFS_RESULT_MALFORMED;
    }
    if (res != VM_USER_RESULT_OK) {
        return VFS_RESULT_ACCESS;
    }
    if (mode_out != NULL) {
        *mode_out = cp_read_u32_le(&msg.payload[16]);
    }
    return VFS_RESULT_OK;
}

static enum vfs_result vm_swap_ctl(
    void *context,
    uint32_t op,
    const struct vm_swap_chunk_desc *chunk,
    uint32_t arg,
    uint32_t *val_out
)
{
    const struct vfs_service_runtime *runtime = context;
    struct ipc_message msg;
    int32_t res = VM_USER_RESULT_STATE;
    grant_t grant = GRANT_NONE;

    if (
        runtime == NULL
        || runtime->endpoints.vm == 0U
        || runtime->endpoints.vm == ENDPOINT_NONE
    ) {
        return VFS_RESULT_NOT_SUPPORTED;
    }
    runtime_clear_bytes(&msg, sizeof(msg));
    if (op == VM_SWAP_CTL_LOAD_CHUNK) {
        uint32_t byte_len;

        if (
            chunk == NULL
            || chunk->disk_blocks == NULL
            || chunk->slot_count == 0U
            || chunk->slot_count > VM_SWAP_CHUNK_MAX_SLOTS
        ) {
            return VFS_RESULT_MALFORMED;
        }
        byte_len = chunk->slot_count * 4U;
        if (
            micros_runtime_grant_create(
                runtime->endpoints.vm, (uintptr_t)chunk->disk_blocks, byte_len,
                GRANT_PERMISSION_READ, &grant
            ) != SYSCALL_ABI_OK
        ) {
            return VFS_RESULT_NO_SPACE;
        }
        msg.type = VM_MESSAGE_SWAP_CTL;
        cp_write_u32_le(&msg.payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], op);
        cp_write_u32_le(&msg.payload[8], grant);
        cp_write_u32_le(&msg.payload[12], byte_len);
        cp_write_u32_le(&msg.payload[16], chunk->start_slot);
        cp_write_u32_le(&msg.payload[20], chunk->total_slots);
    } else {
        msg.type = VM_MESSAGE_SWAP_CTL;
        cp_write_u32_le(&msg.payload[0], VM_DYNAMIC_PROTOCOL_VERSION);
        cp_write_u32_le(&msg.payload[4], op);
        cp_write_u32_le(&msg.payload[8], arg);
        cp_write_u32_le(&msg.payload[12], 0U);
    }
    bool ok = vfs_call_vm_user(runtime, &msg, &res);
    if (grant != GRANT_NONE) {
        (void)micros_runtime_grant_revoke(grant);
    }
    if (!ok) {
        return VFS_RESULT_IO;
    }
    switch (res) {
    case VM_USER_RESULT_OK:
        if (val_out != NULL) {
            *val_out = cp_read_u32_le(&msg.payload[16]);
        }
        return VFS_RESULT_OK;
    case VM_USER_RESULT_EXISTS:
        return VFS_RESULT_BUSY;
    case VM_USER_RESULT_NO_SPACE:
        return VFS_RESULT_NO_SPACE;
    case VM_USER_RESULT_RANGE:
    case VM_USER_RESULT_MALFORMED:
    case VM_USER_RESULT_NOT_MAPPED:
        return VFS_RESULT_MALFORMED;
    default:
        return VFS_RESULT_IO;
    }
}

static bool query_platform_info(
    void *context,
    struct platform_snapshot *out
)
{
    (void)context;
    if (out == NULL) {
        return false;
    }
    runtime_clear_bytes(out, sizeof(*out));
    if (
        micros_runtime_raw_syscall(
            PLATFORM_CONTROL_QUERY_INFO,
            (uintptr_t)out,
            0U, 0U, 0U, 0U, 0U,
            SYSCALL_ABI_PLATFORM_CONTROL
        ) != SYSCALL_ABI_OK
        || out->version != PLATFORM_SNAPSHOT_VERSION
        || out->size != sizeof(*out)
    ) {
        return false;
    }
    vfs_periph_overlay_platform_snapshot(out);
    return true;
}

static bool read_hw_entropy(
    void *context,
    uint8_t *buf,
    size_t len
)
{
    (void)context;
    return vfs_periph_read_hw_entropy(buf, len);
}

#if MICROS_VFS_BUILTIN_SECONDARY_FS
static bool p9_info(
    void *context,
    uint32_t device_index,
    struct p9_device_info *out
)
{
    (void)context;
    return vfs_periph_p9_info(device_index, out);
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
    return vfs_periph_p9_transact(device_index, tx, tx_len, rx, rx_cap, rx_len_out);
}
#endif

static bool platform_blk_info(
    void *context,
    uint32_t device_index,
    struct platform_blk_info *out
)
{
    (void)context;
#ifdef MICROS_VFS_MFS_ROOT
    vfs_periph_set_primary_blk_present(true);
#else
    vfs_periph_set_primary_blk_present(false);
#endif
    return vfs_periph_blk_info(device_index, out);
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
    return vfs_periph_blk_transfer(device_index, direction, lba, sector_count, buf);
}

static bool platform_blk_flush(
    void *context,
    uint32_t device_index
)
{
    (void)context;
    return vfs_periph_blk_flush(device_index);
}

static bool rng_driver_op(
    void *context,
    uint32_t op,
    endpoint_t caller_ep,
    uint8_t *buf,
    size_t len,
    uint32_t *need_out
)
{
    struct vfs_service_runtime *runtime = context;
    uint64_t ds_val = 0U;

    if (op == VFS_RNG_DRV_DETACH) {
        vfs_periph_rng_driver_detach(caller_ep);
        return true;
    }
    if (runtime == NULL || runtime->endpoints.ds == 0U || caller_ep == ENDPOINT_NONE) {
        return false;
    }
    /* Authorize strictly against RS-published DS "service.rng" endpoint. */
    if (
        !cp_ds_retrieve_scalar(
            runtime->endpoints.ds,
            "service.rng",
            11U,
            DS_TYPE_ENDPOINT,
            &ds_val,
            NULL
        )
        || ds_val == 0U
        || ds_val > UINT32_MAX
        || (endpoint_t)ds_val != caller_ep
    ) {
        return false;
    }
    if (op == VFS_RNG_DRV_AUTH) {
        return true;
    }
    if (op == VFS_RNG_DRV_FEED) {
        return vfs_periph_rng_driver_feed(caller_ep, buf, len);
    }
    if (op == VFS_RNG_DRV_NEED) {
        if (need_out == NULL) {
            return false;
        }
        *need_out = vfs_periph_rng_driver_need(caller_ep);
        return true;
    }
    return false;
}

static enum vfs_result service_ctl(void *context, uint32_t target)
{
    struct vfs_service_runtime *runtime = context;

    if (runtime == NULL || runtime->endpoints.rs == 0U || runtime->endpoints.ds == 0U) {
        return VFS_RESULT_NOT_SUPPORTED;
    }
    if (target == VFS_SVC_CTL_CRASH_NET) {
        struct net_config_req req;

        runtime_clear_bytes(&req, sizeof(req));
        req.version = NET_PROTOCOL_VERSION;
        req.cmd = NET_CFG_INJECT_FAULT;
        return net_config(runtime, &req, NULL);
    }
    if (target == VFS_SVC_CTL_CRASH_SCHED) {
        struct perf_control_req req;

        runtime_clear_bytes(&req, sizeof(req));
        req.op = PERF_CTL_INJECT_FAULT;
        return perf_control(runtime, &req);
    }
    if (target == VFS_SVC_CTL_CRASH_TTY) {
        endpoint_t old_tty = runtime->endpoints.tty;
        struct ipc_message msg;
        micros_runtime_result_t call_res;

        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = TTY_MESSAGE_INJECT_FAULT;
        cp_write_u32_le(&msg.payload[0], TTY_PROTOCOL_VERSION);
        call_res = micros_runtime_call(old_tty, &msg);
        if (!endpoint_err_is_stale(call_res)) {
            return VFS_RESULT_IO;
        }
        return vfs_recover_tty(runtime, old_tty, ENDPOINT_NONE, true)
            ? VFS_RESULT_OK : VFS_RESULT_IO;
    }
#ifdef MICROS_VFS_MFS_ROOT
    if (target == VFS_SVC_CTL_CRASH_MFS) {
        endpoint_t old_mfs = runtime->endpoints.ramfs;
        struct ipc_message msg;
        micros_runtime_result_t call_res;

        if (mfs_drain_async(runtime) != VFS_BACKEND_OK) {
            return VFS_RESULT_IO;
        }
        runtime_clear_bytes(&msg, sizeof(msg));
        msg.type = MFS_MESSAGE_INJECT_FAULT;
        cp_write_u32_le(&msg.payload[0], MFS_PROTOCOL_VERSION);
        call_res = micros_runtime_call(old_mfs, &msg);
        if (!endpoint_err_is_stale(call_res)) {
            return VFS_RESULT_IO;
        }
        return vfs_recover_mfs(runtime, old_mfs)
            ? VFS_RESULT_OK : VFS_RESULT_IO;
    }
    if (target == VFS_SVC_CTL_CRASH_BLK) {
        if (mfs_drain_async(runtime) != VFS_BACKEND_OK) {
            return VFS_RESULT_IO;
        }
        for (int attempt = 0; attempt < 2; ++attempt) {
            endpoint_t mfs_ep = runtime->endpoints.ramfs;
            struct ipc_message msg;
            micros_runtime_result_t call_res;

            runtime_clear_bytes(&msg, sizeof(msg));
            msg.type = MFS_MESSAGE_INJECT_BLK_FAULT;
            cp_write_u32_le(&msg.payload[0], MFS_PROTOCOL_VERSION);
            call_res = micros_runtime_call(mfs_ep, &msg);
            if (attempt == 0 && endpoint_err_is_stale(call_res)) {
                if (vfs_recover_mfs(runtime, mfs_ep)) {
                    continue;
                }
                return VFS_RESULT_IO;
            }
            if (
                call_res == SYSCALL_ABI_OK
                && msg.source == mfs_ep
                && msg.type == MFS_MESSAGE_RESULT
                && msg.reply_token == 0U
                && cp_read_u32_le(&msg.payload[0]) == MFS_PROTOCOL_VERSION
                && cp_read_u32_le(&msg.payload[4]) == MFS_MESSAGE_INJECT_BLK_FAULT
                && (int32_t)cp_read_u32_le(&msg.payload[8]) == MFS_RESULT_OK
            ) {
                return VFS_RESULT_OK;
            }
            return VFS_RESULT_IO;
        }
        return VFS_RESULT_IO;
    }
#endif
    return VFS_RESULT_NOT_SUPPORTED;
}

void micros_service_main(void)
{
    static struct vfs_service_runtime runtime;
    static const struct vfs_io io_template = {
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
        .vm_pcache = vm_pcache,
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
#if MICROS_VFS_BUILTIN_SECONDARY_FS
        .p9_info = p9_info,
        .p9_transact = p9_transact,
#endif
        .blk_info = platform_blk_info,
        .blk_transfer = platform_blk_transfer,
        .blk_flush = platform_blk_flush,
        .rng_driver_op = rng_driver_op,
        .tty_refresh_endpoint = tty_refresh_endpoint,
        .service_ctl = service_ctl,
#ifdef MICROS_VFS_MFS_ROOT
        .file_exit = file_exit,
        .file_pending = file_pending,
#endif
        .context = &runtime,
    };
    static struct vfs_io io;
    static struct ipc_message message;
    static struct vfs_service_reply_action action;
    static struct ipc_message next;
#if defined(MICROS_BUILD_VFS_SERVICE_TEST)
    enum vfs_trusted_result attach_result;
    endpoint_t application_endpoint;
#endif
    bool configuration_is_valid;

    runtime_clear_bytes(&runtime, sizeof(runtime));
    runtime_copy_bytes(&io, &io_template, sizeof(io));
    vfs_active_runtime = &runtime;
    runtime.sched_endpoint = ENDPOINT_NONE;
    runtime.io = &io;

#if defined(MICROS_BUILD_VFS_SERVICE_TEST)
    configuration_is_valid =
        vfs_service_validate_test_configuration(
            &micros_bootstrap_service_config,
            &runtime.endpoints,
            &application_endpoint
        );
#elif defined(MICROS_BUILD_FULL_OS)
    configuration_is_valid = vfs_service_validate_full_os_configuration(
        &micros_bootstrap_service_config, &runtime.endpoints
    );
#elif defined(MICROS_VFS_MFS_ROOT)
    configuration_is_valid = vfs_service_validate_mfs_configuration(
        &micros_bootstrap_service_config, &runtime.endpoints
    );
#elif defined(MICROS_BUILD_NET_TEST)
    configuration_is_valid = vfs_service_validate_net_configuration(
        &micros_bootstrap_service_config, &runtime.endpoints
    );
#else
    configuration_is_valid =
        vfs_service_validate_configuration(
            &micros_bootstrap_service_config,
            &runtime.endpoints
        );
#endif

    if (
        vfs_service_data[0] != VFS_SERVICE_DATA_MAGIC
        || !configuration_is_valid
        || vfs_state_initialize(
            &vfs_state,
            runtime.endpoints.self,
            runtime.endpoints.vm,
            runtime.endpoints.pm,
            runtime.endpoints.ramfs,
            runtime.endpoints.tty
        ) != VFS_CORE_OK
    ) {
        __builtin_trap();
    }
    vfs_state.net_endpoint = runtime.endpoints.net;
    vfs_state.rs_endpoint = runtime.endpoints.rs;
#ifdef MICROS_VFS_MFS_ROOT
    {
        struct ipc_async_status async_st;

        runtime_clear_bytes(&async_st, sizeof(async_st));
        if (micros_runtime_senda_status(&async_st) == SYSCALL_ABI_OK) {
            io.mfs_send_async = mfs_send_async;
            io.mfs_drain_async = mfs_drain_async;
        }
    }
    runtime.mfs.io = &io;
    runtime.mfs.exchange = vfs_mfs_exchange;
    runtime.mfs.endpoint = runtime.endpoints.ramfs;
    runtime_clear_bytes(&runtime.file, sizeof(runtime.file));
    vfs_state.mfs_root = true;
#endif
    vfs_periph_probe_early();
    if (
        vfs_mount(&vfs_state, &io)
            != VFS_CORE_OK
#if defined(MICROS_BUILD_VFS_SERVICE_TEST)
        || vfs_attach_console(
            &vfs_state,
            application_endpoint,
            0,
            &attach_result
        ) != VFS_CORE_OK
        || attach_result != VFS_TRUSTED_OK
#endif
        || !send_ready(&runtime.endpoints)
    ) {
        __builtin_trap();
    }

    runtime_clear_bytes(&message, sizeof(message));
    if (
        micros_runtime_receive(
            ENDPOINT_ANY,
            &message
        ) != SYSCALL_ABI_OK
    ) {
        __builtin_trap();
    }
    for (;;) {
        micros_runtime_result_t result;

#ifdef MICROS_VFS_MFS_ROOT
        if (
            message.type == MFS_MESSAGE_ASYNC_RESULT
            && message.source == runtime.endpoints.ramfs
            && message.reply_token == 0U
        ) {
            if (!mfs_handle_async_message(&runtime, &message, &action)) {
                __builtin_trap();
            }
        } else if (message.type == VFS_MESSAGE_MAP_FILE || message.type == VFS_MESSAGE_UNMAP_FILE
            || (message.type == IPC_TYPE_KERNEL_NOTIFICATION && message.source == runtime.endpoints.vm)) {
            if (
                vfs_state.async_mfs_inflight != 0U
                && mfs_drain_async(&runtime) != VFS_BACKEND_OK
            ) {
                __builtin_trap();
            }
            if (!vfs_file_handle(&vfs_state, &runtime.file, &io, vfs_state.client_page, &message, &action)) {
                __builtin_trap();
            }
        } else
#endif
        if (vfs_service_handle_message(
                &vfs_state,
                &message,
                &io,
                &action
            ) != VFS_SERVICE_OK
        ) {
            __builtin_trap();
        }
        runtime_clear_bytes(&next, sizeof(next));
        if (action.active) {
            result = micros_runtime_reply_receive(
                action.reply_token,
                &action.message,
                ENDPOINT_ANY,
                &next
            );
            if (result == SYSCALL_ABI_REPLY_TOKEN) {
                runtime_clear_bytes(&next, sizeof(next));
                result = micros_runtime_receive(
                    ENDPOINT_ANY,
                    &next
                );
            }
        } else {
            result = micros_runtime_receive(
                ENDPOINT_ANY,
                &next
            );
        }
        if (result != SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        runtime_copy_bytes(&message, &next, sizeof(message));
    }
}

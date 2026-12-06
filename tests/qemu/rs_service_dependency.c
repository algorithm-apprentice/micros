#include "lib/spawn/spawn_request.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/ds.h"
#include "micros/rs.h"
#include "micros/runtime.h"
#include "micros/sched.h"
#include "tests/qemu/ds_service_client.h"
#include "tests/qemu/rs_service_protocol.h"

extern const uint8_t micros_rs_test_worker_elf[];
extern const size_t micros_rs_test_worker_elf_size;

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct ds_test_client dep_ds_client;
static uint8_t dep_label_buf[MICROS_RS_LABEL_BUFFER_SIZE];
static uint8_t dep_request_buf[MICROS_SPAWN_REQUEST_SIZE_MAX];
static micros_endpoint_t vm_endpoint;
static micros_endpoint_t controller_endpoint;
static micros_endpoint_t sched_endpoint;
static micros_endpoint_t rs_endpoint;
static micros_grant_t active_elf_grant = MICROS_GRANT_NONE;
static micros_grant_t active_req_grant = MICROS_GRANT_NONE;
static uint64_t seen_ds_events;
static uint64_t seen_rs_events;
static volatile uint64_t dep_data_magic = UINT64_C(0x5253444550000001);

static bool dep_rs_subscribe_wildcard(void)
{
    micros_grant_t lg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    ds_test_clear(dep_label_buf, sizeof(dep_label_buf));
    dep_label_buf[0] = '*';
    if (
        micros_runtime_grant_create(
            rs_endpoint,
            (uintptr_t)dep_label_buf,
            1,
            MICROS_GRANT_PERMISSION_READ,
            &lg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_SUBSCRIBE_DEP;
    ds_test_write_u32(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[8], lg);
    ds_test_write_u32(&msg.payload[12], 1);
    ok = micros_runtime_call(rs_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == rs_endpoint
        && msg.type == MICROS_RS_MESSAGE_RESULT
        && (int32_t)ds_test_read_u32(&msg.payload[8]) == MICROS_RS_RESULT_OK;
    if (micros_runtime_grant_revoke(lg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool dep_rs_query(
    const char *label,
    uint8_t *state_out,
    micros_endpoint_t *ep_out,
    uint32_t *instance_out,
    uint64_t *checkpoint_out,
    uint32_t *dep_count_out
)
{
    size_t len = ds_test_strlen(label);
    micros_grant_t lg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    ds_test_clear(dep_label_buf, sizeof(dep_label_buf));
    ds_test_copy(dep_label_buf, label, len);
    if (
        micros_runtime_grant_create(
            rs_endpoint,
            (uintptr_t)dep_label_buf,
            len,
            MICROS_GRANT_PERMISSION_READ,
            &lg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_QUERY;
    ds_test_write_u32(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[8], lg);
    ds_test_write_u32(&msg.payload[12], (uint32_t)len);
    ok = micros_runtime_call(rs_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == rs_endpoint
        && msg.type == MICROS_RS_MESSAGE_RESULT
        && (int32_t)ds_test_read_u32(&msg.payload[8]) == MICROS_RS_RESULT_OK;
    if (ok) {
        *state_out = msg.payload[12];
        *ep_out = (micros_endpoint_t)ds_test_read_u32(&msg.payload[16]);
        *instance_out = ds_test_read_u32(&msg.payload[20]);
        *checkpoint_out = ds_test_read_u64(&msg.payload[24]);
        *dep_count_out = ds_test_read_u32(&msg.payload[32]);
    }
    if (micros_runtime_grant_revoke(lg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool dep_sched_query(micros_endpoint_t target, int32_t *res_out)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_SCHED_MESSAGE_QUERY;
    ds_test_write_u32(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[8], target);
    if (
        micros_runtime_call(sched_endpoint, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != sched_endpoint
        || msg.type != MICROS_SCHED_MESSAGE_RESULT
    ) {
        return false;
    }
    *res_out = (int32_t)ds_test_read_u32(&msg.payload[8]);
    return true;
}

static bool dep_prepare_worker_grants(
    uint64_t *elf_arg_out,
    uint64_t *req_arg_out
)
{
    static const char *const argv_vals[] = { "rs-worker" };
    static const char *const envp_vals[] = { "ROLE=rs" };
    size_t req_len = 0;

    if (
        active_elf_grant != MICROS_GRANT_NONE
        || active_req_grant != MICROS_GRANT_NONE
    ) {
        return false;
    }
    ds_test_clear(dep_request_buf, sizeof(dep_request_buf));
    if (
        micros_spawn_request_build(
            dep_request_buf,
            sizeof(dep_request_buf),
            "/bin/rs-worker",
            argv_vals,
            1,
            envp_vals,
            1,
            NULL,
            0,
            &req_len
        ) != MICROS_SPAWN_REQUEST_BUILD_OK
        || micros_runtime_grant_create(
            vm_endpoint,
            (uintptr_t)micros_rs_test_worker_elf,
            micros_rs_test_worker_elf_size,
            MICROS_GRANT_PERMISSION_READ,
            &active_elf_grant
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    if (
        micros_runtime_grant_create(
            vm_endpoint,
            (uintptr_t)dep_request_buf,
            req_len,
            MICROS_GRANT_PERMISSION_READ,
            &active_req_grant
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        (void)micros_runtime_grant_revoke(active_elf_grant);
        active_elf_grant = MICROS_GRANT_NONE;
        return false;
    }
    *elf_arg_out =
        ((uint64_t)micros_rs_test_worker_elf_size << 32)
        | (uint64_t)active_elf_grant;
    *req_arg_out = ((uint64_t)req_len << 32) | (uint64_t)active_req_grant;
    return true;
}

static bool dep_release_worker_grants(void)
{
    bool ok = true;

    if (active_req_grant != MICROS_GRANT_NONE) {
        if (micros_runtime_grant_revoke(active_req_grant) != MICROS_SYSCALL_ABI_OK) {
            ok = false;
        }
        active_req_grant = MICROS_GRANT_NONE;
    }
    if (active_elf_grant != MICROS_GRANT_NONE) {
        if (micros_runtime_grant_revoke(active_elf_grant) != MICROS_SYSCALL_ABI_OK) {
            ok = false;
        }
        active_elf_grant = MICROS_GRANT_NONE;
    }
    return ok;
}

static bool dep_handle_verify(
    uint32_t msg_type,
    micros_endpoint_t ep0,
    micros_endpoint_t ep1
)
{
    struct ds_test_reply ds_rep;
    uint8_t state = 0;
    micros_endpoint_t ep = MICROS_ENDPOINT_NONE;
    uint32_t inst = 0;
    uint64_t cp = 0;
    uint32_t dep_count = 0;
    int32_t sched_res = 0;

    if (msg_type == MICROS_RS_TEST_MSG_VERIFY_PHASE1) {
        /* worker_v1 RUNNING: DS published, SCHED started, RS UP notified, w1 subscribed */
        return ds_test_retrieve(&dep_ds_client, "service.worker", 0, &ds_rep)
            && ds_rep.result == MICROS_DS_RESULT_OK
            && (micros_endpoint_t)ds_rep.scalar_value == ep0
            && dep_sched_query(ep0, &sched_res)
            && sched_res == MICROS_SCHED_RESULT_OK
            && dep_rs_query("worker", &state, &ep, &inst, &cp, &dep_count)
            && state == MICROS_RS_STATE_RUNNING
            && ep == ep0
            && inst == 1
            && cp == UINT64_C(0x2222)
            && dep_count == 2
            && (seen_rs_events & MICROS_RS_EVENT_UP) != 0
            && (seen_ds_events & MICROS_DS_NOTIFY_EVENT) != 0;
    }
    if (msg_type == MICROS_RS_TEST_MSG_VERIFY_PHASE2) {
        /* worker_v2 RUNNING: stale ep0 invalidated, dead sub purged, squat state.ephemeral for Phase 3 */
        return ds_test_retrieve(&dep_ds_client, "service.worker", 0, &ds_rep)
            && ds_rep.result == MICROS_DS_RESULT_OK
            && (micros_endpoint_t)ds_rep.scalar_value == ep1
            && ep1 != ep0
            && dep_sched_query(ep0, &sched_res)
            && sched_res == MICROS_SCHED_RESULT_NOT_FOUND
            && dep_sched_query(ep1, &sched_res)
            && sched_res == MICROS_SCHED_RESULT_OK
            && dep_rs_query("worker", &state, &ep, &inst, &cp, &dep_count)
            && state == MICROS_RS_STATE_RUNNING
            && ep == ep1
            && inst == 2
            && cp == UINT64_C(0x2223)
            && dep_count == 1
            && (seen_rs_events & MICROS_RS_EVENT_RESTART) != 0
            && ds_test_publish(
                &dep_ds_client,
                "state.ephemeral",
                MICROS_DS_TYPE_U64,
                MICROS_DS_FLAG_PUBLIC,
                MICROS_ENDPOINT_NONE,
                UINT64_C(0xbad0bad0),
                NULL,
                0,
                &ds_rep
            )
            && ds_rep.result == MICROS_DS_RESULT_OK;
    }
    if (msg_type == MICROS_RS_TEST_MSG_VERIFY_PHASE3) {
        /* ephemeral failed after max_restarts=1 -> FAILED notified, state discarded */
        return ds_test_retrieve(&dep_ds_client, "service.ephemeral", 0, &ds_rep)
            && ds_rep.result == MICROS_DS_RESULT_NOT_FOUND
            && ds_test_retrieve(&dep_ds_client, "state.ephemeral", 0, &ds_rep)
            && ds_rep.result == MICROS_DS_RESULT_NOT_FOUND
            && dep_rs_query("ephemeral", &state, &ep, &inst, &cp, &dep_count)
            && state == MICROS_RS_STATE_FAILED
            && ep == MICROS_ENDPOINT_NONE
            && cp == 0
            && (seen_rs_events & MICROS_RS_EVENT_FAILED) != 0;
    }
    if (msg_type == MICROS_RS_TEST_MSG_VERIFY_PHASE4) {
        /* worker cleanly brought DOWN -> DS unpublished, DOWN notified */
        return ds_test_retrieve(&dep_ds_client, "service.worker", 0, &ds_rep)
            && ds_rep.result == MICROS_DS_RESULT_NOT_FOUND
            && dep_rs_query("worker", &state, &ep, &inst, &cp, &dep_count)
            && state == MICROS_RS_STATE_STOPPED
            && ep == MICROS_ENDPOINT_NONE
            && (seen_rs_events & MICROS_RS_EVENT_DOWN) != 0;
    }
    return false;
}

void micros_service_main(void)
{
    struct ds_test_reply ds_rep;
    struct micros_ipc_message msg;
    struct micros_ipc_message reply;
    uint32_t sub_id = 0;

    if (
        dep_data_magic != UINT64_C(0x5253444550000001)
        || micros_bootstrap_service_config.service_id
            != MICROS_RS_TEST_DEPENDENCY_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            != MICROS_RS_TEST_SERVICE_COUNT
    ) {
        __builtin_trap();
    }
    vm_endpoint = micros_bootstrap_service_config
        .services[MICROS_RS_TEST_VM_SERVICE_ID - 1].endpoint;
    controller_endpoint = micros_bootstrap_service_config
        .services[MICROS_RS_TEST_CONTROLLER_SERVICE_ID - 1].endpoint;
    dep_ds_client.ds_endpoint = micros_bootstrap_service_config
        .services[MICROS_RS_TEST_DS_SERVICE_ID - 1].endpoint;
    sched_endpoint = micros_bootstrap_service_config
        .services[MICROS_RS_TEST_SCHED_SERVICE_ID - 1].endpoint;
    rs_endpoint = micros_bootstrap_service_config
        .services[MICROS_RS_TEST_RS_SERVICE_ID - 1].endpoint;

    if (
        !ds_test_subscribe(
            &dep_ds_client,
            "service.*",
            MICROS_DS_SUB_NOTIFY,
            &ds_rep
        )
        || ds_rep.result != MICROS_DS_RESULT_OK
        || !dep_rs_subscribe_wildcard()
        || !ds_test_send_ready(MICROS_RS_TEST_DEPENDENCY_SERVICE_ID)
    ) {
        __builtin_trap();
    }
    sub_id = ds_rep.aux0;
    (void)sub_id;

    for (;;) {
        ds_test_clear(&msg, sizeof(msg));
        if (
            micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg)
                != MICROS_SYSCALL_ABI_OK
        ) {
            __builtin_trap();
        }
        if (msg.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION) {
            uint64_t ev = ds_test_read_u64(&msg.payload[0]);

            if (msg.source == dep_ds_client.ds_endpoint) {
                seen_ds_events |= ev;
            } else if (msg.source == rs_endpoint) {
                seen_rs_events |= ev;
            }
            continue;
        }
        if (msg.source != controller_endpoint || msg.reply_token == 0) {
            __builtin_trap();
        }
        ds_test_clear(&reply, sizeof(reply));
        if (msg.type == MICROS_RS_TEST_MSG_PREPARE_WORKER) {
            uint64_t elf_arg = 0;
            uint64_t req_arg = 0;

            if (!dep_prepare_worker_grants(&elf_arg, &req_arg)) {
                __builtin_trap();
            }
            reply.type = MICROS_RS_TEST_MSG_WORKER_READY;
            ds_test_write_u64(&reply.payload[0], elf_arg);
            ds_test_write_u64(&reply.payload[8], req_arg);
        } else if (msg.type == MICROS_RS_TEST_MSG_RELEASE_WORKER) {
            if (!dep_release_worker_grants()) {
                __builtin_trap();
            }
            reply.type = MICROS_RS_TEST_MSG_ACK;
        } else {
            micros_endpoint_t ep0 =
                (micros_endpoint_t)ds_test_read_u32(&msg.payload[0]);
            micros_endpoint_t ep1 =
                (micros_endpoint_t)ds_test_read_u32(&msg.payload[4]);

            if (!dep_handle_verify(msg.type, ep0, ep1)) {
                __builtin_trap();
            }
            reply.type = MICROS_RS_TEST_MSG_ACK;
        }
        if (
            micros_runtime_reply(msg.reply_token, &reply)
                != MICROS_SYSCALL_ABI_OK
        ) {
            __builtin_trap();
        }
    }
}

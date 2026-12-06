#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/ds.h"
#include "micros/pm.h"
#include "micros/rs.h"
#include "micros/runtime.h"
#include "micros/sched.h"
#include "micros/vm_service.h"
#include "servers/pm/pm_control.h"
#include "tests/qemu/ds_service_client.h"
#include "tests/qemu/rs_service_protocol.h"

extern void micros_rs_service_test_report(uint64_t code, uint64_t detail);

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct ds_test_client ctrl_ds_client;
static uint8_t ctrl_label_buf[MICROS_RS_LABEL_BUFFER_SIZE];
static micros_endpoint_t vm_endpoint;
static micros_endpoint_t ds_endpoint;
static micros_endpoint_t sched_endpoint;
static micros_endpoint_t dep_endpoint;
static micros_endpoint_t rs_endpoint;
static volatile uint64_t ctrl_data_magic = UINT64_C(0x52534354524c0001);

struct spawned_worker {
    uint64_t pid;
    uint64_t load_token;
    uint64_t mapping_generation;
    micros_endpoint_t endpoint;
};

static bool wait_bootstrap_sealed(void)
{
    struct micros_ipc_message msg;

    for (;;) {
        ds_test_clear(&msg, sizeof(msg));
        if (
            micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg)
                != MICROS_SYSCALL_ABI_OK
        ) {
            return false;
        }
        if (
            msg.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION
            && (
                ds_test_read_u64(&msg.payload[0])
                & MICROS_KERNEL_EVENT_BOOTSTRAP_SEALED
            ) != 0
        ) {
            return true;
        }
    }
}

static bool vm_control_call(
    uint32_t command,
    const uint64_t args[5],
    uint64_t out[4]
)
{
    struct micros_ipc_message msg;
    size_t i;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_VM_MESSAGE_PM_CONTROL;
    ds_test_write_u64(
        &msg.payload[0],
        (uint64_t)MICROS_VM_CONTROL_PROTOCOL_VERSION
            | ((uint64_t)command << 32)
    );
    for (i = 0; i < 5; ++i) {
        ds_test_write_u64(&msg.payload[(i + 1) * 8], args[i]);
    }
    if (
        micros_runtime_call(vm_endpoint, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != vm_endpoint
        || msg.type != MICROS_VM_MESSAGE_PM_CONTROL_RESULT
        || (uint32_t)ds_test_read_u64(&msg.payload[0])
            != MICROS_VM_CONTROL_PROTOCOL_VERSION
        || (uint32_t)(ds_test_read_u64(&msg.payload[0]) >> 32) != command
        || (int32_t)ds_test_read_u64(&msg.payload[8])
            != MICROS_VM_CONTROL_RESULT_OK
    ) {
        return false;
    }
    if (out != NULL) {
        for (i = 0; i < 4; ++i) {
            out[i] = ds_test_read_u64(&msg.payload[(i + 2) * 8]);
        }
    }
    return true;
}

static bool spawn_real_worker(uint64_t pid, struct spawned_worker *out)
{
    struct micros_ipc_message dep_msg;
    struct micros_pm_reservation_result res = {0};
    struct micros_pm_prepared_result prep = {0};
    uint64_t elf_arg = 0;
    uint64_t req_arg = 0;
    uint64_t vm_args[5];
    uint64_t vm_out[4];

    ds_test_clear(&dep_msg, sizeof(dep_msg));
    dep_msg.type = MICROS_RS_TEST_MSG_PREPARE_WORKER;
    if (
        micros_runtime_call(dep_endpoint, &dep_msg) != MICROS_SYSCALL_ABI_OK
        || dep_msg.source != dep_endpoint
        || dep_msg.type != MICROS_RS_TEST_MSG_WORKER_READY
    ) {
        return false;
    }
    elf_arg = ds_test_read_u64(&dep_msg.payload[0]);
    req_arg = ds_test_read_u64(&dep_msg.payload[8]);

    if (micros_pm_control_reserve(&res) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    vm_args[0] = res.transaction;
    vm_args[1] = pid;
    vm_args[2] = elf_arg;
    vm_args[3] = req_arg;
    vm_args[4] = 0;
    if (!vm_control_call(MICROS_VM_CONTROL_LOAD, vm_args, vm_out)) {
        (void)micros_pm_control_abort(res.transaction);
        return false;
    }
    if (
        micros_pm_control_prepare_execution(
            res.transaction,
            vm_out[0],
            vm_out[1],
            &prep
        ) != MICROS_SYSCALL_ABI_OK
        || micros_pm_control_activate(
            res.transaction,
            vm_out[0],
            vm_out[1],
            prep.prepared_token
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    vm_args[0] = vm_out[0];
    vm_args[1] = vm_out[1];
    vm_args[2] = pid;
    vm_args[3] = 0;
    vm_args[4] = 0;
    if (!vm_control_call(MICROS_VM_CONTROL_COMMIT_LOAD, vm_args, NULL)) {
        return false;
    }

    ds_test_clear(&dep_msg, sizeof(dep_msg));
    dep_msg.type = MICROS_RS_TEST_MSG_RELEASE_WORKER;
    if (
        micros_runtime_call(dep_endpoint, &dep_msg) != MICROS_SYSCALL_ABI_OK
        || dep_msg.type != MICROS_RS_TEST_MSG_ACK
    ) {
        return false;
    }

    out->pid = pid;
    out->load_token = vm_out[0];
    out->mapping_generation = vm_out[1];
    out->endpoint = (micros_endpoint_t)prep.endpoint;
    return true;
}

static bool serve_worker_until_wait_phase(
    micros_endpoint_t worker_ep,
    uint32_t mode,
    uint64_t *wait_reply_token_out
)
{
    struct micros_ipc_message msg;
    struct micros_ipc_message reply;

    /* 1. Handle WORKER_CONFIG */
    ds_test_clear(&msg, sizeof(msg));
    if (
        micros_runtime_receive(worker_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != worker_ep
        || msg.type != MICROS_RS_TEST_MSG_WORKER_CONFIG
        || msg.reply_token == 0
    ) {
        return false;
    }
    ds_test_clear(&reply, sizeof(reply));
    reply.type = MICROS_RS_TEST_MSG_WORKER_CONFIG_REPLY;
    ds_test_write_u32(&reply.payload[0], mode);
    ds_test_write_u32(&reply.payload[4], ds_endpoint);
    ds_test_write_u32(&reply.payload[8], rs_endpoint);
    if (micros_runtime_reply(msg.reply_token, &reply) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }

    /* 2. Wait for WORKER_WAIT_PHASE */
    ds_test_clear(&msg, sizeof(msg));
    if (
        micros_runtime_receive(worker_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != worker_ep
        || msg.type != MICROS_RS_TEST_MSG_WORKER_WAIT_PHASE
        || msg.reply_token == 0
    ) {
        return false;
    }
    *wait_reply_token_out = msg.reply_token;
    return true;
}

static bool release_worker_and_reap_exit(
    const struct spawned_worker *worker,
    uint64_t wait_reply_token,
    int32_t expected_exit_code
)
{
    struct micros_ipc_message reply;
    struct micros_ipc_message exit_msg;
    struct micros_pm_exit_begin_result exit_res = {0};
    uint64_t vm_args[5];

    ds_test_clear(&reply, sizeof(reply));
    reply.type = MICROS_RS_TEST_MSG_WORKER_GO;
    if (micros_runtime_reply(wait_reply_token, &reply) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }

    /* Receive MICROS_PM_MESSAGE_EXIT from worker (leaving worker blocked in RTS_IPC_REPLY) */
    ds_test_clear(&exit_msg, sizeof(exit_msg));
    if (
        micros_runtime_receive(worker->endpoint, &exit_msg)
            != MICROS_SYSCALL_ABI_OK
        || exit_msg.source != worker->endpoint
        || exit_msg.type != MICROS_PM_MESSAGE_EXIT
        || (int32_t)ds_test_read_u32(&exit_msg.payload[8]) != expected_exit_code
    ) {
        return false;
    }
    if (
        micros_pm_control_exit_begin(worker->endpoint, &exit_res)
            != MICROS_SYSCALL_ABI_OK
        || micros_pm_control_exit_detach(exit_res.exit_token, worker->endpoint)
            != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    vm_args[0] = exit_res.exit_token;
    vm_args[1] = worker->load_token;
    vm_args[2] = worker->mapping_generation;
    vm_args[3] = worker->pid;
    vm_args[4] = 0;
    if (
        !vm_control_call(MICROS_VM_CONTROL_EXIT_RELEASE, vm_args, NULL)
        || micros_pm_control_release_exited_process(exit_res.exit_token)
            != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    return true;
}

static bool rs_up(
    const char *label,
    micros_endpoint_t ep,
    uint8_t policy,
    uint8_t max_restarts,
    uint8_t max_prio,
    uint8_t init_prio,
    uint64_t quantum,
    uint32_t hb_limit
)
{
    size_t len = ds_test_strlen(label);
    micros_grant_t lg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    ds_test_clear(ctrl_label_buf, sizeof(ctrl_label_buf));
    ds_test_copy(ctrl_label_buf, label, len);
    if (
        micros_runtime_grant_create(
            rs_endpoint,
            (uintptr_t)ctrl_label_buf,
            len,
            MICROS_GRANT_PERMISSION_READ,
            &lg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_UP;
    ds_test_write_u32(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[8], lg);
    ds_test_write_u32(&msg.payload[12], (uint32_t)len);
    ds_test_write_u32(&msg.payload[16], ep);
    msg.payload[20] = policy;
    msg.payload[21] = max_restarts;
    msg.payload[22] = max_prio;
    msg.payload[23] = init_prio;
    ds_test_write_u64(&msg.payload[24], quantum);
    ds_test_write_u32(&msg.payload[32], hb_limit);
    ok = micros_runtime_call(rs_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == rs_endpoint
        && msg.type == MICROS_RS_MESSAGE_RESULT
        && (int32_t)ds_test_read_u32(&msg.payload[8]) == MICROS_RS_RESULT_OK;
    if (micros_runtime_grant_revoke(lg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool rs_crash_report(
    const char *label,
    uint32_t reason,
    micros_endpoint_t crashed_ep,
    micros_endpoint_t repl_ep,
    int32_t expected_res,
    uint8_t *state_out
)
{
    size_t len = ds_test_strlen(label);
    micros_grant_t lg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    ds_test_clear(ctrl_label_buf, sizeof(ctrl_label_buf));
    ds_test_copy(ctrl_label_buf, label, len);
    if (
        micros_runtime_grant_create(
            rs_endpoint,
            (uintptr_t)ctrl_label_buf,
            len,
            MICROS_GRANT_PERMISSION_READ,
            &lg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_CRASH_REPORT;
    ds_test_write_u32(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[4], reason);
    ds_test_write_u32(&msg.payload[8], lg);
    ds_test_write_u32(&msg.payload[12], (uint32_t)len);
    ds_test_write_u32(&msg.payload[16], crashed_ep);
    ds_test_write_u32(&msg.payload[20], repl_ep);
    ok = micros_runtime_call(rs_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == rs_endpoint
        && msg.type == MICROS_RS_MESSAGE_RESULT
        && (int32_t)ds_test_read_u32(&msg.payload[8]) == expected_res;
    if (ok && state_out != NULL) {
        *state_out = msg.payload[12];
    }
    if (micros_runtime_grant_revoke(lg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool rs_heartbeat_tick(uint32_t ticks, uint32_t *triggered_out)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_HEARTBEAT_TICK;
    ds_test_write_u32(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[8], ticks);
    if (
        micros_runtime_call(rs_endpoint, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != rs_endpoint
        || msg.type != MICROS_RS_MESSAGE_RESULT
        || (int32_t)ds_test_read_u32(&msg.payload[8]) != MICROS_RS_RESULT_OK
    ) {
        return false;
    }
    *triggered_out = ds_test_read_u32(&msg.payload[32]);
    return true;
}

static bool rs_down(const char *label)
{
    size_t len = ds_test_strlen(label);
    micros_grant_t lg = MICROS_GRANT_NONE;
    struct micros_ipc_message msg;
    bool ok;

    ds_test_clear(ctrl_label_buf, sizeof(ctrl_label_buf));
    ds_test_copy(ctrl_label_buf, label, len);
    if (
        micros_runtime_grant_create(
            rs_endpoint,
            (uintptr_t)ctrl_label_buf,
            len,
            MICROS_GRANT_PERMISSION_READ,
            &lg
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    ds_test_clear(&msg, sizeof(msg));
    msg.type = MICROS_RS_MESSAGE_DOWN;
    ds_test_write_u32(&msg.payload[0], MICROS_RS_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[8], lg);
    ds_test_write_u32(&msg.payload[12], (uint32_t)len);
    ok = micros_runtime_call(rs_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == rs_endpoint
        && msg.type == MICROS_RS_MESSAGE_RESULT
        && (int32_t)ds_test_read_u32(&msg.payload[8]) == MICROS_RS_RESULT_OK;
    if (micros_runtime_grant_revoke(lg) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool verify_dependency_phase(
    uint32_t phase_msg,
    micros_endpoint_t ep0,
    micros_endpoint_t ep1
)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = phase_msg;
    ds_test_write_u32(&msg.payload[0], ep0);
    ds_test_write_u32(&msg.payload[4], ep1);
    return micros_runtime_call(dep_endpoint, &msg) == MICROS_SYSCALL_ABI_OK
        && msg.source == dep_endpoint
        && msg.type == MICROS_RS_TEST_MSG_ACK;
}

void micros_service_main(void)
{
    struct ds_test_reply ds_rep;
    struct spawned_worker w1 = {0};
    struct spawned_worker w2 = {0};
    struct spawned_worker e1 = {0};
    struct spawned_worker e2 = {0};
    uint64_t wait_tok = 0;
    uint32_t triggered = 0;
    uint8_t rs_state = 0;

    if (
        ctrl_data_magic != UINT64_C(0x52534354524c0001)
        || micros_bootstrap_service_config.service_id
            != MICROS_RS_TEST_CONTROLLER_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            != MICROS_RS_TEST_SERVICE_COUNT
    ) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_CONFIG, 1);
        __builtin_trap();
    }
    vm_endpoint = micros_bootstrap_service_config
        .services[MICROS_RS_TEST_VM_SERVICE_ID - 1].endpoint;
    ds_endpoint = micros_bootstrap_service_config
        .services[MICROS_RS_TEST_DS_SERVICE_ID - 1].endpoint;
    sched_endpoint = micros_bootstrap_service_config
        .services[MICROS_RS_TEST_SCHED_SERVICE_ID - 1].endpoint;
    dep_endpoint = micros_bootstrap_service_config
        .services[MICROS_RS_TEST_DEPENDENCY_SERVICE_ID - 1].endpoint;
    rs_endpoint = micros_bootstrap_service_config
        .services[MICROS_RS_TEST_RS_SERVICE_ID - 1].endpoint;
    ctrl_ds_client.ds_endpoint = ds_endpoint;

    if (!ds_test_send_ready(MICROS_RS_TEST_CONTROLLER_SERVICE_ID)) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_READY, 1);
        __builtin_trap();
    }
    if (!wait_bootstrap_sealed()) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_SEAL, 1);
        __builtin_trap();
    }

    /* Discover both SCHED and RS dynamically via DS */
    if (
        !ds_test_retrieve(&ctrl_ds_client, "service.sched", 0, &ds_rep)
        || ds_rep.result != MICROS_DS_RESULT_OK
        || (micros_endpoint_t)ds_rep.scalar_value != sched_endpoint
        || !ds_test_retrieve(&ctrl_ds_client, "service.rs", 0, &ds_rep)
        || ds_rep.result != MICROS_DS_RESULT_OK
        || (micros_endpoint_t)ds_rep.scalar_value != rs_endpoint
    ) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_DISCOVERY, 1);
        __builtin_trap();
    }

    /* Phase 1: Spawn worker_v1 (slot 7, gen 1) under PRESERVE policy */
    if (!spawn_real_worker(1, &w1)) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE1, 1);
        __builtin_trap();
    }
    if (!rs_up("worker", w1.endpoint, MICROS_RS_POLICY_PRESERVE, 2, 6, 6, 20000, 3)) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE1, 2);
        __builtin_trap();
    }
    if (!serve_worker_until_wait_phase(w1.endpoint, MICROS_RS_TEST_MODE_W1, &wait_tok)) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE1, 3);
        __builtin_trap();
    }
    if (
        !verify_dependency_phase(
            MICROS_RS_TEST_MSG_VERIFY_PHASE1,
            w1.endpoint,
            MICROS_ENDPOINT_NONE
        )
    ) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE1, 4);
        __builtin_trap();
    }

    /* Phase 2: Crash w1 -> reap -> spawn w2 (distinct live kernel endpoint) -> PRESERVE recovery */
    if (!release_worker_and_reap_exit(&w1, wait_tok, 42)) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE2, 1);
        __builtin_trap();
    }
    if (!spawn_real_worker(2, &w2)) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE2, 2);
        __builtin_trap();
    }
    if (w2.endpoint == w1.endpoint || w2.endpoint == MICROS_ENDPOINT_NONE) {
        micros_rs_service_test_report(
            MICROS_RS_TEST_FAILURE_PHASE2,
            ((uint64_t)w1.endpoint << 32) | (uint64_t)w2.endpoint
        );
        __builtin_trap();
    }
    if (
        /* Stale crash endpoint rejected */
        !rs_crash_report(
            "worker",
            MICROS_RS_CRASH_FAULT,
            w1.endpoint + (UINT32_C(5) << MICROS_ENDPOINT_SLOT_BITS),
            w2.endpoint,
            MICROS_RS_RESULT_STALE,
            NULL
        )
    ) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE2, 4);
        __builtin_trap();
    }
    if (
        /* Real crash report rotates w1 -> w2 preserving checkpoint 0x2222 */
        !rs_crash_report(
            "worker",
            MICROS_RS_CRASH_FAULT,
            w1.endpoint,
            w2.endpoint,
            MICROS_RS_RESULT_OK,
            &rs_state
        )
        || rs_state != MICROS_RS_STATE_RESTARTING
    ) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE2, 5);
        __builtin_trap();
    }
    if (!serve_worker_until_wait_phase(w2.endpoint, MICROS_RS_TEST_MODE_W2, &wait_tok)) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE2, 6);
        __builtin_trap();
    }
    if (
        !verify_dependency_phase(
            MICROS_RS_TEST_MSG_VERIFY_PHASE2,
            w1.endpoint,
            w2.endpoint
        )
    ) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE2, 7);
        __builtin_trap();
    }
    if (!release_worker_and_reap_exit(&w2, wait_tok, 0)) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE2, 8);
        __builtin_trap();
    }

    /* Phase 3: DISCARD policy + heartbeat watchdog hang + max_restarts FAILED */
    if (
        !spawn_real_worker(3, &e1)
        || !rs_up("ephemeral", e1.endpoint, MICROS_RS_POLICY_DISCARD, 1, 0, 0, 0, 2)
        || !serve_worker_until_wait_phase(e1.endpoint, MICROS_RS_TEST_MODE_E1, &wait_tok)
        /* Trigger watchdog hang (2 missed ticks >= limit 2) -> state discarded */
        || !rs_heartbeat_tick(2, &triggered)
        || triggered != 1
        || !release_worker_and_reap_exit(&e1, wait_tok, 43)
        /* Spawn replacement e2 (distinct live kernel endpoint) and verify discarded state */
        || !spawn_real_worker(4, &e2)
        || e2.endpoint == e1.endpoint
        || e2.endpoint == w1.endpoint
        || e2.endpoint == w2.endpoint
        || !rs_crash_report(
            "ephemeral",
            MICROS_RS_CRASH_HANG,
            e1.endpoint,
            e2.endpoint,
            MICROS_RS_RESULT_OK,
            &rs_state
        )
        || rs_state != MICROS_RS_STATE_RESTARTING
        || !serve_worker_until_wait_phase(e2.endpoint, MICROS_RS_TEST_MODE_E2, &wait_tok)
        || !release_worker_and_reap_exit(&e2, wait_tok, 44)
        /* Second crash exceeds max_restarts=1 -> FAILED */
        || !rs_crash_report(
            "ephemeral",
            MICROS_RS_CRASH_FAULT,
            e2.endpoint,
            MICROS_ENDPOINT_NONE,
            MICROS_RS_RESULT_OK,
            &rs_state
        )
        || rs_state != MICROS_RS_STATE_FAILED
        || !verify_dependency_phase(
            MICROS_RS_TEST_MSG_VERIFY_PHASE3,
            e1.endpoint,
            e2.endpoint
        )
    ) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE3, 1);
        __builtin_trap();
    }

    /* Phase 4: Clean DOWN on worker and verify DS/SCHED/dep cleanup */
    if (
        !rs_down("worker")
        || !verify_dependency_phase(
            MICROS_RS_TEST_MSG_VERIFY_PHASE4,
            w2.endpoint,
            MICROS_ENDPOINT_NONE
        )
    ) {
        micros_rs_service_test_report(MICROS_RS_TEST_FAILURE_PHASE4, 1);
        __builtin_trap();
    }

    micros_rs_service_test_report(MICROS_RS_TEST_REPORT_MAGIC, 0);
    __builtin_trap();
}

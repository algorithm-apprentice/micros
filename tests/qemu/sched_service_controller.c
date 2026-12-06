#include "lib/runtime/raw_syscall.h"
#include "micros/sched.h"
#include "tests/qemu/ds_service_client.h"
#include "tests/qemu/sched_service_protocol.h"

extern void micros_sched_service_test_report(uint64_t code, uint64_t detail);

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct ds_test_client controller_ds_client;
static micros_endpoint_t sched_endpoint;
static micros_endpoint_t worker_endpoint;
static volatile uint64_t controller_data_magic = UINT64_C(0x5343484354524c01);

struct sched_reply_view {
    enum micros_sched_result result;
    uint8_t max_priority;
    uint8_t current_priority;
    uint64_t quantum_ticks;
    uint64_t no_quantum_count;
    uint64_t balance_boost_count;
};

static bool sched_call(
    uint32_t type,
    micros_endpoint_t target,
    uint8_t p0,
    uint8_t p1,
    uint64_t quantum,
    struct sched_reply_view *reply
)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = type;
    ds_test_write_u32(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    ds_test_write_u32(&msg.payload[8], target);
    if (
        type == MICROS_SCHED_MESSAGE_START
        || type == MICROS_SCHED_MESSAGE_SET_NICE
    ) {
        msg.payload[12] = p0;
        msg.payload[13] = p1;
        ds_test_write_u64(&msg.payload[16], quantum);
    }
    if (
        micros_runtime_call(sched_endpoint, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != sched_endpoint
        || msg.type != MICROS_SCHED_MESSAGE_RESULT
        || msg.reply_token != 0
        || ds_test_read_u32(&msg.payload[0]) != MICROS_SCHED_PROTOCOL_VERSION
        || ds_test_read_u32(&msg.payload[4]) != type
    ) {
        return false;
    }
    reply->result =
        (enum micros_sched_result)(int32_t)ds_test_read_u32(&msg.payload[8]);
    reply->max_priority = msg.payload[12];
    reply->current_priority = msg.payload[13];
    reply->quantum_ticks = ds_test_read_u64(&msg.payload[16]);
    reply->no_quantum_count = ds_test_read_u64(&msg.payload[24]);
    reply->balance_boost_count = ds_test_read_u64(&msg.payload[32]);
    return true;
}

static bool call_worker(
    uint32_t cmd_type,
    uint32_t expected_reply_type,
    uint64_t *arg0_out,
    uint64_t *arg1_out
)
{
    struct micros_ipc_message msg;

    ds_test_clear(&msg, sizeof(msg));
    msg.type = cmd_type;
    if (
        micros_runtime_call(worker_endpoint, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.source != worker_endpoint
        || msg.type != expected_reply_type
        || msg.reply_token != 0
    ) {
        return false;
    }
    if (arg0_out != NULL) {
        *arg0_out = ds_test_read_u64(&msg.payload[0]);
    }
    if (arg1_out != NULL) {
        *arg1_out = ds_test_read_u64(&msg.payload[8]);
    }
    return true;
}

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

static void spin_delay_chunk(void)
{
    volatile uint64_t count = 500000;

    while (count != 0) {
        --count;
    }
}

void micros_service_main(void)
{
    struct ds_test_reply ds_reply;
    struct sched_reply_view sched_reply;
    uint64_t worker_prio = 0;
    uint64_t worker_nq = 0;
    uint64_t initial_boosts = 0;
    size_t attempts;
    bool promoted = false;

    if (
        controller_data_magic != UINT64_C(0x5343484354524c01)
        || micros_bootstrap_service_config.service_id
            != MICROS_SCHED_TEST_CONTROLLER_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            != MICROS_SCHED_TEST_SERVICE_COUNT
    ) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_CONFIG, 1);
        __builtin_trap();
    }
    controller_ds_client.ds_endpoint = micros_bootstrap_service_config
        .services[MICROS_SCHED_TEST_DS_SERVICE_ID - 1].endpoint;
    sched_endpoint = micros_bootstrap_service_config
        .services[MICROS_SCHED_TEST_SCHED_SERVICE_ID - 1].endpoint;
    worker_endpoint = micros_bootstrap_service_config
        .services[MICROS_SCHED_TEST_WORKER_SERVICE_ID - 1].endpoint;

    if (!ds_test_send_ready(MICROS_SCHED_TEST_CONTROLLER_SERVICE_ID)) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_READY, 1);
        __builtin_trap();
    }
    if (!wait_bootstrap_sealed()) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_SEAL, 1);
        __builtin_trap();
    }

    /* Phase 1: Discover SCHED dynamically via DS ("service.sched") */
    if (
        !ds_test_retrieve(&controller_ds_client, "service.sched", 0, &ds_reply)
        || ds_reply.result != MICROS_DS_RESULT_OK
        || ds_reply.aux0 != MICROS_DS_TYPE_ENDPOINT
        || (micros_endpoint_t)ds_reply.scalar_value != sched_endpoint
    ) {
        micros_sched_service_test_report(
            MICROS_SCHED_TEST_FAILURE_DISCOVERY,
            (uint64_t)(int64_t)ds_reply.result
        );
        __builtin_trap();
    }

    /* Phase 2: Unauthorized raw SCHED_CONTROL syscall rejected by kernel */
    if (
        micros_runtime_raw_syscall(
            MICROS_SCHED_CONTROL_ATTACH,
            8,
            0,
            0,
            0,
            0,
            0,
            MICROS_SYSCALL_ABI_SCHED_CONTROL
        ) != MICROS_SYSCALL_ABI_UNAUTHORIZED
        || micros_runtime_raw_syscall(
            MICROS_SCHED_CONTROL_SET_POLICY,
            worker_endpoint,
            6,
            20000,
            MICROS_SCHED_CONTROL_FLAG_MANAGE,
            0,
            0,
            MICROS_SYSCALL_ABI_SCHED_CONTROL
        ) != MICROS_SYSCALL_ABI_UNAUTHORIZED
    ) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_AUTH, 1);
        __builtin_trap();
    }

    /* Ask worker to verify its own kernel + SCHED auth rejections */
    if (
        !call_worker(
            MICROS_SCHED_TEST_MSG_CMD_AUTH,
            MICROS_SCHED_TEST_MSG_AUTH_OK,
            NULL,
            NULL
        )
    ) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_AUTH, 2);
        __builtin_trap();
    }

    /* Phase 3: Policy takeover (START) on worker, then let worker burn CPU */
    if (
        !sched_call(
            MICROS_SCHED_MESSAGE_START,
            worker_endpoint,
            6,
            6,
            20000,
            &sched_reply
        )
        || sched_reply.result != MICROS_SCHED_RESULT_OK
        || sched_reply.max_priority != 6
        || sched_reply.current_priority != 6
        || sched_reply.quantum_ticks != 20000
    ) {
        micros_sched_service_test_report(
            MICROS_SCHED_TEST_FAILURE_START,
            (uint64_t)(int64_t)sched_reply.result
        );
        __builtin_trap();
    }

    /* Worker burns CPU until real timer preemption triggers >= 3 NO_QUANTUM decays */
    if (
        !call_worker(
            MICROS_SCHED_TEST_MSG_CMD_BURN,
            MICROS_SCHED_TEST_MSG_BURN_DONE,
            &worker_prio,
            &worker_nq
        )
    ) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_DECAY, 1);
        __builtin_trap();
    }
    if (
        !sched_call(
            MICROS_SCHED_MESSAGE_QUERY,
            worker_endpoint,
            0,
            0,
            0,
            &sched_reply
        )
        || sched_reply.result != MICROS_SCHED_RESULT_OK
        || sched_reply.no_quantum_count < 3
        || sched_reply.current_priority <= 6
        || worker_nq < 3
        || worker_prio <= 6
        || !sched_call(
            MICROS_SCHED_TEST_MSG_POLL_FAULT_CHECK,
            0,
            0,
            0,
            0,
            &sched_reply
        )
        || sched_reply.result != MICROS_SCHED_RESULT_OK
    ) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_DECAY, 2);
        __builtin_trap();
    }

    /* Phase 4: SET_NICE to degraded priority 11, then observe real BALANCE boosts */
    if (
        !sched_call(
            MICROS_SCHED_MESSAGE_SET_NICE,
            worker_endpoint,
            6,
            11,
            20000,
            &sched_reply
        )
        || sched_reply.result != MICROS_SCHED_RESULT_OK
        || sched_reply.max_priority != 6
        || sched_reply.current_priority != 11
    ) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_BALANCE, 1);
        __builtin_trap();
    }
    initial_boosts = sched_reply.balance_boost_count;

    /* Worker is blocked in RECEIVE; observe >= 2 periodic BALANCE promotions */
    for (attempts = 0; attempts < 20000; ++attempts) {
        spin_delay_chunk();
        if (
            !sched_call(
                MICROS_SCHED_MESSAGE_QUERY,
                worker_endpoint,
                0,
                0,
                0,
                &sched_reply
            )
            || sched_reply.result != MICROS_SCHED_RESULT_OK
        ) {
            micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_BALANCE, 2);
            __builtin_trap();
        }
        if (
            sched_reply.balance_boost_count >= initial_boosts + 2
            && sched_reply.current_priority <= 9
        ) {
            promoted = true;
            break;
        }
    }
    if (!promoted) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_BALANCE, 3);
        __builtin_trap();
    }

    /* Phase 5: STOP policy management; worker burns under kernel RR & prints pass */
    if (
        !sched_call(
            MICROS_SCHED_MESSAGE_STOP,
            worker_endpoint,
            0,
            0,
            0,
            &sched_reply
        )
        || sched_reply.result != MICROS_SCHED_RESULT_OK
        || !sched_call(
            MICROS_SCHED_MESSAGE_QUERY,
            worker_endpoint,
            0,
            0,
            0,
            &sched_reply
        )
        || sched_reply.result != MICROS_SCHED_RESULT_NOT_FOUND
    ) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_STOP, 1);
        __builtin_trap();
    }
    if (
        !call_worker(
            MICROS_SCHED_TEST_MSG_CMD_POST_STOP,
            MICROS_SCHED_TEST_MSG_POST_STOP_OK,
            NULL,
            NULL
        )
    ) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_STOP, 2);
        __builtin_trap();
    }

    /* Phase 6: Re-takeover worker, trigger DETACH fallback, verify worker runs */
    if (
        !sched_call(
            MICROS_SCHED_MESSAGE_START,
            worker_endpoint,
            6,
            6,
            20000,
            &sched_reply
        )
        || sched_reply.result != MICROS_SCHED_RESULT_OK
        || !sched_call(
            MICROS_SCHED_TEST_MSG_TRIGGER_DETACH,
            0,
            0,
            0,
            0,
            &sched_reply
        )
        || sched_reply.result != MICROS_SCHED_RESULT_OK
        || !call_worker(
            MICROS_SCHED_TEST_MSG_CMD_FALLBACK,
            MICROS_SCHED_TEST_MSG_FALLBACK_OK,
            NULL,
            NULL
        )
    ) {
        micros_sched_service_test_report(MICROS_SCHED_TEST_FAILURE_FALLBACK, 1);
        __builtin_trap();
    }

    micros_sched_service_test_report(MICROS_SCHED_TEST_REPORT_MAGIC, 0);
    __builtin_trap();
}

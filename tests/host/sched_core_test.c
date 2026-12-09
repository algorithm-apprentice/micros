#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/endpoint.h"
#include "micros/ipc.h"
#include "micros/sched.h"
#include "micros/syscall_abi.h"
#include "servers/sched/sched_core.h"

#define EXPECT_TRUE(expression) \
    do { \
        if (!(expression)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected %s\n", \
                __FILE__, \
                __LINE__, \
                #expression \
            ); \
            return false; \
        } \
    } while (false)

static micros_endpoint_t make_endpoint(uint16_t slot, uint32_t generation)
{
    return (generation << MICROS_ENDPOINT_SLOT_BITS) | (uint32_t)slot;
}

static uint32_t read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0]
        | ((uint32_t)bytes[1] << 8)
        | ((uint32_t)bytes[2] << 16)
        | ((uint32_t)bytes[3] << 24);
}

static uint64_t read_u64(const uint8_t *bytes)
{
    return (uint64_t)read_u32(bytes)
        | ((uint64_t)read_u32(bytes + 4) << 32);
}

static void write_u32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void write_u64(uint8_t *bytes, uint64_t value)
{
    write_u32(bytes, (uint32_t)value);
    write_u32(bytes + 4, (uint32_t)(value >> 32));
}

struct mock_kernel_backend {
    int64_t next_result;
    size_t call_count;
    micros_endpoint_t last_target;
    uint8_t last_priority;
    uint64_t last_quantum;
    uint32_t last_flags;
    micros_endpoint_t dead_endpoint;
};

static int64_t mock_set_policy(
    void *context,
    micros_endpoint_t target_endpoint,
    uint8_t priority,
    uint64_t quantum_ticks,
    uint32_t flags
)
{
    struct mock_kernel_backend *mock = context;

    ++mock->call_count;
    mock->last_target = target_endpoint;
    mock->last_priority = priority;
    mock->last_quantum = quantum_ticks;
    mock->last_flags = flags;
    if (mock->dead_endpoint != MICROS_ENDPOINT_NONE && target_endpoint == mock->dead_endpoint) {
        return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
    }
    return mock->next_result;
}

static struct micros_ipc_message make_start_req(
    micros_endpoint_t source,
    micros_endpoint_t target,
    uint8_t max_prio,
    uint8_t init_prio,
    uint64_t quantum
)
{
    struct micros_ipc_message msg;

    memset(&msg, 0, sizeof(msg));
    msg.source = source;
    msg.type = MICROS_SCHED_MESSAGE_START;
    write_u32(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    write_u32(&msg.payload[8], target);
    msg.payload[12] = max_prio;
    msg.payload[13] = init_prio;
    write_u64(&msg.payload[16], quantum);
    return msg;
}

static struct micros_ipc_message make_stop_req(
    micros_endpoint_t source,
    micros_endpoint_t target
)
{
    struct micros_ipc_message msg;

    memset(&msg, 0, sizeof(msg));
    msg.source = source;
    msg.type = MICROS_SCHED_MESSAGE_STOP;
    write_u32(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    write_u32(&msg.payload[8], target);
    return msg;
}

static struct micros_ipc_message make_nice_req(
    micros_endpoint_t source,
    micros_endpoint_t target,
    uint8_t new_max,
    uint8_t new_prio,
    uint64_t quantum
)
{
    struct micros_ipc_message msg;

    memset(&msg, 0, sizeof(msg));
    msg.source = source;
    msg.type = MICROS_SCHED_MESSAGE_SET_NICE;
    write_u32(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    write_u32(&msg.payload[8], target);
    msg.payload[12] = new_max;
    msg.payload[13] = new_prio;
    write_u64(&msg.payload[16], quantum);
    return msg;
}

static struct micros_ipc_message make_query_req(
    micros_endpoint_t source,
    micros_endpoint_t target
)
{
    struct micros_ipc_message msg;

    memset(&msg, 0, sizeof(msg));
    msg.source = source;
    msg.type = MICROS_SCHED_MESSAGE_QUERY;
    write_u32(&msg.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    write_u32(&msg.payload[8], target);
    return msg;
}

static enum micros_sched_result reply_code(const struct micros_ipc_message *reply)
{
    return (enum micros_sched_result)(int32_t)read_u32(&reply->payload[8]);
}

static bool test_validation_and_access(void)
{
    struct micros_sched_state state;
    struct mock_kernel_backend mock;
    struct micros_sched_backend backend = {
        .context = &mock,
        .set_policy = mock_set_policy,
    };
    const micros_endpoint_t self_ep = make_endpoint(5, 1);
    const micros_endpoint_t ctrl_ep = make_endpoint(2, 1);
    const micros_endpoint_t other_ep = make_endpoint(6, 1);
    const micros_endpoint_t worker_ep = make_endpoint(7, 1);
    struct micros_ipc_message req;
    struct micros_ipc_message rep;

    memset(&mock, 0, sizeof(mock));
    EXPECT_TRUE(micros_sched_state_initialize(&state, self_ep, ctrl_ep));

    /* Bad version */
    req = make_start_req(ctrl_ep, worker_ep, 6, 6, 20000);
    write_u32(&req.payload[0], 99);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_BAD_VERSION);

    /* Unknown message type */
    req = make_query_req(ctrl_ep, worker_ep);
    req.type = 0x00079999u;
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_BAD_TYPE);

    /* Non-controller rejected for START, STOP, SET_NICE */
    req = make_start_req(other_ep, worker_ep, 6, 6, 20000);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_ACCESS);
    EXPECT_TRUE(mock.call_count == 0);

    req = make_stop_req(other_ep, worker_ep);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_ACCESS);

    req = make_nice_req(other_ep, worker_ep, 7, 7, 20000);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_ACCESS);

    /* Reject targeting self, invalid priority bounds, non-zero reserved bytes */
    req = make_start_req(ctrl_ep, self_ep, 6, 6, 20000);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_MALFORMED);

    req = make_start_req(ctrl_ep, worker_ep, 4, 6, 20000);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_MALFORMED);

    req = make_start_req(ctrl_ep, worker_ep, 8, 7, 20000);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_MALFORMED);

    req = make_start_req(ctrl_ep, worker_ep, 6, 6, 20000);
    req.payload[40] = 1;
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_MALFORMED);
    EXPECT_TRUE(mock.call_count == 0);
    return true;
}

static bool test_lifecycle_decay_balance_and_cleanup(void)
{
    struct micros_sched_state state;
    struct mock_kernel_backend mock;
    struct micros_sched_backend backend = {
        .context = &mock,
        .set_policy = mock_set_policy,
    };
    const micros_endpoint_t self_ep = make_endpoint(5, 1);
    const micros_endpoint_t ctrl_ep = make_endpoint(2, 1);
    const micros_endpoint_t other_ep = make_endpoint(6, 1);
    const micros_endpoint_t worker_a = make_endpoint(7, 1);
    const micros_endpoint_t worker_b = make_endpoint(8, 1);
    struct micros_ipc_message req;
    struct micros_ipc_message rep;
    struct micros_sched_quantum_event ev;

    memset(&mock, 0, sizeof(mock));
    EXPECT_TRUE(micros_sched_state_initialize(&state, self_ep, ctrl_ep));

    /* Failure-atomic START when kernel rejects */
    mock.next_result = MICROS_SYSCALL_ABI_STATE;
    req = make_start_req(ctrl_ep, worker_a, 6, 6, 20000);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_STATE);
    EXPECT_TRUE(state.active_count == 0);

    /* START worker A and worker B */
    mock.next_result = MICROS_SYSCALL_ABI_OK;
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_OK);
    EXPECT_TRUE(mock.last_flags == MICROS_SCHED_CONTROL_FLAG_MANAGE);
    EXPECT_TRUE(state.active_count == 1);

    /* Duplicate START returns EXISTS */
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_EXISTS);

    req = make_start_req(ctrl_ep, worker_b, 14, 14, 30000);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_OK);
    EXPECT_TRUE(state.active_count == 2);

    /* NO_QUANTUM decays worker A from 6 -> 7 -> 8 */
    memset(&ev, 0, sizeof(ev));
    ev.version = MICROS_SCHED_CONTROL_VERSION;
    ev.size = MICROS_SCHED_QUANTUM_EVENT_SIZE;
    ev.endpoint = worker_a;
    ev.priority = 6;
    ev.quantum_ticks = 20000;
    micros_sched_handle_no_quantum(&state, &backend, &ev);
    EXPECT_TRUE(mock.last_priority == 7);
    micros_sched_handle_no_quantum(&state, &backend, &ev);
    EXPECT_TRUE(mock.last_priority == 8);

    /* NO_QUANTUM on worker B decays 14 -> 15 and clamps at 15 */
    ev.endpoint = worker_b;
    micros_sched_handle_no_quantum(&state, &backend, &ev);
    EXPECT_TRUE(mock.last_priority == 15);
    micros_sched_handle_no_quantum(&state, &backend, &ev);
    EXPECT_TRUE(mock.last_priority == 15);

    /* Non-controller can QUERY */
    req = make_query_req(other_ep, worker_a);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == 6);
    EXPECT_TRUE(rep.payload[13] == 8);
    EXPECT_TRUE(read_u64(&rep.payload[16]) == 20000);
    EXPECT_TRUE(read_u64(&rep.payload[24]) == 2);
    EXPECT_TRUE(read_u64(&rep.payload[32]) == 0);

    /* BALANCE promotes A (8 -> 7) and B (15 -> 14) */
    micros_sched_balance_queues(&state, &backend);
    req = make_query_req(other_ep, worker_a);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(rep.payload[13] == 7);
    EXPECT_TRUE(read_u64(&rep.payload[32]) == 1);

    req = make_query_req(other_ep, worker_b);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(rep.payload[13] == 14);
    EXPECT_TRUE(read_u64(&rep.payload[32]) == 1);

    /* Second BALANCE promotes A (7 -> 6) and leaves B at max_priority 14 */
    micros_sched_balance_queues(&state, &backend);
    req = make_query_req(other_ep, worker_a);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(rep.payload[13] == 6);
    EXPECT_TRUE(read_u64(&rep.payload[32]) == 2);
    req = make_query_req(other_ep, worker_b);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(rep.payload[13] == 14);
    EXPECT_TRUE(read_u64(&rep.payload[32]) == 1);

    /* SET_NICE adjusts priority and keeps existing quantum when quantum == 0 */
    req = make_nice_req(ctrl_ep, worker_a, 9, 10, 0);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_OK);
    EXPECT_TRUE(rep.payload[12] == 9);
    EXPECT_TRUE(rep.payload[13] == 10);
    EXPECT_TRUE(read_u64(&rep.payload[16]) == 20000);

    /* Dead worker B auto-removed on NO_QUANTUM */
    mock.dead_endpoint = worker_b;
    ev.endpoint = worker_b;
    micros_sched_handle_no_quantum(&state, &backend, &ev);
    EXPECT_TRUE(state.active_count == 1);
    req = make_query_req(ctrl_ep, worker_b);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_NOT_FOUND);

    /* STOP removes worker A cleanly */
    req = make_stop_req(ctrl_ep, worker_a);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_OK);
    EXPECT_TRUE(mock.last_flags == MICROS_SCHED_CONTROL_FLAG_UNMANAGE);
    EXPECT_TRUE(state.active_count == 0);
    return true;
}

static int64_t mock_sched_query_load(void *ctx, struct micros_load_info *out)
{
    (void)ctx;
    memset(out, 0, sizeof(*out));
    out->version = MICROS_LOAD_INFO_VERSION;
    out->size = MICROS_LOAD_INFO_SIZE;
    out->fixed_scale = MICROS_LOAD_FIXED_SCALE;
    out->history_capacity = MICROS_LOAD_HISTORY_SLOTS;
    out->current_runnable = 3;
    out->sample_count = 42;
    out->avg_1m = 131072;
    return MICROS_SYSCALL_ABI_OK;
}

static struct micros_load_info mock_copied_load;

static int64_t mock_sched_grant_copy_to(
    void *ctx, micros_endpoint_t grantor, micros_grant_t grant, const void *src, size_t size
)
{
    (void)ctx;
    (void)grantor;
    (void)grant;
    if (size != sizeof(mock_copied_load)) {
        return MICROS_SYSCALL_ABI_RANGE;
    }
    memcpy(&mock_copied_load, src, size);
    return MICROS_SYSCALL_ABI_OK;
}

static bool test_query_load_ipc(void)
{
    struct micros_sched_state state;
    struct micros_sched_backend backend = {
        .context = NULL,
        .set_policy = NULL,
        .query_load = mock_sched_query_load,
        .grant_copy_to = mock_sched_grant_copy_to,
    };
    struct micros_ipc_message req;
    struct micros_ipc_message rep;
    micros_endpoint_t self_ep = make_endpoint(6, 1);
    micros_endpoint_t ctrl_ep = make_endpoint(3, 1);
    micros_endpoint_t caller = make_endpoint(10, 1);

    /* set_policy must be non-null for handle_request */
    backend.set_policy = mock_set_policy;
    EXPECT_TRUE(micros_sched_state_initialize(&state, self_ep, ctrl_ep));

    memset(&mock_copied_load, 0, sizeof(mock_copied_load));
    memset(&req, 0, sizeof(req));
    req.source = caller;
    req.type = MICROS_SCHED_MESSAGE_QUERY_LOAD;
    write_u32(&req.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    write_u32(&req.payload[8], 7);
    write_u32(&req.payload[12], MICROS_LOAD_INFO_SIZE);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_OK);
    EXPECT_TRUE(read_u32(&rep.payload[16]) == 3);
    EXPECT_TRUE(read_u64(&rep.payload[24]) == 42);
    EXPECT_TRUE(mock_copied_load.current_runnable == 3 && mock_copied_load.avg_1m == 131072);

    /* Malformed size rejected */
    write_u32(&req.payload[12], 64);
    micros_sched_handle_request(&state, &backend, &req, &rep);
    EXPECT_TRUE(reply_code(&rep) == MICROS_SCHED_RESULT_MALFORMED);
    return true;
}

int main(void)
{
    if (
        !test_validation_and_access()
        || !test_lifecycle_decay_balance_and_cleanup()
        || !test_query_load_ipc()
    ) {
        return 1;
    }
    return 0;
}

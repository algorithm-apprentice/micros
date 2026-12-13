#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kernel/perf/perf_core.h"
#include "kernel/scheduler/sched_control_core.h"
#include "micros/endpoint.h"
#include "micros/ipc.h"
#include "micros/kernel_objects.h"
#include "micros/perf.h"
#include "micros/pm.h"
#include "micros/sched.h"
#include "micros/syscall_abi.h"
#include "servers/sched/sched_core.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

static micros_endpoint_t make_ep(uint32_t slot, uint32_t gen)
{
    return (gen << MICROS_ENDPOINT_SLOT_BITS) | slot;
}

static void write_u32_le(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)v;
    dst[1] = (uint8_t)(v >> 8);
    dst[2] = (uint8_t)(v >> 16);
    dst[3] = (uint8_t)(v >> 24);
}

static uint32_t read_u32_le(const uint8_t *src)
{
    return (uint32_t)src[0]
        | ((uint32_t)src[1] << 8)
        | ((uint32_t)src[2] << 16)
        | ((uint32_t)src[3] << 24);
}

static bool test_counters_and_snapshot(void)
{
    static struct micros_perf_state st;
    static struct micros_kernel_objects objs;
    struct micros_perf_snapshot snap;

    memset(&objs, 0, sizeof(objs));
    for (size_t h = 0U; h < 4U; ++h) {
        objs.harts[h].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
        objs.harts[h].hardware_id = h;
    }
    objs.processes[0].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    objs.processes[1].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    objs.threads[0].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    objs.threads[0].runtime_flags = 0U;
    objs.threads[1].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    objs.threads[1].runtime_flags = 0U;
    objs.threads[2].slot_state = MICROS_KERNEL_OBJECT_SLOT_LIVE;
    objs.threads[2].runtime_flags = MICROS_THREAD_RTS_IPC_RECEIVE;

    micros_perf_initialize(&st, UINT64_C(1000));
    micros_perf_record_syscall(&st, 0U, MICROS_SYSCALL_ABI_CALL);
    micros_perf_record_syscall(&st, 1U, MICROS_SYSCALL_ABI_CALL);
    micros_perf_record_syscall(&st, 2U, MICROS_SYSCALL_ABI_VM_DYNAMIC);
    micros_perf_record_syscall(&st, 3U, 999U); /* out of range -> slot 0 */
    micros_perf_record_ext_irq(&st, 0U);
    micros_perf_record_soft_irq(&st, 1U);
    micros_perf_record_context_switch(&st, 2U);
    micros_perf_record_page_fault(&st, 3U);
    micros_perf_record_tlb_shootdown(&st, 1U);

    /* Timer ticks while sampler disabled: counters advance, ring stays empty. */
    micros_perf_record_timer_tick(&st, 0U, 0U, UINT64_C(2000), 0x40001000U, 0x40002000U, make_ep(1U, 1U), 0U, MICROS_PERF_SAMPLE_USER);
    micros_perf_record_timer_tick(&st, 1U, 1U, UINT64_C(2100), 0x80200000U, 0x80200100U, make_ep(2U, 1U), 1U, MICROS_PERF_SAMPLE_KERNEL);
    micros_perf_record_timer_tick(&st, 2U, 2U, UINT64_C(2200), 0x80200500U, 0U, MICROS_ENDPOINT_NONE, 0U, MICROS_PERF_SAMPLE_IDLE);

    CHECK(micros_perf_snapshot(&st, &objs, UINT64_C(3000), &snap));
    CHECK(snap.version == MICROS_PERF_VERSION);
    CHECK(snap.size == MICROS_PERF_SNAPSHOT_SIZE);
    CHECK(snap.hart_count == 4U);
    CHECK(snap.sampler_enabled == 0U);
    CHECK(snap.buffered_samples == 0U);
    CHECK(snap.total_samples == 0U);
    CHECK(snap.uptime_ns == UINT64_C(2000) * MICROS_CLOCK_NS_PER_TICK);
    CHECK(snap.live_processes == 2U);
    CHECK(snap.live_threads == 3U);
    CHECK(snap.runnable_threads == 2U);
    CHECK(snap.blocked_threads == 1U);
    CHECK(snap.syscall_counts[MICROS_SYSCALL_ABI_CALL] == 2U);
    CHECK(snap.syscall_counts[MICROS_SYSCALL_ABI_VM_DYNAMIC] == 1U);
    CHECK(snap.syscall_counts[0] == 1U);
    CHECK(snap.harts[0].user_ticks == 1U && snap.harts[0].timer_irqs == 1U && snap.harts[0].ext_irqs == 1U && snap.harts[0].syscalls == 1U);
    CHECK(snap.harts[1].kernel_ticks == 1U && snap.harts[1].soft_irqs == 1U && snap.harts[1].tlb_shootdowns == 1U);
    CHECK(snap.harts[2].idle_ticks == 1U && snap.harts[2].context_switches == 1U);
    CHECK(snap.harts[3].page_faults == 1U && snap.harts[3].syscalls == 1U);

    /* Review regression (Finding #2): thread_enter/idle_enter accuracy */
    {
        struct micros_thread_handle tA = { .slot = 1U, .generation = 1U };
        struct micros_thread_handle tB = { .slot = 2U, .generation = 1U };
        uint64_t base_cs = st.harts[0].context_switches;

        micros_perf_record_thread_enter(&st, 0U, tA); /* idle -> A (+1) */
        CHECK(st.harts[0].context_switches == base_cs + 1U);
        micros_perf_record_thread_enter(&st, 0U, tA); /* A -> A same-thread IPC (+0) */
        CHECK(st.harts[0].context_switches == base_cs + 1U);
        micros_perf_record_thread_enter(&st, 0U, tB); /* A -> B (+1) */
        CHECK(st.harts[0].context_switches == base_cs + 2U);
        micros_perf_record_idle_enter(&st, 0U);       /* B -> idle (+1) */
        CHECK(st.harts[0].context_switches == base_cs + 3U);
        micros_perf_record_idle_enter(&st, 0U);       /* idle -> idle (+0) */
        CHECK(st.harts[0].context_switches == base_cs + 3U);
        micros_perf_record_thread_enter(&st, 0U, tA); /* idle -> A (+1) */
        CHECK(st.harts[0].context_switches == base_cs + 4U);
    }
    return true;
}

static bool test_sampler_filtering_ring_and_atomic_drain(void)
{
    static struct micros_perf_state st;
    struct micros_perf_control_req req;
    struct micros_perf_sample_batch batch;
    micros_endpoint_t ep1 = make_ep(5U, 2U);
    micros_endpoint_t ep2 = make_ep(6U, 3U);

    micros_perf_initialize(&st, UINT64_C(100));

    /* Reject malformed control requests */
    memset(&req, 0, sizeof(req));
    req.version = 99U;
    req.op = MICROS_PERF_CTL_START;
    CHECK(!micros_perf_control(&st, &req));

    memset(&req, 0, sizeof(req));
    req.version = MICROS_PERF_VERSION;
    req.op = MICROS_PERF_CTL_START;
    req.period_ticks = MICROS_PERF_PERIOD_MAX + 1U;
    CHECK(!micros_perf_control(&st, &req));

    req.period_ticks = 1U;
    req.flags = 0x80U;
    CHECK(!micros_perf_control(&st, &req));

    req.flags = MICROS_PERF_SAMPLE_USER;
    req.target_endpoint = make_ep(MICROS_PROCESS_CAPACITY, 1U); /* out-of-range slot */
    CHECK(!micros_perf_control(&st, &req));

    /* Valid filtered start: period=2, USER only, target=ep1 */
    req.period_ticks = 2U;
    req.flags = MICROS_PERF_SAMPLE_USER;
    req.target_endpoint = ep1;
    CHECK(micros_perf_control(&st, &req));

    /* Tick 1 (div=1 < 2 -> skipped), Tick 2 (div=2 -> accepted!), Tick 3 (skipped), Tick 4 (ep2 -> filtered),
     * Tick 5 (skipped), Tick 6 (KERNEL -> filtered), Tick 7 (skipped), Tick 8 (ep1 USER -> accepted!) */
    micros_perf_record_timer_tick(&st, 0U, 0U, 200U, 0x40001000U, 0x40000100U, ep1, 1U, MICROS_PERF_SAMPLE_USER);
    micros_perf_record_timer_tick(&st, 0U, 0U, 210U, 0x40001004U, 0x40000104U, ep1, 1U, MICROS_PERF_SAMPLE_USER);
    micros_perf_record_timer_tick(&st, 0U, 0U, 220U, 0x40001008U, 0x40000108U, ep1, 1U, MICROS_PERF_SAMPLE_USER);
    micros_perf_record_timer_tick(&st, 0U, 0U, 230U, 0x4000100cU, 0x4000010cU, ep2, 2U, MICROS_PERF_SAMPLE_USER);
    micros_perf_record_timer_tick(&st, 0U, 0U, 240U, 0x40001010U, 0x40000110U, ep1, 1U, MICROS_PERF_SAMPLE_USER);
    micros_perf_record_timer_tick(&st, 0U, 0U, 250U, 0x80200000U, 0x80200004U, ep1, 1U, MICROS_PERF_SAMPLE_KERNEL);
    micros_perf_record_timer_tick(&st, 0U, 0U, 260U, 0x40001014U, 0x40000114U, ep1, 1U, MICROS_PERF_SAMPLE_USER);
    micros_perf_record_timer_tick(&st, 0U, 0U, 270U, 0x40001018U, 0x40000118U, ep1, 1U, MICROS_PERF_SAMPLE_USER);

    /* Peek without commit must not advance ring */
    CHECK(micros_perf_drain_peek(&st, MICROS_PERF_DRAIN_MAX, &batch));
    CHECK(batch.count == 2U && batch.remaining == 0U && batch.total_samples == 2U && batch.dropped_samples == 0U);
    CHECK(batch.samples[0].seq == 1U && batch.samples[0].pc == 0x40001004U && batch.samples[0].ra == 0x40000104U);
    CHECK(batch.samples[1].seq == 2U && batch.samples[1].pc == 0x40001018U && batch.samples[1].ra == 0x40000118U);
    CHECK(st.ring_count == 2U);

    CHECK(micros_perf_drain_commit(&st, 1U));
    CHECK(micros_perf_drain_peek(&st, MICROS_PERF_DRAIN_MAX, &batch));
    CHECK(batch.count == 1U && batch.samples[0].seq == 2U);
    CHECK(micros_perf_drain_commit(&st, 1U));
    CHECK(st.ring_count == 0U);

    /* Overflow test: reset, start period=1 ALL ANY, push 600 samples into 512-entry ring */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_PERF_VERSION;
    req.op = MICROS_PERF_CTL_RESET;
    CHECK(micros_perf_control(&st, &req));

    req.op = MICROS_PERF_CTL_START;
    req.period_ticks = 1U;
    req.flags = MICROS_PERF_SAMPLE_ALL_MASK;
    req.target_endpoint = MICROS_ENDPOINT_ANY;
    CHECK(micros_perf_control(&st, &req));

    for (uint32_t i = 0U; i < 600U; ++i) {
        micros_perf_record_timer_tick(
            &st, i % 4U, i % 4U, 1000U + i,
            UINT64_C(0x40001000) + (uint64_t)i * 4U,
            UINT64_C(0x40002000) + (uint64_t)i * 4U,
            ep1, (uint8_t)(i % 8U), MICROS_PERF_SAMPLE_USER
        );
    }
    CHECK(st.total_samples == 600U);
    CHECK(st.dropped_samples == 600U - MICROS_PERF_SAMPLE_RING_CAPACITY);
    CHECK(st.ring_count == MICROS_PERF_SAMPLE_RING_CAPACITY);

    /* Drain all 512 remaining samples in batches of 32 and verify chronological seq 89..600 */
    uint64_t expected_seq = 600U - MICROS_PERF_SAMPLE_RING_CAPACITY + 1U;
    uint32_t drained = 0U;

    while (drained < MICROS_PERF_SAMPLE_RING_CAPACITY) {
        CHECK(micros_perf_drain_peek(&st, MICROS_PERF_DRAIN_MAX, &batch));
        CHECK(batch.count == MICROS_PERF_DRAIN_MAX);
        for (uint32_t k = 0U; k < batch.count; ++k) {
            CHECK(batch.samples[k].seq == expected_seq);
            CHECK(batch.samples[k].pc == UINT64_C(0x40001000) + (expected_seq - 1U) * 4U);
            ++expected_seq;
        }
        CHECK(micros_perf_drain_commit(&st, batch.count));
        drained += batch.count;
    }
    CHECK(st.ring_count == 0U);
    CHECK(expected_seq == 601U);

    /* Stop & reject stop with nonzero fields */
    memset(&req, 0, sizeof(req));
    req.version = MICROS_PERF_VERSION;
    req.op = MICROS_PERF_CTL_STOP;
    req.period_ticks = 1U;
    CHECK(!micros_perf_control(&st, &req));
    req.period_ticks = 0U;
    CHECK(micros_perf_control(&st, &req));
    CHECK(st.sampler_enabled == 0U);
    return true;
}

static bool test_sched_control_decode_and_ipc(void)
{
    struct micros_syscall_arguments args;
    struct micros_sched_control_request creq;

    /* Decode PERF_QUERY */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_SCHED_CONTROL;
    args.a0 = MICROS_SCHED_CONTROL_PERF_QUERY;
    args.a1 = UINT64_C(0x40010000);
    args.a2 = MICROS_PERF_SNAPSHOT_SIZE;
    CHECK(micros_sched_control_decode(&args, &creq) == MICROS_SYSCALL_ABI_OK);
    CHECK(creq.command == MICROS_SCHED_CONTROL_PERF_QUERY);

    args.a1 = UINT64_C(0x40010004); /* unaligned */
    CHECK(micros_sched_control_decode(&args, &creq) == MICROS_SYSCALL_ABI_ARGUMENT);

    /* Decode PERF_CONTROL */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_SCHED_CONTROL;
    args.a0 = MICROS_SCHED_CONTROL_PERF_CONTROL;
    args.a1 = MICROS_PERF_CTL_START;
    args.a2 = 5U;
    args.a3 = MICROS_PERF_SAMPLE_USER;
    args.a4 = MICROS_ENDPOINT_ANY;
    CHECK(micros_sched_control_decode(&args, &creq) == MICROS_SYSCALL_ABI_OK);
    CHECK(creq.perf_op == MICROS_PERF_CTL_START && creq.perf_period == 5U);

    /* Decode PERF_DRAIN */
    memset(&args, 0, sizeof(args));
    args.a7 = MICROS_SYSCALL_ABI_SCHED_CONTROL;
    args.a0 = MICROS_SCHED_CONTROL_PERF_DRAIN;
    args.a1 = UINT64_C(0x40020000);
    args.a2 = MICROS_PERF_SAMPLE_BATCH_SIZE;
    args.a3 = MICROS_PERF_DRAIN_MAX;
    CHECK(micros_sched_control_decode(&args, &creq) == MICROS_SYSCALL_ABI_OK);
    CHECK(creq.perf_max_samples == MICROS_PERF_DRAIN_MAX);

    args.a3 = MICROS_PERF_DRAIN_MAX + 1U;
    CHECK(micros_sched_control_decode(&args, &creq) == MICROS_SYSCALL_ABI_ARGUMENT);
    return true;
}

struct mock_sched_perf_env {
    struct micros_perf_state perf;
    uint8_t grant_buf[4096];
    size_t grant_len;
};

static int64_t mock_set_policy(void *ctx, micros_endpoint_t ep, uint8_t p, uint64_t q, uint32_t f)
{
    (void)ctx; (void)ep; (void)p; (void)q; (void)f;
    return MICROS_SYSCALL_ABI_OK;
}

static int64_t mock_grant_copy_to(void *ctx, micros_endpoint_t g, micros_grant_t gr, const void *src, size_t sz)
{
    struct mock_sched_perf_env *e = (struct mock_sched_perf_env *)ctx;

    (void)g;
    if (gr == 0U || sz > sizeof(e->grant_buf)) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    memcpy(e->grant_buf, src, sz);
    e->grant_len = sz;
    return MICROS_SYSCALL_ABI_OK;
}

static int64_t mock_perf_query(void *ctx, struct micros_perf_snapshot *out)
{
    struct mock_sched_perf_env *e = (struct mock_sched_perf_env *)ctx;

    return micros_perf_snapshot(&e->perf, NULL, UINT64_C(5000), out)
        ? MICROS_SYSCALL_ABI_OK : MICROS_SYSCALL_ABI_STATE;
}

static int64_t mock_perf_control(
    void *ctx, uint32_t op, uint32_t period, uint32_t flags, micros_endpoint_t target
)
{
    struct mock_sched_perf_env *e = (struct mock_sched_perf_env *)ctx;
    struct micros_perf_control_req req = {
        .version = MICROS_PERF_VERSION,
        .op = op,
        .period_ticks = period,
        .flags = flags,
        .target_endpoint = target,
    };

    return micros_perf_control(&e->perf, &req)
        ? MICROS_SYSCALL_ABI_OK : MICROS_SYSCALL_ABI_ARGUMENT;
}

static int64_t mock_perf_drain(void *ctx, struct micros_perf_sample_batch *out, uint32_t max_s)
{
    struct mock_sched_perf_env *e = (struct mock_sched_perf_env *)ctx;

    if (!micros_perf_drain_peek(&e->perf, max_s, out)) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (out->count > 0U && !micros_perf_drain_commit(&e->perf, out->count)) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static bool test_sched_service_perf_ipc(void)
{
    static struct micros_sched_state sstate;
    static struct mock_sched_perf_env env;
    struct micros_sched_backend backend = {
        .context = &env,
        .set_policy = mock_set_policy,
        .grant_copy_to = mock_grant_copy_to,
        .perf_query = mock_perf_query,
        .perf_control = mock_perf_control,
        .perf_drain = mock_perf_drain,
    };
    struct micros_ipc_message req;
    struct micros_ipc_message rep;

    memset(&env, 0, sizeof(env));
    micros_perf_initialize(&env.perf, UINT64_C(1000));
    CHECK(micros_sched_state_initialize(&sstate, make_ep(9U, 1U), make_ep(0U, 1U)));

    /* Control START via IPC */
    memset(&req, 0, sizeof(req));
    req.source = make_ep(5U, 1U);
    req.type = MICROS_SCHED_MESSAGE_PERF_CONTROL;
    write_u32_le(&req.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    write_u32_le(&req.payload[4], MICROS_PERF_CTL_START);
    write_u32_le(&req.payload[8], 1U);
    write_u32_le(&req.payload[12], MICROS_PERF_SAMPLE_ALL_MASK);
    write_u32_le(&req.payload[16], MICROS_ENDPOINT_ANY);
    micros_sched_handle_request(&sstate, &backend, &req, &rep);
    CHECK((int32_t)read_u32_le(&rep.payload[8]) == MICROS_SCHED_RESULT_OK);

    micros_perf_record_timer_tick(&env.perf, 0U, 0U, 2000U, 0x40001234U, 0x40005678U, make_ep(12U, 1U), 2U, MICROS_PERF_SAMPLE_USER);

    /* Query via IPC */
    memset(&req, 0, sizeof(req));
    req.source = make_ep(5U, 1U);
    req.type = MICROS_SCHED_MESSAGE_PERF_QUERY;
    write_u32_le(&req.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    write_u32_le(&req.payload[8], 7U);
    write_u32_le(&req.payload[12], MICROS_PERF_SNAPSHOT_SIZE);
    micros_sched_handle_request(&sstate, &backend, &req, &rep);
    CHECK((int32_t)read_u32_le(&rep.payload[8]) == MICROS_SCHED_RESULT_OK);
    CHECK(env.grant_len == MICROS_PERF_SNAPSHOT_SIZE);
    struct micros_perf_snapshot snap;

    memcpy(&snap, env.grant_buf, sizeof(snap));
    CHECK(snap.sampler_enabled == 1U && snap.buffered_samples == 1U && snap.total_samples == 1U);

    /* Drain via IPC */
    memset(&req, 0, sizeof(req));
    req.source = make_ep(5U, 1U);
    req.type = MICROS_SCHED_MESSAGE_PERF_DRAIN;
    write_u32_le(&req.payload[0], MICROS_SCHED_PROTOCOL_VERSION);
    write_u32_le(&req.payload[4], MICROS_PERF_DRAIN_MAX);
    write_u32_le(&req.payload[8], 8U);
    write_u32_le(&req.payload[12], MICROS_PERF_SAMPLE_BATCH_SIZE);
    micros_sched_handle_request(&sstate, &backend, &req, &rep);
    CHECK((int32_t)read_u32_le(&rep.payload[8]) == MICROS_SCHED_RESULT_OK);
    CHECK(read_u32_le(&rep.payload[16]) == 1U && read_u32_le(&rep.payload[20]) == 0U);
    struct micros_perf_sample_batch batch;

    memcpy(&batch, env.grant_buf, sizeof(batch));
    CHECK(batch.count == 1U && batch.samples[0].pc == 0x40001234U && batch.samples[0].ra == 0x40005678U);
    return true;
}

static uint64_t xorshift64(uint64_t *s)
{
    uint64_t x = *s;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static bool test_randomized_smp_model(void)
{
    static struct micros_perf_state st;
    static struct micros_perf_sample ref_ring[MICROS_PERF_SAMPLE_RING_CAPACITY];
    uint32_t ref_head = 0U;
    uint32_t ref_cnt = 0U;
    uint64_t ref_total = 0U;
    uint64_t ref_dropped = 0U;
    uint64_t ref_seq = 1U;
    uint64_t seed = UINT64_C(0x50455246534d5036);
    uint64_t rng = seed;
    struct micros_perf_control_req req = {
        .version = MICROS_PERF_VERSION,
        .op = MICROS_PERF_CTL_START,
        .period_ticks = 1U,
        .flags = MICROS_PERF_SAMPLE_ALL_MASK,
        .target_endpoint = MICROS_ENDPOINT_ANY,
    };

    micros_perf_initialize(&st, UINT64_C(100));
    CHECK(micros_perf_control(&st, &req));

    for (uint32_t step = 0U; step < 2000U; ++step) {
        uint64_t r = xorshift64(&rng);
        uint32_t op = (uint32_t)(r % 10U);

        if (op < 7U) {
            size_t h = (size_t)((r >> 8) % 4U);
            uint32_t mode = (op % 3U == 0U) ? MICROS_PERF_SAMPLE_USER
                : ((op % 3U == 1U) ? MICROS_PERF_SAMPLE_KERNEL : MICROS_PERF_SAMPLE_IDLE);
            uint64_t pc = UINT64_C(0x40000000) + ((r >> 16) & UINT64_C(0xfffc));
            uint64_t ra = UINT64_C(0x40010000) + ((r >> 32) & UINT64_C(0xfffc));
            micros_endpoint_t ep = make_ep((uint32_t)(1U + (step % 8U)), 1U);

            micros_perf_record_timer_tick(&st, h, (uint32_t)h, 1000U + step, pc, ra, ep, (uint8_t)h, mode);
            uint32_t widx;

            if (ref_cnt >= MICROS_PERF_SAMPLE_RING_CAPACITY) {
                widx = ref_head;
                ref_head = (ref_head + 1U) % MICROS_PERF_SAMPLE_RING_CAPACITY;
                ++ref_dropped;
            } else {
                widx = (ref_head + ref_cnt) % MICROS_PERF_SAMPLE_RING_CAPACITY;
                ++ref_cnt;
            }
            ref_ring[widx].seq = ref_seq++;
            ref_ring[widx].pc = pc;
            ref_ring[widx].ra = ra;
            ++ref_total;
        } else if (op < 9U) {
            uint32_t want = 1U + (uint32_t)((r >> 8) % MICROS_PERF_DRAIN_MAX);
            struct micros_perf_sample_batch batch;

            if (!micros_perf_drain_peek(&st, want, &batch)) {
                fprintf(stderr, "seed=0x%llx step=%u peek failed\n", (unsigned long long)seed, step);
                return false;
            }
            uint32_t exp_cnt = ref_cnt < want ? ref_cnt : want;

            if (batch.count != exp_cnt || batch.remaining != ref_cnt - exp_cnt
                || batch.total_samples != ref_total || batch.dropped_samples != ref_dropped) {
                fprintf(stderr, "seed=0x%llx step=%u batch mismatch\n", (unsigned long long)seed, step);
                return false;
            }
            for (uint32_t k = 0U; k < exp_cnt; ++k) {
                uint32_t idx = (ref_head + k) % MICROS_PERF_SAMPLE_RING_CAPACITY;

                if (batch.samples[k].seq != ref_ring[idx].seq || batch.samples[k].pc != ref_ring[idx].pc) {
                    fprintf(stderr, "seed=0x%llx step=%u sample %u mismatch\n", (unsigned long long)seed, step, k);
                    return false;
                }
            }
            if ((r & 1U) != 0U) {
                CHECK(micros_perf_drain_commit(&st, exp_cnt));
                ref_head = (ref_head + exp_cnt) % MICROS_PERF_SAMPLE_RING_CAPACITY;
                ref_cnt -= exp_cnt;
            }
        } else {
            struct micros_perf_control_req rst = {
                .version = MICROS_PERF_VERSION,
                .op = MICROS_PERF_CTL_RESET,
            };

            CHECK(micros_perf_control(&st, &rst));
            ref_head = 0U;
            ref_cnt = 0U;
            ref_total = 0U;
            ref_dropped = 0U;
            ref_seq = 1U;
        }
    }
    return true;
}

int main(void)
{
    if (
        !test_counters_and_snapshot()
        || !test_sampler_filtering_ring_and_atomic_drain()
        || !test_sched_control_decode_and_ipc()
        || !test_sched_service_perf_ipc()
        || !test_randomized_smp_model()
    ) {
        return 1;
    }
    printf("perf_core_test: ALL PASS\n");
    return 0;
}

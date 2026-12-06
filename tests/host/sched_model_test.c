#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/endpoint.h"
#include "micros/ipc.h"
#include "micros/kernel_objects.h"
#include "micros/sched.h"
#include "micros/syscall_abi.h"
#include "servers/sched/sched_core.h"

#define MODEL_STEPS 16384
#define MODEL_SLOT_POOL 12

struct ref_slot {
    bool live_in_kernel;
    uint32_t generation;
    bool managed;
    uint8_t max_priority;
    uint8_t current_priority;
    uint64_t quantum_ticks;
    uint64_t no_quantum_count;
    uint64_t balance_boost_count;
};

struct model_env {
    struct ref_slot kernel[MODEL_SLOT_POOL];
    bool inject_transient_error;
};

static uint64_t rng_next(uint64_t *state)
{
    uint64_t x = *state;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

static micros_endpoint_t make_ep(uint16_t slot, uint32_t gen)
{
    return (gen << MICROS_ENDPOINT_SLOT_BITS) | (uint32_t)slot;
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

static int64_t model_set_policy(
    void *context,
    micros_endpoint_t target_endpoint,
    uint8_t priority,
    uint64_t quantum_ticks,
    uint32_t flags
)
{
    struct model_env *env = context;
    uint16_t slot = (uint16_t)(target_endpoint & ((1u << MICROS_ENDPOINT_SLOT_BITS) - 1u));
    uint32_t gen = target_endpoint >> MICROS_ENDPOINT_SLOT_BITS;

    (void)priority;
    (void)quantum_ticks;
    (void)flags;
    if (slot < 3 || slot >= MODEL_SLOT_POOL) {
        return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
    }
    if (!env->kernel[slot].live_in_kernel || env->kernel[slot].generation != gen) {
        return MICROS_SYSCALL_ABI_DEAD_ENDPOINT;
    }
    if (env->inject_transient_error) {
        return MICROS_SYSCALL_ABI_STATE;
    }
    return MICROS_SYSCALL_ABI_OK;
}

static bool verify_invariants(
    const struct micros_sched_state *sut,
    const struct ref_slot ref[MODEL_SLOT_POOL],
    uint64_t seed,
    size_t step
)
{
    size_t counted = 0;
    size_t i;

    for (i = 0; i < sut->active_count; ++i) {
        uint16_t s = sut->active_slots[i];

        if (
            s >= MICROS_PROCESS_CAPACITY
            || !sut->slots[s].active
            || sut->slots[s].active_pos != i
        ) {
            fprintf(
                stderr,
                "seed=%llu step=%zu active_slots invariant broken at pos=%zu slot=%u\n",
                (unsigned long long)seed,
                step,
                i,
                (unsigned)s
            );
            return false;
        }
    }
    for (i = 0; i < MODEL_SLOT_POOL; ++i) {
        const struct micros_sched_slot *s = &sut->slots[i];

        if (s->active) {
            ++counted;
        }
        if (s->active != ref[i].managed) {
            fprintf(
                stderr,
                "seed=%llu step=%zu slot=%zu active mismatch sut=%d ref=%d\n",
                (unsigned long long)seed,
                step,
                i,
                (int)s->active,
                (int)ref[i].managed
            );
            return false;
        }
        if (s->active) {
            if (
                s->endpoint != make_ep((uint16_t)i, ref[i].generation)
                || s->max_priority != ref[i].max_priority
                || s->current_priority != ref[i].current_priority
                || s->quantum_ticks != ref[i].quantum_ticks
                || s->no_quantum_count != ref[i].no_quantum_count
                || s->balance_boost_count != ref[i].balance_boost_count
            ) {
                fprintf(
                    stderr,
                    "seed=%llu step=%zu slot=%zu state mismatch prio=(%u/%u vs %u/%u) nq=(%llu vs %llu) bal=(%llu vs %llu)\n",
                    (unsigned long long)seed,
                    step,
                    i,
                    (unsigned)s->max_priority,
                    (unsigned)s->current_priority,
                    (unsigned)ref[i].max_priority,
                    (unsigned)ref[i].current_priority,
                    (unsigned long long)s->no_quantum_count,
                    (unsigned long long)ref[i].no_quantum_count,
                    (unsigned long long)s->balance_boost_count,
                    (unsigned long long)ref[i].balance_boost_count
                );
                return false;
            }
        }
    }
    if (counted != sut->active_count) {
        fprintf(
            stderr,
            "seed=%llu step=%zu active_count mismatch counted=%zu sut=%u\n",
            (unsigned long long)seed,
            step,
            counted,
            (unsigned)sut->active_count
        );
        return false;
    }
    return true;
}

int main(void)
{
    const uint64_t seed = UINT64_C(0x53434845444d4f44);
    uint64_t rng = seed;
    struct micros_sched_state sut;
    struct model_env env;
    struct ref_slot ref[MODEL_SLOT_POOL];
    struct micros_sched_backend backend = {
        .context = &env,
        .set_policy = model_set_policy,
    };
    const micros_endpoint_t self_ep = make_ep(1, 1);
    const micros_endpoint_t ctrl_ep = make_ep(2, 1);
    const micros_endpoint_t unpriv_ep = make_ep(3, 1);
    size_t step;
    size_t i;

    memset(&env, 0, sizeof(env));
    memset(ref, 0, sizeof(ref));
    for (i = 3; i < MODEL_SLOT_POOL; ++i) {
        env.kernel[i].live_in_kernel = true;
        env.kernel[i].generation = 1;
        ref[i].generation = 1;
    }
    if (!micros_sched_state_initialize(&sut, self_ep, ctrl_ep)) {
        return 1;
    }

    for (step = 0; step < MODEL_STEPS; ++step) {
        uint64_t op = rng_next(&rng) % 8;
        uint16_t slot = (uint16_t)(3 + (rng_next(&rng) % (MODEL_SLOT_POOL - 3)));
        struct micros_ipc_message req;
        struct micros_ipc_message rep;
        micros_endpoint_t target = make_ep(slot, env.kernel[slot].generation);

        env.inject_transient_error = (rng_next(&rng) % 16) == 0;
        memset(&req, 0, sizeof(req));
        write_u32(&req.payload[0], MICROS_SCHED_PROTOCOL_VERSION);

        if (op == 0) {
            /* START */
            uint8_t max_p = (uint8_t)(5 + (rng_next(&rng) % 11));
            uint8_t init_p = (uint8_t)(max_p + (rng_next(&rng) % (16 - max_p)));
            uint64_t q = 10000 + (rng_next(&rng) % 100000);
            bool auth = (rng_next(&rng) % 5) != 0;

            req.source = auth ? ctrl_ep : unpriv_ep;
            req.type = MICROS_SCHED_MESSAGE_START;
            write_u32(&req.payload[8], target);
            req.payload[12] = max_p;
            req.payload[13] = init_p;
            write_u64(&req.payload[16], q);
            micros_sched_handle_request(&sut, &backend, &req, &rep);

            if (auth) {
                bool already_same = ref[slot].managed && ref[slot].generation == env.kernel[slot].generation;
                if (!already_same && env.kernel[slot].live_in_kernel && !env.inject_transient_error) {
                    ref[slot].managed = true;
                    ref[slot].generation = env.kernel[slot].generation;
                    ref[slot].max_priority = max_p;
                    ref[slot].current_priority = init_p;
                    ref[slot].quantum_ticks = q;
                    ref[slot].no_quantum_count = 0;
                    ref[slot].balance_boost_count = 0;
                }
            }
        } else if (op == 1) {
            /* STOP */
            bool auth = (rng_next(&rng) % 5) != 0;

            req.source = auth ? ctrl_ep : unpriv_ep;
            req.type = MICROS_SCHED_MESSAGE_STOP;
            write_u32(&req.payload[8], make_ep(slot, ref[slot].generation));
            micros_sched_handle_request(&sut, &backend, &req, &rep);

            if (auth && ref[slot].managed) {
                bool alive_same = env.kernel[slot].live_in_kernel
                    && env.kernel[slot].generation == ref[slot].generation;
                if (!alive_same || !env.inject_transient_error) {
                    ref[slot].managed = false;
                }
            }
        } else if (op == 2) {
            /* SET_NICE */
            uint8_t max_p = (uint8_t)(5 + (rng_next(&rng) % 11));
            uint8_t cur_p = (uint8_t)(max_p + (rng_next(&rng) % (16 - max_p)));
            uint64_t q = (rng_next(&rng) % 2) == 0 ? 0 : (10000 + (rng_next(&rng) % 100000));

            req.source = ctrl_ep;
            req.type = MICROS_SCHED_MESSAGE_SET_NICE;
            write_u32(&req.payload[8], make_ep(slot, ref[slot].generation));
            req.payload[12] = max_p;
            req.payload[13] = cur_p;
            write_u64(&req.payload[16], q);
            micros_sched_handle_request(&sut, &backend, &req, &rep);

            if (ref[slot].managed) {
                bool alive_same = env.kernel[slot].live_in_kernel
                    && env.kernel[slot].generation == ref[slot].generation;
                if (!alive_same) {
                    ref[slot].managed = false;
                } else if (!env.inject_transient_error) {
                    ref[slot].max_priority = max_p;
                    ref[slot].current_priority = cur_p;
                    if (q != 0) {
                        ref[slot].quantum_ticks = q;
                    }
                }
            }
        } else if (op == 3) {
            /* QUERY */
            req.source = (rng_next(&rng) % 2) == 0 ? ctrl_ep : unpriv_ep;
            req.type = MICROS_SCHED_MESSAGE_QUERY;
            write_u32(&req.payload[8], make_ep(slot, ref[slot].generation));
            micros_sched_handle_request(&sut, &backend, &req, &rep);

            if (ref[slot].managed) {
                if (
                    (int32_t)read_u32(&rep.payload[8]) != MICROS_SCHED_RESULT_OK
                    || rep.payload[12] != ref[slot].max_priority
                    || rep.payload[13] != ref[slot].current_priority
                    || read_u64(&rep.payload[16]) != ref[slot].quantum_ticks
                    || read_u64(&rep.payload[24]) != ref[slot].no_quantum_count
                    || read_u64(&rep.payload[32]) != ref[slot].balance_boost_count
                ) {
                    fprintf(stderr, "seed=%llu step=%zu QUERY mismatch\n", (unsigned long long)seed, step);
                    return 1;
                }
            } else if ((int32_t)read_u32(&rep.payload[8]) != MICROS_SCHED_RESULT_NOT_FOUND) {
                fprintf(stderr, "seed=%llu step=%zu QUERY expected NOT_FOUND\n", (unsigned long long)seed, step);
                return 1;
            }
        } else if (op == 4 || op == 5) {
            /* NO_QUANTUM */
            struct micros_sched_quantum_event ev;

            memset(&ev, 0, sizeof(ev));
            ev.version = MICROS_SCHED_CONTROL_VERSION;
            ev.size = MICROS_SCHED_QUANTUM_EVENT_SIZE;
            ev.endpoint = make_ep(slot, ref[slot].generation);
            micros_sched_handle_no_quantum(&sut, &backend, &ev);

            if (ref[slot].managed) {
                bool alive_same = env.kernel[slot].live_in_kernel
                    && env.kernel[slot].generation == ref[slot].generation;
                if (!alive_same) {
                    ref[slot].managed = false;
                } else if (!env.inject_transient_error) {
                    if (ref[slot].current_priority < MICROS_SCHED_USER_PRIORITY_MAX) {
                        ++ref[slot].current_priority;
                    }
                    ++ref[slot].no_quantum_count;
                }
            }
        } else if (op == 6) {
            /* BALANCE */
            micros_sched_balance_queues(&sut, &backend);
            for (i = 3; i < MODEL_SLOT_POOL; ++i) {
                if (!ref[i].managed || ref[i].current_priority <= ref[i].max_priority) {
                    continue;
                }
                if (
                    !env.kernel[i].live_in_kernel
                    || env.kernel[i].generation != ref[i].generation
                ) {
                    ref[i].managed = false;
                } else if (!env.inject_transient_error) {
                    --ref[i].current_priority;
                    ++ref[i].balance_boost_count;
                }
            }
        } else {
            /* Process exit or respawn with bumped generation */
            if (env.kernel[slot].live_in_kernel) {
                env.kernel[slot].live_in_kernel = false;
            } else {
                env.kernel[slot].live_in_kernel = true;
                ++env.kernel[slot].generation;
            }
        }

        if (!verify_invariants(&sut, ref, seed, step)) {
            return 1;
        }
    }
    return 0;
}

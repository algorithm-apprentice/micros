#include "kernel/irq/irq_core.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/platform/plic_core.h"
#include "micros/bootstrap.h"
#include "micros/endpoint.h"
#include "micros/kernel_objects.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

struct irq_test_env {
    struct kernel_objects objects;
    struct endpoint_registry registry;
    struct irq_router router;
    struct plic_controller plic;
    uint32_t plic_priorities[32];
    uint32_t plic_enable;
    uint32_t plic_threshold;
    uint32_t plic_claim_complete;
    bool external_enabled;
    bool tty_owns_uart;
    uint32_t complete_count[32];
    uint64_t notified_mask[PROCESS_CAPACITY];
    uint32_t notify_count[PROCESS_CAPACITY];
    struct irq_ops ops;
};

static bool env_plic_configure(void *ctx, uint32_t source, bool enable)
{
    struct irq_test_env *env = ctx;

    return plic_controller_configure_source(&env->plic, source, enable)
        == PLIC_OK;
}

static bool env_plic_unconfigure(void *ctx, uint32_t source)
{
    struct irq_test_env *env = ctx;

    return plic_controller_unconfigure_source(&env->plic, source)
        == PLIC_OK;
}

static bool env_plic_mask(void *ctx, uint32_t source)
{
    struct irq_test_env *env = ctx;

    return plic_controller_mask_source(&env->plic, source)
        == PLIC_OK;
}

static bool env_plic_unmask(void *ctx, uint32_t source)
{
    struct irq_test_env *env = ctx;

    return plic_controller_unmask_source(&env->plic, source)
        == PLIC_OK;
}

static bool env_plic_complete(void *ctx, uint32_t source)
{
    struct irq_test_env *env = ctx;

    /* RISC-V PLIC spec Section 7: completion is ignored if source is disabled. */
    if (source == 0 || source > IRQ_SOURCE_MAX
        || (env->plic_enable & (UINT32_C(1) << source)) == 0) {
        return false;
    }
    if (plic_controller_complete(&env->plic, source) != PLIC_OK) {
        return false;
    }
    ++env->complete_count[source];
    return true;
}

static void env_sync_external_enable(void *ctx)
{
    struct irq_test_env *env = ctx;

    env->external_enabled = plic_controller_has_enabled_sources(&env->plic);
}

static bool env_notify_endpoint(void *ctx, endpoint_t ep, uint64_t event_mask)
{
    struct irq_test_env *env = ctx;
    const struct endpoint_record *record = NULL;

    if (endpoint_resolve_active(&env->registry, &env->objects, ep, &record)
            != ENDPOINT_OK
        || record == NULL) {
        return false;
    }
    env->notified_mask[record->owner.slot] |= event_mask;
    ++env->notify_count[record->owner.slot];
    return true;
}

static bool env_source_reserved_by_tty(void *ctx, uint32_t source)
{
    struct irq_test_env *env = ctx;

    return env->tty_owns_uart && source == TTY_UART_IRQ_SOURCE;
}

static bool env_init(
    struct irq_test_env *env,
    struct process_handle procs[5],
    endpoint_t eps[5]
)
{
    struct privilege_profile profiles[5];
    struct plic_registers regs;
    struct hart_handle hart;

    memset(env, 0, sizeof(*env));
    CHECK(kernel_objects_initialize(&env->objects, 1, 1) == KERNEL_OBJECT_OK);
    CHECK(hart_register(&env->objects, 0, &hart) == KERNEL_OBJECT_OK);
    memset(profiles, 0, sizeof(profiles));
    /* Profile 1: RS (IRQ_POLICY, no static irq_mask) */
    profiles[0].id = 1;
    strcpy(profiles[0].name, "RS");
    profiles[0].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    profiles[0].kernel_operations = KERNEL_OPERATION_IRQ_POLICY;
    /* Profile 2: BLK (IRQ_CONTROL + VirtIO sources 1..8) */
    profiles[1].id = 2;
    strcpy(profiles[1].name, "BLK");
    profiles[1].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    profiles[1].irq_mask = IRQ_VIRTIO_MASK;
    profiles[1].kernel_operations =
        KERNEL_OPERATION_DEVICE_CONTROL | KERNEL_OPERATION_IRQ_CONTROL;
    /* Profile 3: DRV_B (RECEIVE capable, no static IRQ privileges -> needs RS policy) */
    profiles[2].id = 3;
    strcpy(profiles[2].name, "DRV_B");
    profiles[2].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    /* Profile 4: DRV_C (RECEIVE capable, no static IRQ privileges) */
    profiles[3].id = 4;
    strcpy(profiles[3].name, "DRV_C");
    profiles[3].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    /* Profile 5: APP (CALL only, NO RECEIVE -> cannot be granted IRQ policy!) */
    profiles[4].id = 5;
    strcpy(profiles[4].name, "APP");
    profiles[4].operations = PRIVILEGE_OPERATION_CALL;

    CHECK(endpoint_registry_initialize(&env->registry, profiles, 5) == ENDPOINT_OK);
    for (size_t i = 0; i < 5; ++i) {
        CHECK(process_create(&env->objects, &procs[i]) == KERNEL_OBJECT_OK);
        CHECK(endpoint_reserve(&env->registry, &env->objects, procs[i], &eps[i])
              == ENDPOINT_OK);
        CHECK(endpoint_install_profile(&env->registry, &env->objects, procs[i], profiles[i].id)
              == ENDPOINT_OK);
        CHECK(endpoint_activate(&env->registry, &env->objects, eps[i])
              == ENDPOINT_OK);
    }

    regs = (struct plic_registers){
        .priority = &env->plic_priorities[TTY_UART_IRQ_SOURCE],
        .priority_base = env->plic_priorities,
        .enable = &env->plic_enable,
        .threshold = &env->plic_threshold,
        .claim_complete = &env->plic_claim_complete,
    };
    CHECK(plic_controller_initialize(&env->plic, &regs) == PLIC_OK);
    irq_router_initialize(&env->router);
    env->ops = (struct irq_ops){
        .context = env,
        .plic_configure = env_plic_configure,
        .plic_unconfigure = env_plic_unconfigure,
        .plic_mask = env_plic_mask,
        .plic_unmask = env_plic_unmask,
        .plic_complete = env_plic_complete,
        .sync_external_enable = env_sync_external_enable,
        .notify_endpoint = env_notify_endpoint,
        .source_reserved_by_tty = env_source_reserved_by_tty,
    };
    CHECK(irq_router_validate(&env->router));
    return true;
}

static bool test_shared_and_exclusive_lifecycle(void)
{
    struct irq_test_env env;
    struct process_handle procs[5];
    endpoint_t eps[5];
    irq_hook_t h_blk = 0;
    irq_hook_t h_b = 0;
    irq_hook_t h_bad = 0;
    struct irq_source_info info;

    CHECK(env_init(&env, procs, eps));
    env.tty_owns_uart = true;
    CHECK(plic_controller_prepare_tty(&env.plic) == PLIC_OK);
    CHECK(plic_controller_enable_tty(&env.plic) == PLIC_OK);

    /* Negative authority checks: DRV_B unauthorized before policy; APP rejected by SET_POLICY;
     * non-policy caller cannot call SET_POLICY; BLK cannot claim source 9 (outside irq_mask)
     * or TTY-reserved source 10. */
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2], 1,
              IRQ_FLAG_SHARED, UINT64_C(1) << 16, &env.ops, &h_bad
          ) == SYSCALL_ABI_UNAUTHORIZED);
    CHECK(irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[1], eps[2],
              UINT32_C(1) << 1, &env.ops
          ) == SYSCALL_ABI_UNAUTHORIZED);
    CHECK(irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[4],
              UINT32_C(1) << 1, &env.ops
          ) == SYSCALL_ABI_UNAUTHORIZED);
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 9,
              IRQ_FLAG_SHARED, UINT64_C(1) << 16, &env.ops, &h_bad
          ) == SYSCALL_ABI_UNAUTHORIZED);
    CHECK(irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[2],
              (UINT32_C(1) << 1) | (UINT32_C(1) << TTY_UART_IRQ_SOURCE), &env.ops
          ) == SYSCALL_ABI_OK);
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2],
              TTY_UART_IRQ_SOURCE, IRQ_FLAG_SHARED,
              UINT64_C(1) << 16, &env.ops, &h_bad
          ) == SYSCALL_ABI_STATE);
    /* Bad flags / bad notify bits rejected */
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 1,
              IRQ_FLAG_SHARED | IRQ_FLAG_EXCLUSIVE,
              UINT64_C(1) << 16, &env.ops, &h_bad
          ) == SYSCALL_ABI_ARGUMENT);
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 1,
              IRQ_FLAG_SHARED, UINT64_C(1) << 3, &env.ops, &h_bad
          ) == SYSCALL_ABI_ARGUMENT);

    /* Shared registration: BLK + DRV_B on source 1; exclusive conflict rejected. */
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 1,
              IRQ_FLAG_SHARED, UINT64_C(1) << 16, &env.ops, &h_blk
          ) == SYSCALL_ABI_OK && h_blk != 0);
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2], 1,
              IRQ_FLAG_EXCLUSIVE, UINT64_C(1) << 17, &env.ops, &h_bad
          ) == SYSCALL_ABI_STATE);
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2], 1,
              IRQ_FLAG_SHARED, UINT64_C(1) << 17, &env.ops, &h_b
          ) == SYSCALL_ABI_OK && h_b != 0);
    /* Duplicate notify_bit on same source by same owner rejected */
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 1,
              IRQ_FLAG_SHARED, UINT64_C(1) << 16, &env.ops, &h_bad
          ) == SYSCALL_ABI_STATE);
    CHECK((env.plic_enable & (UINT32_C(1) << 1)) != 0
          && (env.plic_enable & (UINT32_C(1) << TTY_UART_IRQ_SOURCE)) != 0
          && irq_router_validate(&env.router)
          && plic_controller_validate(&env.plic) == PLIC_OK);

    /* Dispatch source 1: masks source 1, notifies BOTH BLK and DRV_B, holds PLIC complete. */
    CHECK(irq_router_dispatch_claimed(
              &env.router, &env.registry, &env.objects, 1, &env.ops
          ) == IRQ_DISPATCH_HANDLED);
    CHECK((env.plic_enable & (UINT32_C(1) << 1)) == 0
          && (env.plic_enable & (UINT32_C(1) << TTY_UART_IRQ_SOURCE)) != 0
          && env.notified_mask[procs[1].slot] == (UINT64_C(1) << 16)
          && env.notified_mask[procs[2].slot] == (UINT64_C(1) << 17)
          && env.complete_count[1] == 0);
    CHECK(irq_router_query(
              &env.router, &env.registry, &env.objects, procs[0], eps[0], 1, &info
          ) == SYSCALL_ABI_OK
          && info.phase == IRQ_SOURCE_IN_SERVICE
          && info.route_count == 2 && info.pending_acks == 2 && info.claim_generation == 1);

    /* QUERY authorization: RS (IRQ_POLICY) may query any source; BLK (IRQ_CONTROL) may query
     * sources in its irq_mask (1..8) but NOT unauthorized source 9; DRV_B only sources in policy. */
    CHECK(irq_router_query(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 1, &info
          ) == SYSCALL_ABI_OK
          && info.phase == IRQ_SOURCE_IN_SERVICE);
    CHECK(irq_router_query(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 9, &info
          ) == SYSCALL_ABI_UNAUTHORIZED);
    CHECK(irq_router_query(
              &env.router, &env.registry, &env.objects, procs[2], eps[2], 1, &info
          ) == SYSCALL_ABI_OK);
    CHECK(irq_router_query(
              &env.router, &env.registry, &env.objects, procs[2], eps[2], 2, &info
          ) == SYSCALL_ABI_UNAUTHORIZED);
    CHECK(irq_router_query(
              &env.router, &env.registry, &env.objects, procs[0], eps[0], 9, &info
          ) == SYSCALL_ABI_OK);

    /* Wrong owner cannot reenable/mask/unregister another driver's hook. */
    CHECK(irq_router_reenable(&env.router, procs[2], eps[2], h_blk, &env.ops)
          == SYSCALL_ABI_UNAUTHORIZED);
    CHECK(irq_router_unregister(&env.router, procs[2], eps[2], h_blk, &env.ops)
          == SYSCALL_ABI_UNAUTHORIZED);

    /* First driver reenables -> pending_acks drops to 1, PLIC still NOT completed! */
    CHECK(irq_router_reenable(&env.router, procs[1], eps[1], h_blk, &env.ops)
          == SYSCALL_ABI_OK);
    CHECK(env.complete_count[1] == 0 && (env.plic_enable & (UINT32_C(1) << 1)) == 0);
    /* Double reenable rejected */
    CHECK(irq_router_reenable(&env.router, procs[1], eps[1], h_blk, &env.ops)
          == SYSCALL_ABI_STATE);

    /* Second driver reenables -> pending_acks == 0 -> PLIC completed and re-enabled! */
    CHECK(irq_router_reenable(&env.router, procs[2], eps[2], h_b, &env.ops)
          == SYSCALL_ABI_OK);
    CHECK(env.complete_count[1] == 1 && (env.plic_enable & (UINT32_C(1) << 1)) != 0
          && irq_router_validate(&env.router)
          && plic_controller_validate(&env.plic) == PLIC_OK);

    /* Crash/detach mid-service: dispatch again, BLK reenables, DRV_B detaches -> PLIC completes
     * and BLK stays armed without starvation! */
    env.notified_mask[procs[1].slot] = 0;
    env.notified_mask[procs[2].slot] = 0;
    CHECK(irq_router_dispatch_claimed(
              &env.router, &env.registry, &env.objects, 1, &env.ops
          ) == IRQ_DISPATCH_HANDLED);
    CHECK(irq_router_reenable(&env.router, procs[1], eps[1], h_blk, &env.ops)
          == SYSCALL_ABI_OK);
    CHECK(env.complete_count[1] == 1);
    CHECK(irq_router_detach_endpoint(&env.router, eps[2], &env.ops));
    CHECK(env.complete_count[1] == 2 && (env.plic_enable & (UINT32_C(1) << 1)) != 0
          && irq_router_validate(&env.router)
          && plic_controller_validate(&env.plic) == PLIC_OK);
    /* Stale handle h_b rejected cleanly */
    CHECK(irq_router_reenable(&env.router, procs[2], eps[2], h_b, &env.ops)
          == SYSCALL_ABI_STATE);
    /* DRV_B lost dynamic policy on detach -> cannot re-register */
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2], 1,
              IRQ_FLAG_SHARED, UINT64_C(1) << 17, &env.ops, &h_bad
          ) == SYSCALL_ABI_UNAUTHORIZED);

    /* Policy revocation mid-service: grant DRV_C, register, dispatch, RS revokes -> cleans up */
    irq_hook_t h_c = 0;
    CHECK(irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[3],
              UINT32_C(1) << 1, &env.ops
          ) == SYSCALL_ABI_OK);
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[3], eps[3], 1,
              IRQ_FLAG_SHARED, UINT64_C(1) << 18, &env.ops, &h_c
          ) == SYSCALL_ABI_OK);
    CHECK(irq_router_dispatch_claimed(
              &env.router, &env.registry, &env.objects, 1, &env.ops
          ) == IRQ_DISPATCH_HANDLED);
    CHECK(irq_router_reenable(&env.router, procs[1], eps[1], h_blk, &env.ops)
          == SYSCALL_ABI_OK);
    CHECK(irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[3], 0, &env.ops
          ) == SYSCALL_ABI_OK);
    CHECK(env.complete_count[1] == 3 && (env.plic_enable & (UINT32_C(1) << 1)) != 0);

    /* Unregister last hook on source 1 -> unconfigured cleanly, TTY unaffected! */
    CHECK(irq_router_unregister(&env.router, procs[1], eps[1], h_blk, &env.ops)
          == SYSCALL_ABI_OK);
    CHECK(env.plic_priorities[1] == 0
          && env.plic_enable == (UINT32_C(1) << TTY_UART_IRQ_SOURCE)
          && irq_router_validate(&env.router)
          && plic_controller_validate(&env.plic) == PLIC_OK);
    return true;
}

static uint64_t rng_next(uint64_t *s)
{
    uint64_t x = *s;

    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *s = x;
    return x * UINT64_C(2685821657736338717);
}

enum ref_hook_state {
    REF_HOOK_ENABLED = 1,
    REF_HOOK_MASKED = 2,
    REF_HOOK_AWAITING = 3,
};

struct ref_hook {
    irq_hook_t handle;
    size_t owner_idx;
    uint32_t source;
    uint32_t flags;
    uint64_t notify_bit;
    enum ref_hook_state state;
};

struct ref_source {
    uint32_t phase;
    bool exclusive;
    uint32_t route_count;
    uint32_t pending_acks;
    uint32_t claim_generation;
    uint32_t delivered_count;
    uint32_t complete_count;
};

struct ref_irq_model {
    uint32_t static_mask[5];
    uint32_t policy_mask[5];
    struct ref_hook hooks[IRQ_HOOK_CAPACITY];
    size_t hook_count;
    struct ref_source sources[IRQ_SOURCE_MAX + 1U];
    uint64_t notified_mask[5];
    uint32_t notify_count[5];
};

struct model_trace_entry {
    unsigned step;
    unsigned op;
    size_t owner_idx;
    uint32_t src;
    uint32_t arg;
};

static bool ref_authorized(
    const struct ref_irq_model *m,
    size_t owner_idx,
    uint32_t source
)
{
    uint32_t bit = UINT32_C(1) << source;

    return ((m->static_mask[owner_idx] | m->policy_mask[owner_idx]) & bit) != 0;
}

static bool ref_source_has_enabled(const struct ref_irq_model *m, uint32_t source)
{
    for (size_t i = 0; i < m->hook_count; ++i) {
        if (m->hooks[i].source == source && m->hooks[i].state == REF_HOOK_ENABLED) {
            return true;
        }
    }
    return false;
}

static void ref_reconcile_source(struct ref_irq_model *m, uint32_t source)
{
    struct ref_source *s = &m->sources[source];
    bool any_enabled = ref_source_has_enabled(m, source);

    if (s->phase == IRQ_SOURCE_IN_SERVICE) {
        if (s->pending_acks > 0) {
            return;
        }
        ++s->complete_count;
        if (s->route_count == 0) {
            s->phase = IRQ_SOURCE_UNROUTED;
            s->exclusive = false;
        } else if (any_enabled) {
            s->phase = IRQ_SOURCE_ARMED;
        } else {
            s->phase = IRQ_SOURCE_MASKED;
        }
        return;
    }
    if (s->route_count == 0) {
        s->phase = IRQ_SOURCE_UNROUTED;
        s->exclusive = false;
    } else if (any_enabled) {
        s->phase = IRQ_SOURCE_ARMED;
    } else {
        s->phase = IRQ_SOURCE_MASKED;
    }
}

static void ref_remove_hook_at(struct ref_irq_model *m, size_t idx)
{
    struct ref_source *s = &m->sources[m->hooks[idx].source];

    if (m->hooks[idx].state == REF_HOOK_AWAITING && s->pending_acks > 0) {
        --s->pending_acks;
    }
    --s->route_count;
    m->hooks[idx] = m->hooks[--m->hook_count];
}

static void dump_model_trace(
    uint64_t seed,
    unsigned step,
    const char *reason,
    const struct model_trace_entry trace[32],
    size_t trace_count
)
{
    size_t start = trace_count > 32 ? trace_count - 32 : 0;

    fprintf(stderr, "irq reference model mismatch (%s): seed=0x%llx step=%u\n",
            reason, (unsigned long long)seed, step);
    for (size_t i = start; i < trace_count; ++i) {
        const struct model_trace_entry *e = &trace[i % 32];

        fprintf(stderr, "  step=%u op=%u owner=%zu src=%u arg=0x%x\n",
                e->step, e->op, e->owner_idx, e->src, e->arg);
    }
}

static bool test_randomized_irq_model(void)
{
    struct irq_test_env env;
    struct ref_irq_model ref;
    struct model_trace_entry trace[32];
    size_t trace_count = 0;
    struct process_handle procs[5];
    endpoint_t eps[5];
    const uint64_t seed = UINT64_C(0x1a90c0de20261208);
    uint64_t rng = seed;

    memset(&ref, 0, sizeof(ref));
    memset(trace, 0, sizeof(trace));
    ref.static_mask[1] = IRQ_VIRTIO_MASK;
    ref.policy_mask[2] = 0x7eU;
    ref.policy_mask[3] = 0x7eU;

    CHECK(env_init(&env, procs, eps));
    CHECK(irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[2], 0x7eU, &env.ops
          ) == SYSCALL_ABI_OK);
    CHECK(irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[3], 0x7eU, &env.ops
          ) == SYSCALL_ABI_OK);

    for (unsigned step = 0; step < 2000; ++step) {
        unsigned op = (unsigned)(rng_next(&rng) % 7U);
        size_t owner_idx = (size_t)(1U + (rng_next(&rng) % 3U)); /* BLK(1), DRV_B(2), DRV_C(3) */
        uint32_t src = (uint32_t)(1U + (rng_next(&rng) % 6U));
        uint32_t trace_arg = 0;
        const char *fail_reason = NULL;

        if (op == 0) {
            uint32_t flags = ((rng_next(&rng) & 3U) == 0)
                ? IRQ_FLAG_EXCLUSIVE : IRQ_FLAG_SHARED;
            if ((rng_next(&rng) & 3U) == 0) {
                flags |= IRQ_FLAG_START_MASKED;
            }
            uint64_t nbit = UINT64_C(1) << (16U + (rng_next(&rng) % 8U));
            irq_hook_t h = 0;
            enum syscall_abi_result expected = SYSCALL_ABI_OK;
            enum syscall_abi_result actual;
            bool dup = false;

            trace_arg = flags;
            for (size_t i = 0; i < ref.hook_count; ++i) {
                if (ref.hooks[i].source == src && ref.hooks[i].owner_idx == owner_idx
                    && ref.hooks[i].notify_bit == nbit) {
                    dup = true;
                }
            }
            if (!ref_authorized(&ref, owner_idx, src)) {
                expected = SYSCALL_ABI_UNAUTHORIZED;
            } else if (ref.sources[src].route_count > 0
                       && (ref.sources[src].exclusive
                           || (flags & IRQ_FLAG_EXCLUSIVE) != 0)) {
                expected = SYSCALL_ABI_STATE;
            } else if (ref.sources[src].route_count >= IRQ_SHARED_LIMIT) {
                expected = SYSCALL_ABI_CAPACITY;
            } else if (dup) {
                expected = SYSCALL_ABI_STATE;
            } else if (ref.hook_count >= IRQ_HOOK_CAPACITY) {
                expected = SYSCALL_ABI_CAPACITY;
            }

            actual = irq_router_register(
                &env.router, &env.registry, &env.objects,
                procs[owner_idx], eps[owner_idx], src, flags, nbit, &env.ops, &h
            );
            if (actual != expected) {
                fail_reason = "register result mismatch";
            } else if (expected == SYSCALL_ABI_OK) {
                bool start_masked = (flags & IRQ_FLAG_START_MASKED) != 0;
                struct ref_source *rs = &ref.sources[src];

                if (rs->route_count == 0) {
                    rs->phase = start_masked ? IRQ_SOURCE_MASKED : IRQ_SOURCE_ARMED;
                    rs->exclusive = (flags & IRQ_FLAG_EXCLUSIVE) != 0;
                } else if (rs->phase == IRQ_SOURCE_MASKED && !start_masked) {
                    rs->phase = IRQ_SOURCE_ARMED;
                }
                ++rs->route_count;
                ref.hooks[ref.hook_count++] = (struct ref_hook){
                    .handle = h,
                    .owner_idx = owner_idx,
                    .source = src,
                    .flags = flags,
                    .notify_bit = nbit,
                    .state = start_masked ? REF_HOOK_MASKED : REF_HOOK_ENABLED,
                };
            }
        } else if (op == 1 && ref.hook_count > 0) {
            size_t idx = (size_t)(rng_next(&rng) % ref.hook_count);
            size_t oi = ref.hooks[idx].owner_idx;
            uint32_t hsrc = ref.hooks[idx].source;
            enum syscall_abi_result actual;

            trace_arg = (uint32_t)idx;
            actual = irq_router_unregister(
                &env.router, procs[oi], eps[oi], ref.hooks[idx].handle, &env.ops
            );
            if (actual != SYSCALL_ABI_OK) {
                fail_reason = "unregister failed";
            } else {
                ref_remove_hook_at(&ref, idx);
                ref_reconcile_source(&ref, hsrc);
            }
        } else if (op == 2 && ref.hook_count > 0) {
            size_t idx = (size_t)(rng_next(&rng) % ref.hook_count);
            size_t oi = ref.hooks[idx].owner_idx;
            uint32_t hsrc = ref.hooks[idx].source;
            enum syscall_abi_result expected =
                (ref.hooks[idx].state == REF_HOOK_ENABLED)
                ? SYSCALL_ABI_STATE : SYSCALL_ABI_OK;
            enum syscall_abi_result actual;

            trace_arg = (uint32_t)idx;
            actual = irq_router_reenable(
                &env.router, procs[oi], eps[oi], ref.hooks[idx].handle, &env.ops
            );
            if (actual != expected) {
                fail_reason = "reenable result mismatch";
            } else if (expected == SYSCALL_ABI_OK) {
                if (ref.hooks[idx].state == REF_HOOK_AWAITING) {
                    --ref.sources[hsrc].pending_acks;
                }
                ref.hooks[idx].state = REF_HOOK_ENABLED;
                ref_reconcile_source(&ref, hsrc);
            }
        } else if (op == 3 && ref.hook_count > 0) {
            size_t idx = (size_t)(rng_next(&rng) % ref.hook_count);
            size_t oi = ref.hooks[idx].owner_idx;
            uint32_t hsrc = ref.hooks[idx].source;
            enum syscall_abi_result expected =
                (ref.hooks[idx].state == REF_HOOK_MASKED)
                ? SYSCALL_ABI_STATE : SYSCALL_ABI_OK;
            enum syscall_abi_result actual;

            trace_arg = (uint32_t)idx;
            actual = irq_router_mask(
                &env.router, procs[oi], eps[oi], ref.hooks[idx].handle, &env.ops
            );
            if (actual != expected) {
                fail_reason = "mask result mismatch";
            } else if (expected == SYSCALL_ABI_OK) {
                if (ref.hooks[idx].state == REF_HOOK_AWAITING) {
                    --ref.sources[hsrc].pending_acks;
                }
                ref.hooks[idx].state = REF_HOOK_MASKED;
                ref_reconcile_source(&ref, hsrc);
            }
        } else if (op == 4 && ref.sources[src].phase == IRQ_SOURCE_ARMED) {
            uint32_t claimed = 0;

            env.plic_claim_complete = src;
            if (plic_controller_claim(&env.plic, &claimed) != PLIC_OK
                || claimed != src
                || irq_router_dispatch_claimed(
                       &env.router, &env.registry, &env.objects, claimed, &env.ops
                   ) != IRQ_DISPATCH_HANDLED) {
                fail_reason = "dispatch_claimed failed";
            } else {
                struct ref_source *rs = &ref.sources[src];

                rs->phase = IRQ_SOURCE_IN_SERVICE;
                ++rs->claim_generation;
                rs->pending_acks = 0;
                for (size_t i = 0; i < ref.hook_count; ++i) {
                    if (ref.hooks[i].source == src && ref.hooks[i].state == REF_HOOK_ENABLED) {
                        ref.hooks[i].state = REF_HOOK_AWAITING;
                        ++rs->pending_acks;
                        ++rs->delivered_count;
                        ref.notified_mask[ref.hooks[i].owner_idx] |= ref.hooks[i].notify_bit;
                        ++ref.notify_count[ref.hooks[i].owner_idx];
                    }
                }
                if (rs->pending_acks == 0) {
                    ref_reconcile_source(&ref, src);
                }
            }
        } else if (op == 5 && owner_idx >= 2) {
            uint32_t mask = (uint32_t)((rng_next(&rng) & 0x3fU) << 1);

            trace_arg = mask;
            if (irq_router_set_policy(
                    &env.router, &env.registry, &env.objects,
                    procs[0], eps[owner_idx], mask, &env.ops
                ) != SYSCALL_ABI_OK) {
                fail_reason = "set_policy failed";
            } else {
                uint32_t affected = 0;

                ref.policy_mask[owner_idx] = mask;
                for (size_t i = 0; i < ref.hook_count; ) {
                    if (ref.hooks[i].owner_idx == owner_idx
                        && !ref_authorized(&ref, owner_idx, ref.hooks[i].source)) {
                        affected |= UINT32_C(1) << ref.hooks[i].source;
                        ref_remove_hook_at(&ref, i);
                    } else {
                        ++i;
                    }
                }
                for (uint32_t s = 1U; s <= 6U; ++s) {
                    if ((affected & (UINT32_C(1) << s)) != 0) {
                        ref_reconcile_source(&ref, s);
                    }
                }
            }
        } else if (op == 6 && owner_idx >= 2) {
            if (!irq_router_detach_endpoint(&env.router, eps[owner_idx], &env.ops)
                || irq_router_set_policy(
                       &env.router, &env.registry, &env.objects,
                       procs[0], eps[owner_idx], 0x7eU, &env.ops
                   ) != SYSCALL_ABI_OK) {
                fail_reason = "detach/regrant failed";
            } else {
                uint32_t affected = 0;

                for (size_t i = 0; i < ref.hook_count; ) {
                    if (ref.hooks[i].owner_idx == owner_idx) {
                        affected |= UINT32_C(1) << ref.hooks[i].source;
                        ref_remove_hook_at(&ref, i);
                    } else {
                        ++i;
                    }
                }
                for (uint32_t s = 1U; s <= 6U; ++s) {
                    if ((affected & (UINT32_C(1) << s)) != 0) {
                        ref_reconcile_source(&ref, s);
                    }
                }
                ref.policy_mask[owner_idx] = 0x7eU;
            }
        }

        trace[trace_count % 32] = (struct model_trace_entry){
            .step = step,
            .op = op,
            .owner_idx = owner_idx,
            .src = src,
            .arg = trace_arg,
        };
        ++trace_count;

        if (fail_reason == NULL) {
            uint32_t expected_enable = 0;

            if (!irq_router_validate(&env.router)
                || plic_controller_validate(&env.plic) != PLIC_OK) {
                fail_reason = "validator failed";
            }
            for (uint32_t s = 1U; fail_reason == NULL && s <= 6U; ++s) {
                struct irq_source_info info;
                const struct ref_source *rs = &ref.sources[s];
                uint32_t exp_flags =
                    (rs->exclusive ? IRQ_INFO_FLAG_EXCLUSIVE : 0U)
                    | (rs->phase == IRQ_SOURCE_ARMED
                       ? IRQ_INFO_FLAG_PLIC_ENABLED : 0U);

                if (rs->phase == IRQ_SOURCE_ARMED) {
                    expected_enable |= UINT32_C(1) << s;
                }
                if (irq_router_query(
                        &env.router, &env.registry, &env.objects,
                        procs[0], eps[0], s, &info
                    ) != SYSCALL_ABI_OK
                    || info.phase != rs->phase
                    || info.flags != exp_flags
                    || info.route_count != rs->route_count
                    || info.pending_acks != rs->pending_acks
                    || info.claim_generation != rs->claim_generation
                    || info.delivered_count != rs->delivered_count
                    || env.complete_count[s] != rs->complete_count) {
                    fail_reason = "source state mismatch vs reference";
                }
            }
            if (fail_reason == NULL
                && (env.plic_enable != expected_enable
                    || env.external_enabled != (expected_enable != 0))) {
                fail_reason = "PLIC enable / SIE.SEIE mismatch vs reference";
            }
            for (size_t oi = 1; fail_reason == NULL && oi <= 3; ++oi) {
                if (env.notified_mask[procs[oi].slot] != ref.notified_mask[oi]
                    || env.notify_count[procs[oi].slot] != ref.notify_count[oi]) {
                    fail_reason = "notification mismatch vs reference";
                }
            }
        }
        if (fail_reason != NULL) {
            dump_model_trace(seed, step, fail_reason, trace, trace_count);
            return false;
        }
    }

    for (size_t i = 1; i <= 3; ++i) {
        CHECK(irq_router_detach_endpoint(&env.router, eps[i], &env.ops));
    }
    CHECK(env.router.active_hook_count == 0
          && env.plic_enable == 0
          && !env.external_enabled
          && irq_router_validate(&env.router)
          && plic_controller_validate(&env.plic) == PLIC_OK);
    return true;
}

struct irq_smp_env {
    struct kernel_objects objects;
    struct endpoint_registry registry;
    struct irq_router router;
    struct plic_controller plic;
    uint32_t plic_priorities[64];
    uint32_t plic_enable[4][2];
    uint32_t plic_threshold[4];
    uint32_t plic_claim_complete[4];
    uint32_t rr_cursor;
    uint32_t online_mask;
    uint32_t complete_on_ctx[4];
    uint64_t notified_mask[PROCESS_CAPACITY];
    struct irq_ops ops;
};

static bool smp_plic_configure(void *ctx, uint32_t source, bool enable)
{
    struct irq_smp_env *env = ctx;

    return plic_controller_configure_source(&env->plic, source, enable) == PLIC_OK;
}

static bool smp_plic_unconfigure(void *ctx, uint32_t source)
{
    struct irq_smp_env *env = ctx;

    return plic_controller_unconfigure_source(&env->plic, source) == PLIC_OK;
}

static bool smp_plic_mask(void *ctx, uint32_t source)
{
    struct irq_smp_env *env = ctx;

    return plic_controller_mask_source(&env->plic, source) == PLIC_OK;
}

static bool smp_plic_unmask(void *ctx, uint32_t source)
{
    struct irq_smp_env *env = ctx;

    return plic_controller_unmask_source(&env->plic, source) == PLIC_OK;
}

static bool smp_plic_complete(void *ctx, uint32_t source)
{
    struct irq_smp_env *env = ctx;
    uint32_t claimed_ctx = env->plic.source_claimed_context[source];
    uint32_t target_ctx = env->plic.source_target_context[source];
    uint32_t expect_ctx = claimed_ctx < env->plic.context_count ? claimed_ctx : target_ctx;

    if (plic_controller_complete(&env->plic, source) != PLIC_OK) {
        return false;
    }
    if (expect_ctx < 4U) {
        ++env->complete_on_ctx[expect_ctx];
    }
    return true;
}

static void smp_sync_external_enable(void *ctx)
{
    (void)ctx;
}

static bool smp_notify_endpoint(void *ctx, endpoint_t ep, uint64_t mask)
{
    struct irq_smp_env *env = ctx;
    const struct endpoint_record *rec = NULL;

    if (endpoint_resolve_active(&env->registry, &env->objects, ep, &rec)
            != ENDPOINT_OK
        || rec == NULL) {
        return false;
    }
    env->notified_mask[rec->owner.slot] |= mask;
    return true;
}

static bool smp_source_reserved_by_tty(void *ctx, uint32_t source)
{
    (void)ctx;
    return source == TTY_UART_IRQ_SOURCE;
}

static bool smp_plic_set_affinity(
    void *ctx,
    uint32_t source,
    uint64_t target_hart_id,
    uint32_t *plic_ctx_out
)
{
    struct irq_smp_env *env = ctx;
    uint32_t cidx = 0U;

    if (target_hart_id >= 32U || (env->online_mask & (UINT32_C(1) << target_hart_id)) == 0U) {
        return false;
    }
    if (!plic_controller_find_context_by_hart_id(&env->plic, target_hart_id, &cidx)) {
        return false;
    }
    if (plic_controller_set_source_affinity(&env->plic, source, cidx) != PLIC_OK) {
        return false;
    }
    if (plic_ctx_out != NULL) {
        *plic_ctx_out = env->plic.contexts[cidx].context_id;
    }
    return true;
}

static bool smp_plic_get_affinity(
    void *ctx,
    uint32_t source,
    uint64_t *target_hart_id_out,
    uint32_t *plic_ctx_out
)
{
    struct irq_smp_env *env = ctx;
    uint32_t cidx = 0U;

    if (plic_controller_source_target_context(&env->plic, source, &cidx) != PLIC_OK) {
        return false;
    }
    if (target_hart_id_out != NULL) {
        *target_hart_id_out = env->plic.contexts[cidx].hart_id;
    }
    if (plic_ctx_out != NULL) {
        *plic_ctx_out = env->plic.contexts[cidx].context_id;
    }
    return true;
}

static bool smp_select_default_hart(void *ctx, uint32_t source, uint64_t *hart_id_out)
{
    struct irq_smp_env *env = ctx;
    uint32_t non_boot = env->plic.context_count > 1U ? env->plic.context_count - 1U : 0U;

    (void)source;
    if (non_boot == 0U) {
        *hart_id_out = env->plic.contexts[0].hart_id;
        return true;
    }
    for (uint32_t attempt = 0U; attempt < non_boot; ++attempt) {
        uint32_t idx = 1U + ((env->rr_cursor + attempt) % non_boot);
        uint64_t hid = env->plic.contexts[idx].hart_id;

        if (hid < 32U && (env->online_mask & (UINT32_C(1) << hid)) != 0U) {
            env->rr_cursor = (idx) % non_boot;
            *hart_id_out = hid;
            return true;
        }
    }
    *hart_id_out = env->plic.contexts[0].hart_id;
    return true;
}

static bool test_per_hart_affinity_and_in_service_migration(void)
{
    struct irq_smp_env env;
    struct privilege_profile profiles[4];
    struct process_handle procs[4];
    endpoint_t eps[4];
    struct hart_handle hart;
    struct plic_context_registers ctxs[4];
    struct plic_registers regs;
    irq_hook_t h1 = IRQ_HOOK_NONE;
    irq_hook_t h2 = IRQ_HOOK_NONE;
    struct irq_affinity_info aff;
    uint32_t claimed = 0U;

    memset(&env, 0, sizeof(env));
    memset(profiles, 0, sizeof(profiles));
    env.online_mask = 0x0fU; /* harts 0, 1, 2, 3 online */
    CHECK(kernel_objects_initialize(&env.objects, 1, 4) == KERNEL_OBJECT_OK);
    CHECK(hart_register(&env.objects, 1U, &hart) == KERNEL_OBJECT_OK);
    profiles[0].id = 1;
    strcpy(profiles[0].name, "RS");
    profiles[0].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    profiles[0].kernel_operations = KERNEL_OPERATION_IRQ_POLICY;
    profiles[1].id = 2;
    strcpy(profiles[1].name, "NET");
    profiles[1].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    profiles[1].irq_mask = IRQ_VIRTIO_MASK;
    profiles[1].kernel_operations = KERNEL_OPERATION_IRQ_CONTROL;
    profiles[2].id = 3;
    strcpy(profiles[2].name, "BLK");
    profiles[2].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    profiles[2].irq_mask = IRQ_VIRTIO_MASK;
    profiles[2].kernel_operations = KERNEL_OPERATION_IRQ_CONTROL;
    profiles[3].id = 4;
    strcpy(profiles[3].name, "APP");
    profiles[3].operations = PRIVILEGE_OPERATION_CALL;
    CHECK(endpoint_registry_initialize(&env.registry, profiles, 4) == ENDPOINT_OK);
    for (size_t i = 0; i < 4; ++i) {
        CHECK(process_create(&env.objects, &procs[i]) == KERNEL_OBJECT_OK);
        CHECK(endpoint_reserve(&env.registry, &env.objects, procs[i], &eps[i])
              == ENDPOINT_OK);
        CHECK(endpoint_install_profile(&env.registry, &env.objects, procs[i], profiles[i].id)
              == ENDPOINT_OK);
        CHECK(endpoint_activate(&env.registry, &env.objects, eps[i])
              == ENDPOINT_OK);
    }
    ctxs[0] = (struct plic_context_registers){
        .hart_id = 1U, .context_id = 3U,
        .enable = env.plic_enable[0], .threshold = &env.plic_threshold[0],
        .claim_complete = &env.plic_claim_complete[0],
    };
    ctxs[1] = (struct plic_context_registers){
        .hart_id = 0U, .context_id = 1U,
        .enable = env.plic_enable[1], .threshold = &env.plic_threshold[1],
        .claim_complete = &env.plic_claim_complete[1],
    };
    ctxs[2] = (struct plic_context_registers){
        .hart_id = 2U, .context_id = 5U,
        .enable = env.plic_enable[2], .threshold = &env.plic_threshold[2],
        .claim_complete = &env.plic_claim_complete[2],
    };
    ctxs[3] = (struct plic_context_registers){
        .hart_id = 3U, .context_id = 7U,
        .enable = env.plic_enable[3], .threshold = &env.plic_threshold[3],
        .claim_complete = &env.plic_claim_complete[3],
    };
    regs = (struct plic_registers){
        .priority = &env.plic_priorities[TTY_UART_IRQ_SOURCE],
        .priority_base = env.plic_priorities,
        .enable = env.plic_enable[0],
        .threshold = &env.plic_threshold[0],
        .claim_complete = &env.plic_claim_complete[0],
        .tty_source = TTY_UART_IRQ_SOURCE,
        .source_count = 31U,
        .context_count = 4U,
        .boot_hart_id = 1U,
        .boot_context_id = 3U,
        .contexts = ctxs,
    };
    CHECK(plic_controller_initialize(&env.plic, &regs) == PLIC_OK);
    irq_router_initialize(&env.router);
    env.ops = (struct irq_ops){
        .context = &env,
        .plic_configure = smp_plic_configure,
        .plic_unconfigure = smp_plic_unconfigure,
        .plic_mask = smp_plic_mask,
        .plic_unmask = smp_plic_unmask,
        .plic_complete = smp_plic_complete,
        .sync_external_enable = smp_sync_external_enable,
        .notify_endpoint = smp_notify_endpoint,
        .source_reserved_by_tty = smp_source_reserved_by_tty,
        .plic_set_affinity = smp_plic_set_affinity,
        .plic_get_affinity = smp_plic_get_affinity,
        .select_default_hart = smp_select_default_hart,
    };

    /* Register two dynamic sources: they spread across non-boot harts 0 (ctx 1) and 2 (ctx 5). */
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1],
              2U, IRQ_FLAG_EXCLUSIVE, UINT64_C(1) << 16, &env.ops, &h1)
          == SYSCALL_ABI_OK);
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2],
              3U, IRQ_FLAG_EXCLUSIVE, UINT64_C(1) << 17, &env.ops, &h2)
          == SYSCALL_ABI_OK);
    CHECK(env.plic_enable[1][0] == (UINT32_C(1) << 2)
          && env.plic_enable[2][0] == (UINT32_C(1) << 3)
          && env.plic_enable[0][0] == 0U);

    CHECK(irq_router_get_affinity(
              &env.router, &env.registry, &env.objects, procs[1], eps[1],
              2U, &env.ops, &aff) == SYSCALL_ABI_OK
          && aff.version == IRQ_ABI_VERSION
          && aff.source == 2U
          && aff.target_hart_id == 0U
          && aff.target_plic_context == 1U
          && aff.flags == 0U);

    /* Unauthorized application cannot set or query affinity. */
    CHECK(irq_router_set_affinity(
              &env.router, &env.registry, &env.objects, procs[3], eps[3],
              2U, 3U, &env.ops) == SYSCALL_ABI_UNAUTHORIZED);
    /* Offline hart ID is rejected with ARGUMENT; TTY-reserved source is rejected with STATE. */
    CHECK(irq_router_set_affinity(
              &env.router, &env.registry, &env.objects, procs[0], eps[0],
              2U, 7U, &env.ops) == SYSCALL_ABI_ARGUMENT);
    CHECK(irq_router_set_affinity(
              &env.router, &env.registry, &env.objects, procs[0], eps[0],
              TTY_UART_IRQ_SOURCE, 3U, &env.ops) == SYSCALL_ABI_STATE);

    /* Claim source 2 on hart 0 (ctx 1), dispatch, migrate to hart 3 (ctx 7) while IN_SERVICE. */
    env.plic_claim_complete[1] = 2U;
    CHECK(plic_controller_claim_on_context(&env.plic, 1U, &claimed) == PLIC_OK
          && claimed == 2U);
    CHECK(irq_router_dispatch_claimed_on_hart(
              &env.router, &env.registry, &env.objects, 2U, 0U, &env.ops)
          == IRQ_DISPATCH_HANDLED);
    CHECK(irq_router_set_affinity(
              &env.router, &env.registry, &env.objects, procs[0], eps[0],
              2U, 3U, &env.ops) == SYSCALL_ABI_OK);
    CHECK(irq_router_get_affinity(
              &env.router, &env.registry, &env.objects, procs[0], eps[0],
              2U, &env.ops, &aff) == SYSCALL_ABI_OK
          && aff.target_hart_id == 3U
          && aff.target_plic_context == 7U
          && aff.last_claimed_hart_id == 0U
          && aff.flags == (IRQ_AFFINITY_FLAG_CLAIMED | IRQ_AFFINITY_FLAG_EXPLICIT));

    /* Reenable completes on claiming context 1 and re-arms on new target context 3! */
    CHECK(irq_router_reenable(&env.router, procs[1], eps[1], h1, &env.ops)
          == SYSCALL_ABI_OK
          && env.complete_on_ctx[1] == 1U
          && env.plic_enable[1][0] == 0U
          && env.plic_enable[3][0] == (UINT32_C(1) << 2)
          && plic_controller_validate(&env.plic) == PLIC_OK);

    /* AUTO affinity clears EXPLICIT and selects an online hart cleanly. */
    CHECK(irq_router_set_affinity(
              &env.router, &env.registry, &env.objects, procs[0], eps[0],
              2U, IRQ_AFFINITY_AUTO, &env.ops) == SYSCALL_ABI_OK);
    CHECK(irq_router_get_affinity(
              &env.router, &env.registry, &env.objects, procs[0], eps[0],
              2U, &env.ops, &aff) == SYSCALL_ABI_OK
          && (aff.flags & IRQ_AFFINITY_FLAG_EXPLICIT) == 0U);

    /* Unregister clears routes and resets affinity cleanly. */
    CHECK(irq_router_unregister(&env.router, procs[1], eps[1], h1, &env.ops)
          == SYSCALL_ABI_OK);
    CHECK(irq_router_unregister(&env.router, procs[2], eps[2], h2, &env.ops)
          == SYSCALL_ABI_OK);

    /* Pre-pinning an UNROUTED source before REGISTER preserves explicit affinity. */
    CHECK(irq_router_set_affinity(
              &env.router, &env.registry, &env.objects, procs[0], eps[0],
              4U, 3U, &env.ops) == SYSCALL_ABI_OK);
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1],
              4U, IRQ_FLAG_EXCLUSIVE, UINT64_C(1) << 18, &env.ops, &h1)
          == SYSCALL_ABI_OK);
    CHECK(env.plic_enable[3][0] == (UINT32_C(1) << 4)
          && irq_router_get_affinity(
                 &env.router, &env.registry, &env.objects, procs[0], eps[0],
                 4U, &env.ops, &aff) == SYSCALL_ABI_OK
          && aff.target_hart_id == 3U
          && (aff.flags & IRQ_AFFINITY_FLAG_EXPLICIT) != 0U);
    CHECK(irq_router_unregister(&env.router, procs[1], eps[1], h1, &env.ops)
          == SYSCALL_ABI_OK);

    CHECK(env.router.active_hook_count == 0
          && env.plic_enable[0][0] == 0U && env.plic_enable[1][0] == 0U
          && env.plic_enable[2][0] == 0U && env.plic_enable[3][0] == 0U
          && irq_router_validate(&env.router)
          && plic_controller_validate(&env.plic) == PLIC_OK);
    return true;
}

static bool test_high_irq_sources_32_to_63(void)
{
    struct irq_smp_env env;
    struct privilege_profile profiles[3];
    struct process_handle procs[3];
    endpoint_t eps[3];
    struct hart_handle hart;
    struct plic_context_registers ctxs[2];
    struct plic_registers regs;
    irq_hook_t h32 = IRQ_HOOK_NONE;
    irq_hook_t h53 = IRQ_HOOK_NONE;
    irq_hook_t h63 = IRQ_HOOK_NONE;
    uint32_t claimed = 0U;

    memset(&env, 0, sizeof(env));
    memset(profiles, 0, sizeof(profiles));
    env.online_mask = 0x03U;
    CHECK(kernel_objects_initialize(&env.objects, 1, 2) == KERNEL_OBJECT_OK);
    CHECK(hart_register(&env.objects, 0U, &hart) == KERNEL_OBJECT_OK);
    profiles[0].id = 1;
    strcpy(profiles[0].name, "RS");
    profiles[0].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    profiles[0].kernel_operations = KERNEL_OPERATION_IRQ_POLICY;
    profiles[1].id = 2;
    strcpy(profiles[1].name, "DRV");
    profiles[1].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    profiles[1].irq_mask = (UINT64_C(1) << 32) | (UINT64_C(1) << 53);
    profiles[1].kernel_operations = KERNEL_OPERATION_IRQ_CONTROL;
    profiles[2].id = 3;
    strcpy(profiles[2].name, "DYN");
    profiles[2].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    CHECK(endpoint_registry_initialize(&env.registry, profiles, 3) == ENDPOINT_OK);
    for (size_t i = 0; i < 3; ++i) {
        CHECK(process_create(&env.objects, &procs[i]) == KERNEL_OBJECT_OK);
        CHECK(endpoint_reserve(&env.registry, &env.objects, procs[i], &eps[i]) == ENDPOINT_OK);
        CHECK(endpoint_install_profile(&env.registry, &env.objects, procs[i], profiles[i].id)
              == ENDPOINT_OK);
        CHECK(endpoint_activate(&env.registry, &env.objects, eps[i]) == ENDPOINT_OK);
    }
    ctxs[0] = (struct plic_context_registers){
        .hart_id = 0U, .context_id = 1U,
        .enable = env.plic_enable[0], .threshold = &env.plic_threshold[0],
        .claim_complete = &env.plic_claim_complete[0],
    };
    ctxs[1] = (struct plic_context_registers){
        .hart_id = 1U, .context_id = 3U,
        .enable = env.plic_enable[1], .threshold = &env.plic_threshold[1],
        .claim_complete = &env.plic_claim_complete[1],
    };
    regs = (struct plic_registers){
        .priority = &env.plic_priorities[TTY_UART_IRQ_SOURCE],
        .priority_base = env.plic_priorities,
        .enable = env.plic_enable[0],
        .threshold = &env.plic_threshold[0],
        .claim_complete = &env.plic_claim_complete[0],
        .tty_source = TTY_UART_IRQ_SOURCE,
        .source_count = 63U,
        .context_count = 2U,
        .boot_hart_id = 0U,
        .boot_context_id = 1U,
        .contexts = ctxs,
    };
    CHECK(plic_controller_initialize(&env.plic, &regs) == PLIC_OK);
    irq_router_initialize(&env.router);
    env.ops = (struct irq_ops){
        .context = &env,
        .plic_configure = smp_plic_configure,
        .plic_unconfigure = smp_plic_unconfigure,
        .plic_mask = smp_plic_mask,
        .plic_unmask = smp_plic_unmask,
        .plic_complete = smp_plic_complete,
        .sync_external_enable = smp_sync_external_enable,
        .notify_endpoint = smp_notify_endpoint,
        .source_reserved_by_tty = smp_source_reserved_by_tty,
        .plic_set_affinity = smp_plic_set_affinity,
        .plic_get_affinity = smp_plic_get_affinity,
        .select_default_hart = smp_select_default_hart,
    };

    /* Source 64 (> IRQ_SOURCE_MAX = 63) must be rejected cleanly. */
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1],
              64U, IRQ_FLAG_EXCLUSIVE, UINT64_C(1) << 16, &env.ops, &h32)
          == SYSCALL_ABI_ARGUMENT);

    /* Static driver registers PCIe INTA (32) and Cadence GEM (53) in enable word 1. */
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1],
              32U, IRQ_FLAG_EXCLUSIVE, UINT64_C(1) << 16, &env.ops, &h32)
          == SYSCALL_ABI_OK);
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1],
              53U, IRQ_FLAG_EXCLUSIVE, UINT64_C(1) << 17, &env.ops, &h53)
          == SYSCALL_ABI_OK);
    CHECK((env.plic_enable[1][1] & ((UINT32_C(1) << 0) | (UINT32_C(1) << 21)))
          == ((UINT32_C(1) << 0) | (UINT32_C(1) << 21)));

    /* Dispatch and re-enable IRQ 53 via hart 1 PLIC context. */
    env.plic_claim_complete[1] = 53U;
    CHECK(plic_controller_claim_on_context(&env.plic, 1U, &claimed) == PLIC_OK && claimed == 53U);
    CHECK(irq_router_dispatch_claimed_on_hart(
              &env.router, &env.registry, &env.objects, 53U, 1U, &env.ops)
          == IRQ_DISPATCH_HANDLED);
    CHECK(env.notified_mask[procs[1].slot] == (UINT64_C(1) << 17));
    CHECK(irq_router_reenable(&env.router, procs[1], eps[1], h53, &env.ops) == SYSCALL_ABI_OK);
    CHECK((env.plic_enable[1][1] & (UINT32_C(1) << 21)) != 0U);

    /* RS delegates source 63 via 64-bit IRQ_CONTROL_SET_POLICY, then revokes it cleanly. */
    CHECK(irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[2],
              UINT64_C(1) << 63, &env.ops)
          == SYSCALL_ABI_OK);
    CHECK(irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2],
              63U, IRQ_FLAG_EXCLUSIVE, UINT64_C(1) << 18, &env.ops, &h63)
          == SYSCALL_ABI_OK);
    CHECK((env.plic_enable[1][1] & (UINT32_C(1) << 31)) != 0U);
    CHECK(irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[2],
              0U, &env.ops)
          == SYSCALL_ABI_OK);
    CHECK((env.plic_enable[1][1] & (UINT32_C(1) << 31)) == 0U);

    CHECK(irq_router_unregister(&env.router, procs[1], eps[1], h32, &env.ops) == SYSCALL_ABI_OK);
    CHECK(irq_router_unregister(&env.router, procs[1], eps[1], h53, &env.ops) == SYSCALL_ABI_OK);
    CHECK(env.router.active_hook_count == 0U && env.plic_enable[1][1] == 0U);
    return true;
}

static uint32_t g_test_msi_mask;
static uint32_t g_test_msi_delivered;
static uint32_t g_test_complete_masked_calls;

static bool test_complete_masked_cb(void *ctx, uint32_t source)
{
    ++g_test_complete_masked_calls;
    return smp_plic_unmask(ctx, source)
        && smp_plic_complete(ctx, source)
        && smp_plic_mask(ctx, source);
}

static bool test_msi_alloc_cb(
    void *ctx,
    uint64_t target_hart_id,
    uint32_t *vector_id_out,
    uint64_t *msi_address_out
)
{
    (void)ctx;
    for (uint32_t i = 0U; i < IRQ_MSI_CAPACITY; ++i) {
        if ((g_test_msi_mask & (UINT32_C(1) << i)) == 0U) {
            g_test_msi_mask |= UINT32_C(1) << i;
            *vector_id_out = IRQ_MSI_VECTOR_BASE + i;
            *msi_address_out = UINT64_C(0x28000000) + target_hart_id * UINT64_C(0x1000);
            return true;
        }
    }
    return false;
}

static bool test_msi_free_cb(void *ctx, uint32_t vector_id)
{
    uint32_t slot;

    (void)ctx;
    if (vector_id < IRQ_MSI_VECTOR_BASE || vector_id >= IRQ_MSI_VECTOR_BASE + IRQ_MSI_CAPACITY) {
        return false;
    }
    slot = vector_id - IRQ_MSI_VECTOR_BASE;
    if ((g_test_msi_mask & (UINT32_C(1) << slot)) == 0U) {
        return false;
    }
    g_test_msi_mask &= ~(UINT32_C(1) << slot);
    return true;
}

static void test_msi_note_delivered_cb(void *ctx)
{
    (void)ctx;
    ++g_test_msi_delivered;
}

static bool test_msi_alloc_dispatch_and_cleanup(void)
{
    struct irq_smp_env env;
    struct privilege_profile profiles[4];
    struct process_handle procs[4];
    endpoint_t eps[4];
    struct hart_handle hart;
    struct plic_context_registers ctxs[2];
    struct plic_registers regs;
    struct irq_msi_info info;

    g_test_msi_mask = 0U;
    g_test_msi_delivered = 0U;
    g_test_complete_masked_calls = 0U;
    memset(&env, 0, sizeof(env));
    memset(profiles, 0, sizeof(profiles));
    env.online_mask = 0x03U;
    CHECK(kernel_objects_initialize(&env.objects, 1, 2) == KERNEL_OBJECT_OK);
    CHECK(hart_register(&env.objects, 0U, &hart) == KERNEL_OBJECT_OK);
    profiles[0].id = 1;
    strcpy(profiles[0].name, "RS");
    profiles[0].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    profiles[0].kernel_operations = KERNEL_OPERATION_IRQ_POLICY;
    profiles[1].id = 2;
    strcpy(profiles[1].name, "BLK");
    profiles[1].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    profiles[1].irq_mask = UINT64_C(1) << 32;
    profiles[1].kernel_operations = KERNEL_OPERATION_IRQ_CONTROL;
    profiles[2].id = 3;
    strcpy(profiles[2].name, "DYN");
    profiles[2].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    profiles[3].id = 4;
    strcpy(profiles[3].name, "APP");
    profiles[3].operations = PRIVILEGE_OPERATION_RECEIVE | PRIVILEGE_OPERATION_CALL;
    CHECK(endpoint_registry_initialize(&env.registry, profiles, 4) == ENDPOINT_OK);
    for (size_t i = 0; i < 4; ++i) {
        CHECK(process_create(&env.objects, &procs[i]) == KERNEL_OBJECT_OK);
        CHECK(endpoint_reserve(&env.registry, &env.objects, procs[i], &eps[i]) == ENDPOINT_OK);
        CHECK(endpoint_install_profile(&env.registry, &env.objects, procs[i], profiles[i].id)
              == ENDPOINT_OK);
        CHECK(endpoint_activate(&env.registry, &env.objects, eps[i]) == ENDPOINT_OK);
    }
    ctxs[0] = (struct plic_context_registers){
        .hart_id = 0U, .context_id = 1U,
        .enable = env.plic_enable[0], .threshold = &env.plic_threshold[0],
        .claim_complete = &env.plic_claim_complete[0],
    };
    ctxs[1] = (struct plic_context_registers){
        .hart_id = 1U, .context_id = 3U,
        .enable = env.plic_enable[1], .threshold = &env.plic_threshold[1],
        .claim_complete = &env.plic_claim_complete[1],
    };
    regs = (struct plic_registers){
        .priority = &env.plic_priorities[TTY_UART_IRQ_SOURCE],
        .priority_base = env.plic_priorities,
        .enable = env.plic_enable[0],
        .threshold = &env.plic_threshold[0],
        .claim_complete = &env.plic_claim_complete[0],
        .tty_source = TTY_UART_IRQ_SOURCE,
        .source_count = 63U,
        .context_count = 2U,
        .boot_hart_id = 0U,
        .boot_context_id = 1U,
        .contexts = ctxs,
    };
    CHECK(plic_controller_initialize(&env.plic, &regs) == PLIC_OK);
    irq_router_initialize(&env.router);
    env.ops = (struct irq_ops){
        .context = &env,
        .plic_configure = smp_plic_configure,
        .plic_unconfigure = smp_plic_unconfigure,
        .plic_mask = smp_plic_mask,
        .plic_unmask = smp_plic_unmask,
        .plic_complete = smp_plic_complete,
        .plic_complete_masked = test_complete_masked_cb,
        .sync_external_enable = smp_sync_external_enable,
        .notify_endpoint = smp_notify_endpoint,
        .plic_set_affinity = smp_plic_set_affinity,
        .plic_get_affinity = smp_plic_get_affinity,
        .select_default_hart = smp_select_default_hart,
        .msi_alloc = test_msi_alloc_cb,
        .msi_free = test_msi_free_cb,
        .msi_note_delivered = test_msi_note_delivered_cb,
    };

    /* Unprivileged APP is rejected. */
    CHECK(irq_router_alloc_msi(
              &env.router, &env.registry, &env.objects, procs[3], eps[3],
              IRQ_AFFINITY_AUTO, UINT64_C(1) << 16, &env.ops, &info)
          == SYSCALL_ABI_UNAUTHORIZED);

    /* BLK allocates MSI with IRQ_AFFINITY_AUTO -> lands on secondary hart 1. */
    CHECK(irq_router_alloc_msi(
              &env.router, &env.registry, &env.objects, procs[1], eps[1],
              IRQ_AFFINITY_AUTO, UINT64_C(1) << 16, &env.ops, &info)
          == SYSCALL_ABI_OK);
    CHECK(info.version == IRQ_ABI_VERSION
          && info.vector_id == IRQ_MSI_VECTOR_BASE
          && info.msi_data == IRQ_MSI_VECTOR_BASE
          && info.target_hart_id == 1U
          && info.msi_address == UINT64_C(0x28001000)
          && info.handle != IRQ_HOOK_NONE);
    CHECK(irq_router_handles_msi(&env.router, info.vector_id));
    CHECK(irq_router_has_enabled_sources(&env.router));
    CHECK(irq_router_validate(&env.router));

    /* Wired IRQ hook at slot 0 and MSI route at slot 0 must never alias handle spaces. */
    {
        irq_hook_t wired_h = IRQ_HOOK_NONE;

        CHECK(irq_router_register(
                  &env.router, &env.registry, &env.objects, procs[1], eps[1],
                  32U, IRQ_FLAG_EXCLUSIVE, UINT64_C(1) << 18, &env.ops, &wired_h)
              == SYSCALL_ABI_OK);
        CHECK(wired_h != info.handle);
        CHECK(irq_router_free_msi(&env.router, procs[1], eps[1], wired_h, &env.ops)
              == SYSCALL_ABI_ARGUMENT);
        CHECK(irq_router_unregister(&env.router, procs[1], eps[1], info.handle, &env.ops)
              == SYSCALL_ABI_ARGUMENT);
        /* In-service MASK uses plic_complete_masked without leaving an unmasked source. */
        {
            uint32_t c32 = 0U;
            env.plic_claim_complete[1] = 32U;
            CHECK(plic_controller_claim_on_context(&env.plic, 1U, &c32) == PLIC_OK && c32 == 32U);
            CHECK(irq_router_dispatch_claimed_on_hart(
                      &env.router, &env.registry, &env.objects, 32U, 1U, &env.ops)
                  == IRQ_DISPATCH_HANDLED);
            CHECK(irq_router_mask(&env.router, procs[1], eps[1], wired_h, &env.ops)
                  == SYSCALL_ABI_OK);
            CHECK(g_test_complete_masked_calls == 1U);
            CHECK(irq_router_unregister(&env.router, procs[1], eps[1], wired_h, &env.ops)
                  == SYSCALL_ABI_OK);
            env.notified_mask[procs[1].slot] = 0U;
        }
    }

    /* Direct MSI dispatch notifies BLK and increments delivered counter. */
    CHECK(irq_router_dispatch_msi_on_hart(
              &env.router, &env.registry, &env.objects, info.vector_id, 1U, &env.ops)
          == IRQ_DISPATCH_HANDLED);
    CHECK(env.notified_mask[procs[1].slot] == (UINT64_C(1) << 16));
    CHECK(g_test_msi_delivered == 1U);

    /* Foreign process cannot free BLK's MSI handle. */
    CHECK(irq_router_free_msi(&env.router, procs[3], eps[3], info.handle, &env.ops)
          == SYSCALL_ABI_UNAUTHORIZED);
    CHECK(irq_router_free_msi(&env.router, procs[1], eps[1], info.handle, &env.ops)
          == SYSCALL_ABI_OK);
    CHECK(g_test_msi_mask == 0U && !irq_router_has_enabled_sources(&env.router));
    CHECK(irq_router_validate(&env.router));

    /* Exhausted MSI generation quarantines the slot cleanly instead of wrapping. */
    env.router.msi_routes[0].generation = UINT32_MAX;
    CHECK(irq_router_alloc_msi(
              &env.router, &env.registry, &env.objects, procs[1], eps[1],
              1U, UINT64_C(1) << 16, &env.ops, &info) == SYSCALL_ABI_OK);
    CHECK(irq_router_free_msi(&env.router, procs[1], eps[1], info.handle, &env.ops)
          == SYSCALL_ABI_OK);
    CHECK(env.router.msi_routes[0].active == IRQ_MSI_QUARANTINED);
    CHECK(irq_router_validate(&env.router));

    /* RS-delegated dynamic driver allocates MSI and endpoint detach cleans it up automatically. */
    CHECK(irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[2],
              UINT64_C(1) << 33, &env.ops) == SYSCALL_ABI_OK);
    CHECK(irq_router_alloc_msi(
              &env.router, &env.registry, &env.objects, procs[2], eps[2],
              1U, UINT64_C(1) << 17, &env.ops, &info) == SYSCALL_ABI_OK);
    CHECK(g_test_msi_mask == 1U);
    CHECK(irq_router_detach_endpoint(&env.router, eps[2], &env.ops));
    CHECK(g_test_msi_mask == 0U && !irq_router_handles_msi(&env.router, info.vector_id));
    CHECK(irq_router_validate(&env.router));
    return true;
}

int main(void)
{
    if (
        !test_shared_and_exclusive_lifecycle()
        || !test_randomized_irq_model()
        || !test_per_hart_affinity_and_in_service_migration()
        || !test_high_irq_sources_32_to_63()
        || !test_msi_alloc_dispatch_and_cleanup()
    ) {
        return 1;
    }
    return 0;
}

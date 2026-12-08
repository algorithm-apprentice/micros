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
    struct micros_kernel_objects objects;
    struct micros_endpoint_registry registry;
    struct micros_irq_router router;
    struct micros_plic_controller plic;
    uint32_t plic_priorities[32];
    uint32_t plic_enable;
    uint32_t plic_threshold;
    uint32_t plic_claim_complete;
    bool external_enabled;
    bool tty_owns_uart;
    uint32_t complete_count[32];
    uint64_t notified_mask[MICROS_PROCESS_CAPACITY];
    uint32_t notify_count[MICROS_PROCESS_CAPACITY];
    struct micros_irq_ops ops;
};

static bool env_plic_configure(void *ctx, uint32_t source, bool enable)
{
    struct irq_test_env *env = ctx;

    return micros_plic_controller_configure_source(&env->plic, source, enable)
        == MICROS_PLIC_OK;
}

static bool env_plic_unconfigure(void *ctx, uint32_t source)
{
    struct irq_test_env *env = ctx;

    return micros_plic_controller_unconfigure_source(&env->plic, source)
        == MICROS_PLIC_OK;
}

static bool env_plic_mask(void *ctx, uint32_t source)
{
    struct irq_test_env *env = ctx;

    return micros_plic_controller_mask_source(&env->plic, source)
        == MICROS_PLIC_OK;
}

static bool env_plic_unmask(void *ctx, uint32_t source)
{
    struct irq_test_env *env = ctx;

    return micros_plic_controller_unmask_source(&env->plic, source)
        == MICROS_PLIC_OK;
}

static bool env_plic_complete(void *ctx, uint32_t source)
{
    struct irq_test_env *env = ctx;

    /* RISC-V PLIC spec Section 7: completion is ignored if source is disabled. */
    if (source == 0 || source > MICROS_IRQ_SOURCE_MAX
        || (env->plic_enable & (UINT32_C(1) << source)) == 0) {
        return false;
    }
    if (micros_plic_controller_complete(&env->plic, source) != MICROS_PLIC_OK) {
        return false;
    }
    ++env->complete_count[source];
    return true;
}

static void env_sync_external_enable(void *ctx)
{
    struct irq_test_env *env = ctx;

    env->external_enabled = micros_plic_controller_has_enabled_sources(&env->plic);
}

static bool env_notify_endpoint(void *ctx, micros_endpoint_t ep, uint64_t event_mask)
{
    struct irq_test_env *env = ctx;
    const struct micros_endpoint_record *record = NULL;

    if (micros_endpoint_resolve_active(&env->registry, &env->objects, ep, &record)
            != MICROS_ENDPOINT_OK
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

    return env->tty_owns_uart && source == MICROS_TTY_UART_IRQ_SOURCE;
}

static bool env_init(
    struct irq_test_env *env,
    struct micros_process_handle procs[5],
    micros_endpoint_t eps[5]
)
{
    struct micros_privilege_profile profiles[5];
    struct micros_plic_registers regs;
    struct micros_hart_handle hart;

    memset(env, 0, sizeof(*env));
    CHECK(micros_kernel_objects_initialize(&env->objects, 1, 1) == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_hart_register(&env->objects, 0, &hart) == MICROS_KERNEL_OBJECT_OK);
    memset(profiles, 0, sizeof(profiles));
    /* Profile 1: RS (IRQ_POLICY, no static irq_mask) */
    profiles[0].id = 1;
    strcpy(profiles[0].name, "RS");
    profiles[0].operations = MICROS_PRIVILEGE_OPERATION_RECEIVE | MICROS_PRIVILEGE_OPERATION_CALL;
    profiles[0].kernel_operations = MICROS_KERNEL_OPERATION_IRQ_POLICY;
    /* Profile 2: BLK (IRQ_CONTROL + VirtIO sources 1..8) */
    profiles[1].id = 2;
    strcpy(profiles[1].name, "BLK");
    profiles[1].operations = MICROS_PRIVILEGE_OPERATION_RECEIVE | MICROS_PRIVILEGE_OPERATION_CALL;
    profiles[1].irq_mask = MICROS_IRQ_VIRTIO_MASK;
    profiles[1].kernel_operations =
        MICROS_KERNEL_OPERATION_BLK_CONTROL | MICROS_KERNEL_OPERATION_IRQ_CONTROL;
    /* Profile 3: DRV_B (RECEIVE capable, no static IRQ privileges -> needs RS policy) */
    profiles[2].id = 3;
    strcpy(profiles[2].name, "DRV_B");
    profiles[2].operations = MICROS_PRIVILEGE_OPERATION_RECEIVE | MICROS_PRIVILEGE_OPERATION_CALL;
    /* Profile 4: DRV_C (RECEIVE capable, no static IRQ privileges) */
    profiles[3].id = 4;
    strcpy(profiles[3].name, "DRV_C");
    profiles[3].operations = MICROS_PRIVILEGE_OPERATION_RECEIVE | MICROS_PRIVILEGE_OPERATION_CALL;
    /* Profile 5: APP (CALL only, NO RECEIVE -> cannot be granted IRQ policy!) */
    profiles[4].id = 5;
    strcpy(profiles[4].name, "APP");
    profiles[4].operations = MICROS_PRIVILEGE_OPERATION_CALL;

    CHECK(micros_endpoint_registry_initialize(&env->registry, profiles, 5) == MICROS_ENDPOINT_OK);
    for (size_t i = 0; i < 5; ++i) {
        CHECK(micros_process_create(&env->objects, &procs[i]) == MICROS_KERNEL_OBJECT_OK);
        CHECK(micros_endpoint_reserve(&env->registry, &env->objects, procs[i], &eps[i])
              == MICROS_ENDPOINT_OK);
        CHECK(micros_endpoint_install_profile(&env->registry, &env->objects, procs[i], profiles[i].id)
              == MICROS_ENDPOINT_OK);
        CHECK(micros_endpoint_activate(&env->registry, &env->objects, eps[i])
              == MICROS_ENDPOINT_OK);
    }

    regs = (struct micros_plic_registers){
        .priority = &env->plic_priorities[MICROS_TTY_UART_IRQ_SOURCE],
        .priority_base = env->plic_priorities,
        .enable = &env->plic_enable,
        .threshold = &env->plic_threshold,
        .claim_complete = &env->plic_claim_complete,
    };
    CHECK(micros_plic_controller_initialize(&env->plic, &regs) == MICROS_PLIC_OK);
    micros_irq_router_initialize(&env->router);
    env->ops = (struct micros_irq_ops){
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
    CHECK(micros_irq_router_validate(&env->router));
    return true;
}

static bool test_shared_and_exclusive_lifecycle(void)
{
    struct irq_test_env env;
    struct micros_process_handle procs[5];
    micros_endpoint_t eps[5];
    micros_irq_hook_t h_blk = 0;
    micros_irq_hook_t h_b = 0;
    micros_irq_hook_t h_bad = 0;
    struct micros_irq_source_info info;

    CHECK(env_init(&env, procs, eps));
    env.tty_owns_uart = true;
    CHECK(micros_plic_controller_prepare_tty(&env.plic) == MICROS_PLIC_OK);
    CHECK(micros_plic_controller_enable_tty(&env.plic) == MICROS_PLIC_OK);

    /* Negative authority checks: DRV_B unauthorized before policy; APP rejected by SET_POLICY;
     * non-policy caller cannot call SET_POLICY; BLK cannot claim source 9 (outside irq_mask)
     * or TTY-reserved source 10. */
    CHECK(micros_irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2], 1,
              MICROS_IRQ_FLAG_SHARED, UINT64_C(1) << 16, &env.ops, &h_bad
          ) == MICROS_SYSCALL_ABI_UNAUTHORIZED);
    CHECK(micros_irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[1], eps[2],
              UINT32_C(1) << 1, &env.ops
          ) == MICROS_SYSCALL_ABI_UNAUTHORIZED);
    CHECK(micros_irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[4],
              UINT32_C(1) << 1, &env.ops
          ) == MICROS_SYSCALL_ABI_UNAUTHORIZED);
    CHECK(micros_irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 9,
              MICROS_IRQ_FLAG_SHARED, UINT64_C(1) << 16, &env.ops, &h_bad
          ) == MICROS_SYSCALL_ABI_UNAUTHORIZED);
    CHECK(micros_irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[2],
              (UINT32_C(1) << 1) | (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE), &env.ops
          ) == MICROS_SYSCALL_ABI_OK);
    CHECK(micros_irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2],
              MICROS_TTY_UART_IRQ_SOURCE, MICROS_IRQ_FLAG_SHARED,
              UINT64_C(1) << 16, &env.ops, &h_bad
          ) == MICROS_SYSCALL_ABI_STATE);
    /* Bad flags / bad notify bits rejected */
    CHECK(micros_irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 1,
              MICROS_IRQ_FLAG_SHARED | MICROS_IRQ_FLAG_EXCLUSIVE,
              UINT64_C(1) << 16, &env.ops, &h_bad
          ) == MICROS_SYSCALL_ABI_ARGUMENT);
    CHECK(micros_irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 1,
              MICROS_IRQ_FLAG_SHARED, UINT64_C(1) << 3, &env.ops, &h_bad
          ) == MICROS_SYSCALL_ABI_ARGUMENT);

    /* Shared registration: BLK + DRV_B on source 1; exclusive conflict rejected. */
    CHECK(micros_irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 1,
              MICROS_IRQ_FLAG_SHARED, UINT64_C(1) << 16, &env.ops, &h_blk
          ) == MICROS_SYSCALL_ABI_OK && h_blk != 0);
    CHECK(micros_irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2], 1,
              MICROS_IRQ_FLAG_EXCLUSIVE, UINT64_C(1) << 17, &env.ops, &h_bad
          ) == MICROS_SYSCALL_ABI_STATE);
    CHECK(micros_irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2], 1,
              MICROS_IRQ_FLAG_SHARED, UINT64_C(1) << 17, &env.ops, &h_b
          ) == MICROS_SYSCALL_ABI_OK && h_b != 0);
    /* Duplicate notify_bit on same source by same owner rejected */
    CHECK(micros_irq_router_register(
              &env.router, &env.registry, &env.objects, procs[1], eps[1], 1,
              MICROS_IRQ_FLAG_SHARED, UINT64_C(1) << 16, &env.ops, &h_bad
          ) == MICROS_SYSCALL_ABI_STATE);
    CHECK((env.plic_enable & (UINT32_C(1) << 1)) != 0
          && (env.plic_enable & (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE)) != 0
          && micros_irq_router_validate(&env.router)
          && micros_plic_controller_validate(&env.plic) == MICROS_PLIC_OK);

    /* Dispatch source 1: masks source 1, notifies BOTH BLK and DRV_B, holds PLIC complete. */
    CHECK(micros_irq_router_dispatch_claimed(
              &env.router, &env.registry, &env.objects, 1, &env.ops
          ) == MICROS_IRQ_DISPATCH_HANDLED);
    CHECK((env.plic_enable & (UINT32_C(1) << 1)) == 0
          && (env.plic_enable & (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE)) != 0
          && env.notified_mask[procs[1].slot] == (UINT64_C(1) << 16)
          && env.notified_mask[procs[2].slot] == (UINT64_C(1) << 17)
          && env.complete_count[1] == 0);
    CHECK(micros_irq_router_query(
              &env.router, &env.registry, &env.objects, procs[0], eps[0], 1, &info
          ) == MICROS_SYSCALL_ABI_OK
          && info.phase == MICROS_IRQ_SOURCE_IN_SERVICE
          && info.route_count == 2 && info.pending_acks == 2 && info.claim_generation == 1);

    /* Wrong owner cannot reenable/mask/unregister another driver's hook. */
    CHECK(micros_irq_router_reenable(&env.router, procs[2], eps[2], h_blk, &env.ops)
          == MICROS_SYSCALL_ABI_UNAUTHORIZED);
    CHECK(micros_irq_router_unregister(&env.router, procs[2], eps[2], h_blk, &env.ops)
          == MICROS_SYSCALL_ABI_UNAUTHORIZED);

    /* First driver reenables -> pending_acks drops to 1, PLIC still NOT completed! */
    CHECK(micros_irq_router_reenable(&env.router, procs[1], eps[1], h_blk, &env.ops)
          == MICROS_SYSCALL_ABI_OK);
    CHECK(env.complete_count[1] == 0 && (env.plic_enable & (UINT32_C(1) << 1)) == 0);
    /* Double reenable rejected */
    CHECK(micros_irq_router_reenable(&env.router, procs[1], eps[1], h_blk, &env.ops)
          == MICROS_SYSCALL_ABI_STATE);

    /* Second driver reenables -> pending_acks == 0 -> PLIC completed and re-enabled! */
    CHECK(micros_irq_router_reenable(&env.router, procs[2], eps[2], h_b, &env.ops)
          == MICROS_SYSCALL_ABI_OK);
    CHECK(env.complete_count[1] == 1 && (env.plic_enable & (UINT32_C(1) << 1)) != 0
          && micros_irq_router_validate(&env.router)
          && micros_plic_controller_validate(&env.plic) == MICROS_PLIC_OK);

    /* Crash/detach mid-service: dispatch again, BLK reenables, DRV_B detaches -> PLIC completes
     * and BLK stays armed without starvation! */
    env.notified_mask[procs[1].slot] = 0;
    env.notified_mask[procs[2].slot] = 0;
    CHECK(micros_irq_router_dispatch_claimed(
              &env.router, &env.registry, &env.objects, 1, &env.ops
          ) == MICROS_IRQ_DISPATCH_HANDLED);
    CHECK(micros_irq_router_reenable(&env.router, procs[1], eps[1], h_blk, &env.ops)
          == MICROS_SYSCALL_ABI_OK);
    CHECK(env.complete_count[1] == 1);
    CHECK(micros_irq_router_detach_endpoint(&env.router, eps[2], &env.ops));
    CHECK(env.complete_count[1] == 2 && (env.plic_enable & (UINT32_C(1) << 1)) != 0
          && micros_irq_router_validate(&env.router)
          && micros_plic_controller_validate(&env.plic) == MICROS_PLIC_OK);
    /* Stale handle h_b rejected cleanly */
    CHECK(micros_irq_router_reenable(&env.router, procs[2], eps[2], h_b, &env.ops)
          == MICROS_SYSCALL_ABI_STATE);
    /* DRV_B lost dynamic policy on detach -> cannot re-register */
    CHECK(micros_irq_router_register(
              &env.router, &env.registry, &env.objects, procs[2], eps[2], 1,
              MICROS_IRQ_FLAG_SHARED, UINT64_C(1) << 17, &env.ops, &h_bad
          ) == MICROS_SYSCALL_ABI_UNAUTHORIZED);

    /* Policy revocation mid-service: grant DRV_C, register, dispatch, RS revokes -> cleans up */
    micros_irq_hook_t h_c = 0;
    CHECK(micros_irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[3],
              UINT32_C(1) << 1, &env.ops
          ) == MICROS_SYSCALL_ABI_OK);
    CHECK(micros_irq_router_register(
              &env.router, &env.registry, &env.objects, procs[3], eps[3], 1,
              MICROS_IRQ_FLAG_SHARED, UINT64_C(1) << 18, &env.ops, &h_c
          ) == MICROS_SYSCALL_ABI_OK);
    CHECK(micros_irq_router_dispatch_claimed(
              &env.router, &env.registry, &env.objects, 1, &env.ops
          ) == MICROS_IRQ_DISPATCH_HANDLED);
    CHECK(micros_irq_router_reenable(&env.router, procs[1], eps[1], h_blk, &env.ops)
          == MICROS_SYSCALL_ABI_OK);
    CHECK(micros_irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[3], 0, &env.ops
          ) == MICROS_SYSCALL_ABI_OK);
    CHECK(env.complete_count[1] == 3 && (env.plic_enable & (UINT32_C(1) << 1)) != 0);

    /* Unregister last hook on source 1 -> unconfigured cleanly, TTY unaffected! */
    CHECK(micros_irq_router_unregister(&env.router, procs[1], eps[1], h_blk, &env.ops)
          == MICROS_SYSCALL_ABI_OK);
    CHECK(env.plic_priorities[1] == 0
          && env.plic_enable == (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE)
          && micros_irq_router_validate(&env.router)
          && micros_plic_controller_validate(&env.plic) == MICROS_PLIC_OK);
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

static bool test_randomized_irq_model(void)
{
    struct irq_test_env env;
    struct micros_process_handle procs[5];
    micros_endpoint_t eps[5];
    const uint64_t seed = UINT64_C(0x1a90c0de20261208);
    uint64_t rng = seed;
    micros_irq_hook_t tracked[MICROS_IRQ_HOOK_CAPACITY] = {0};
    size_t tracked_owner[MICROS_IRQ_HOOK_CAPACITY] = {0};
    size_t tracked_count = 0;

    CHECK(env_init(&env, procs, eps));
    /* Grant DRV_B and DRV_C policy for sources 1..6 */
    CHECK(micros_irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[2], 0x7eU, &env.ops
          ) == MICROS_SYSCALL_ABI_OK);
    CHECK(micros_irq_router_set_policy(
              &env.router, &env.registry, &env.objects, procs[0], eps[3], 0x7eU, &env.ops
          ) == MICROS_SYSCALL_ABI_OK);

    for (unsigned step = 0; step < 2000; ++step) {
        unsigned op = (unsigned)(rng_next(&rng) % 7U);
        size_t owner_idx = (size_t)(1U + (rng_next(&rng) % 3U)); /* BLK(1), DRV_B(2), DRV_C(3) */
        uint32_t src = (uint32_t)(1U + (rng_next(&rng) % 6U));

        if (op == 0 && tracked_count < MICROS_IRQ_HOOK_CAPACITY) {
            uint32_t flags = ((rng_next(&rng) & 3U) == 0)
                ? MICROS_IRQ_FLAG_EXCLUSIVE : MICROS_IRQ_FLAG_SHARED;
            if ((rng_next(&rng) & 3U) == 0) {
                flags |= MICROS_IRQ_FLAG_START_MASKED;
            }
            uint64_t nbit = UINT64_C(1) << (16U + (rng_next(&rng) % 8U));
            micros_irq_hook_t h = 0;

            if (micros_irq_router_register(
                    &env.router, &env.registry, &env.objects,
                    procs[owner_idx], eps[owner_idx], src, flags, nbit, &env.ops, &h
                ) == MICROS_SYSCALL_ABI_OK) {
                tracked[tracked_count] = h;
                tracked_owner[tracked_count] = owner_idx;
                ++tracked_count;
            }
        } else if (op == 1 && tracked_count > 0) {
            size_t idx = (size_t)(rng_next(&rng) % tracked_count);
            size_t oi = tracked_owner[idx];

            if (micros_irq_router_unregister(
                    &env.router, procs[oi], eps[oi], tracked[idx], &env.ops
                ) == MICROS_SYSCALL_ABI_OK) {
                tracked[idx] = tracked[--tracked_count];
                tracked_owner[idx] = tracked_owner[tracked_count];
            }
        } else if (op == 2 && tracked_count > 0) {
            size_t idx = (size_t)(rng_next(&rng) % tracked_count);
            size_t oi = tracked_owner[idx];

            (void)micros_irq_router_reenable(
                &env.router, procs[oi], eps[oi], tracked[idx], &env.ops
            );
        } else if (op == 3 && tracked_count > 0) {
            size_t idx = (size_t)(rng_next(&rng) % tracked_count);
            size_t oi = tracked_owner[idx];

            (void)micros_irq_router_mask(
                &env.router, procs[oi], eps[oi], tracked[idx], &env.ops
            );
        } else if (op == 4) {
            if (env.router.sources[src].phase == MICROS_IRQ_SOURCE_ARMED) {
                env.plic_claim_complete = src;
                uint32_t claimed = 0;

                CHECK(micros_plic_controller_claim(&env.plic, &claimed) == MICROS_PLIC_OK
                      && claimed == src);
                CHECK(micros_irq_router_dispatch_claimed(
                          &env.router, &env.registry, &env.objects, claimed, &env.ops
                      ) == MICROS_IRQ_DISPATCH_HANDLED);
            }
        } else if (op == 5 && owner_idx >= 2) {
            uint32_t mask = (uint32_t)((rng_next(&rng) & 0x3fU) << 1);

            CHECK(micros_irq_router_set_policy(
                      &env.router, &env.registry, &env.objects,
                      procs[0], eps[owner_idx], mask, &env.ops
                  ) == MICROS_SYSCALL_ABI_OK);
            /* Drop tracked entries that were revoked */
            for (size_t i = 0; i < tracked_count; ) {
                size_t slot = (size_t)(tracked[i] & 0xffU);
                uint32_t gen = (uint32_t)(tracked[i] >> 8);

                if (env.router.hooks[slot].generation != gen
                    || env.router.hooks[slot].state == MICROS_IRQ_HOOK_FREE) {
                    tracked[i] = tracked[--tracked_count];
                    tracked_owner[i] = tracked_owner[tracked_count];
                } else {
                    ++i;
                }
            }
        } else if (op == 6 && owner_idx >= 2) {
            CHECK(micros_irq_router_detach_endpoint(&env.router, eps[owner_idx], &env.ops));
            for (size_t i = 0; i < tracked_count; ) {
                if (tracked_owner[i] == owner_idx) {
                    tracked[i] = tracked[--tracked_count];
                    tracked_owner[i] = tracked_owner[tracked_count];
                } else {
                    ++i;
                }
            }
            /* Re-grant policy so future iterations keep exercising this driver */
            CHECK(micros_irq_router_set_policy(
                      &env.router, &env.registry, &env.objects,
                      procs[0], eps[owner_idx], 0x7eU, &env.ops
                  ) == MICROS_SYSCALL_ABI_OK);
        }

        if (!micros_irq_router_validate(&env.router)
            || micros_plic_controller_validate(&env.plic) != MICROS_PLIC_OK
            || env.external_enabled != micros_plic_controller_has_enabled_sources(&env.plic)) {
            fprintf(stderr, "irq model failed: seed=0x%llx step=%u op=%u src=%u\n",
                    (unsigned long long)seed, step, op, src);
            return false;
        }
    }

    for (size_t i = 1; i <= 3; ++i) {
        CHECK(micros_irq_router_detach_endpoint(&env.router, eps[i], &env.ops));
    }
    CHECK(env.router.active_hook_count == 0
          && env.plic_enable == 0
          && !env.external_enabled
          && micros_irq_router_validate(&env.router)
          && micros_plic_controller_validate(&env.plic) == MICROS_PLIC_OK);
    return true;
}

int main(void)
{
    if (!test_shared_and_exclusive_lifecycle() || !test_randomized_irq_model()) {
        return 1;
    }
    return 0;
}

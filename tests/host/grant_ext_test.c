#include "kernel/grant/grant_ext.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "micros/bootstrap.h"
#include "micros/endpoint.h"
#include "micros/grant.h"
#include "micros/kernel_objects.h"
#include "micros/scheduler_core.h"
#include "micros/syscall_abi.h"
#include "micros/user_address_space.h"

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

#define TEST_PROC_COUNT 8U
#define SIM_BASE UINT64_C(0x40000000)
#define SIM_BUF_SIZE 4096U
#define SIM_FAULT_VA UINT64_C(0x40008000)

struct sim_mem {
    uint8_t mem[TEST_PROC_COUNT][SIM_BUF_SIZE];
    bool fault_remote[TEST_PROC_COUNT];
    size_t copy_calls;
};

struct grant_env {
    struct micros_kernel_objects objects;
    struct micros_endpoint_registry registry;
    struct micros_grant_registry direct_reg;
    struct micros_grant_ext_registry ext_reg;
    struct micros_hart_handle hart;
    struct micros_process_handle procs[TEST_PROC_COUNT];
    struct micros_thread_handle threads[TEST_PROC_COUNT];
    micros_endpoint_t eps[TEST_PROC_COUNT];
    struct sim_mem sim;
};

static bool validate_all(const struct grant_env *env)
{
    return micros_grant_registry_validate(&env->direct_reg, &env->registry, &env->objects)
            == MICROS_GRANT_OK
        && micros_grant_ext_registry_validate(&env->ext_reg, &env->registry, &env->objects);
}

static bool setup_slot(struct grant_env *env, size_t i, uint8_t pid)
{
    struct micros_user_context ctx;
    uintptr_t root = UINT64_C(0x80400000) + (uintptr_t)(i * 0x10000U);
    uintptr_t stack_bottom = UINT64_C(0x80800000) + (uintptr_t)(i * 0x10000U);

    memset(&ctx, 0, sizeof(ctx));
    ctx.sepc = UINT64_C(0x100000);
    return micros_process_create(&env->objects, &env->procs[i]) == MICROS_KERNEL_OBJECT_OK
        && micros_process_attach_address_space(&env->objects, env->procs[i], root)
            == MICROS_KERNEL_OBJECT_OK
        && micros_endpoint_reserve(&env->registry, &env->objects, env->procs[i], &env->eps[i])
            == MICROS_ENDPOINT_OK
        && micros_endpoint_install_profile(&env->registry, &env->objects, env->procs[i], pid)
            == MICROS_ENDPOINT_OK
        && micros_endpoint_activate(&env->registry, &env->objects, env->eps[i])
            == MICROS_ENDPOINT_OK
        && micros_thread_create(&env->objects, env->procs[i], &env->threads[i])
            == MICROS_KERNEL_OBJECT_OK
        && micros_thread_attach_execution_context(
               &env->objects, env->threads[i],
               stack_bottom, stack_bottom + MICROS_THREAD_KERNEL_STACK_SIZE, &ctx
           ) == MICROS_KERNEL_OBJECT_OK
        && micros_thread_scheduler_admit(
               &env->objects, env->hart, env->threads[i],
               MICROS_SCHEDULER_PRIORITY_DEFAULT_USER, 100, true
           ) == MICROS_KERNEL_OBJECT_OK;
}

static bool env_init(struct grant_env *env, size_t count)
{
    struct micros_privilege_profile profiles[3];

    memset(env, 0, sizeof(*env));
    CHECK(micros_kernel_objects_initialize(&env->objects, 1, 1) == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_hart_register(&env->objects, 0, &env->hart) == MICROS_KERNEL_OBJECT_OK);

    memset(profiles, 0, sizeof(profiles));
    /* Profile 1: NORMAL (no MAGIC, no WILDCARD) */
    profiles[0].id = 1;
    strcpy(profiles[0].name, "NORMAL");
    profiles[0].operations = MICROS_PRIVILEGE_OPERATION_RECEIVE | MICROS_PRIVILEGE_OPERATION_SEND;
    profiles[0].send_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2) | (UINT32_C(1) << 3);

    /* Profile 2: MAGIC_ONLY (GRANT_MAGIC, no WILDCARD) */
    profiles[1].id = 2;
    strcpy(profiles[1].name, "MAGIC_ONLY");
    profiles[1].operations = MICROS_PRIVILEGE_OPERATION_RECEIVE;
    profiles[1].kernel_operations = MICROS_KERNEL_OPERATION_GRANT_MAGIC;

    /* Profile 3: TRUSTED_BOTH (GRANT_MAGIC | GRANT_WILDCARD) */
    profiles[2].id = 3;
    strcpy(profiles[2].name, "TRUSTED");
    profiles[2].operations = MICROS_PRIVILEGE_OPERATION_RECEIVE;
    profiles[2].kernel_operations =
        MICROS_KERNEL_OPERATION_GRANT_MAGIC | MICROS_KERNEL_OPERATION_GRANT_WILDCARD;

    CHECK(micros_endpoint_registry_initialize(&env->registry, profiles, 3) == MICROS_ENDPOINT_OK);
    CHECK(micros_grant_registry_initialize(&env->direct_reg) == MICROS_GRANT_OK);
    micros_grant_ext_registry_initialize(&env->ext_reg);

    for (size_t i = 0; i < count; ++i) {
        uint8_t pid = (i < 6) ? 1U : (i == 6 ? 2U : 3U);

        CHECK(setup_slot(env, i, pid));
        for (size_t b = 0; b < SIM_BUF_SIZE; ++b) {
            env->sim.mem[i][b] = (uint8_t)((i * 37U + b) & 0xffU);
        }
    }
    CHECK(validate_all(env));
    return true;
}

static enum micros_grant_error sim_copy_cb(
    void *ctx,
    const struct micros_grant_copy_authority *auth,
    uintptr_t local_address,
    bool *remote_fault_out
)
{
    struct sim_mem *sim = ctx;
    size_t rslot = auth->grantor.slot;
    size_t lslot = auth->grantee.slot;

    *remote_fault_out = false;
    ++sim->copy_calls;
    if (rslot >= TEST_PROC_COUNT || lslot >= TEST_PROC_COUNT) {
        return MICROS_GRANT_ERROR_INVARIANT;
    }
    if (sim->fault_remote[rslot] || auth->remote_address >= SIM_FAULT_VA
        || auth->remote_address < SIM_BASE) {
        *remote_fault_out = true;
        return MICROS_GRANT_ERROR_FAULT;
    }
    if (local_address < SIM_BASE) {
        return MICROS_GRANT_ERROR_FAULT;
    }
    uint64_t roff = auth->remote_address - SIM_BASE;
    uint64_t loff = local_address - SIM_BASE;

    if (roff > SIM_BUF_SIZE || auth->length > SIM_BUF_SIZE - roff) {
        *remote_fault_out = true;
        return MICROS_GRANT_ERROR_FAULT;
    }
    if (loff > SIM_BUF_SIZE || auth->length > SIM_BUF_SIZE - loff) {
        return MICROS_GRANT_ERROR_FAULT;
    }
    if (auth->required_permission == MICROS_GRANT_PERMISSION_READ) {
        memcpy(&sim->mem[lslot][loff], &sim->mem[rslot][roff], auth->length);
    } else {
        memcpy(&sim->mem[rslot][roff], &sim->mem[lslot][loff], auth->length);
    }
    return MICROS_GRANT_OK;
}

static bool close_and_recreate(struct grant_env *env, size_t idx, uint8_t pid)
{
    micros_endpoint_t ep = env->eps[idx];
    uintptr_t root = UINT64_C(0x80400000) + (uintptr_t)(idx * 0x10000U);
    struct micros_grant_cancel_plan dplan;

    CHECK(micros_thread_scheduler_hold(&env->objects, env->threads[idx])
          == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_grant_prepare_endpoint_cancel(&env->direct_reg, &env->registry, &env->objects, ep, &dplan)
          == MICROS_GRANT_OK);
    CHECK(micros_grant_commit_endpoint_cancel(&env->direct_reg, &dplan) == MICROS_GRANT_OK);
    CHECK(micros_grant_ext_close_endpoint(&env->ext_reg, ep));
    CHECK(micros_endpoint_close(&env->registry, &env->objects, ep) == MICROS_ENDPOINT_OK);
    CHECK(micros_thread_scheduler_remove(&env->objects, env->threads[idx])
          == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_thread_detach_execution_context(&env->objects, env->threads[idx])
          == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_thread_release(&env->objects, env->threads[idx]) == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_process_detach_address_space(&env->objects, env->procs[idx], root)
          == MICROS_KERNEL_OBJECT_OK);
    CHECK(micros_process_release(&env->objects, env->procs[idx]) == MICROS_KERNEL_OBJECT_OK);
    CHECK(setup_slot(env, idx, pid));
    CHECK(env->eps[idx] != ep);
    CHECK(validate_all(env));
    return true;
}

static bool test_unit(void)
{
    struct grant_env env;
    struct micros_grant_ext_create desc;
    struct micros_grant_ext_info info;
    micros_grant_t direct_g = MICROS_GRANT_NONE;
    micros_grant_ext_t ext_g = MICROS_GRANT_EXT_NONE;
    micros_grant_ext_t chain[7];
    bool faulted = false;
    size_t completed = 0;

    CHECK(env_init(&env, TEST_PROC_COUNT));

    /* 1. Privilege enforcement: NORMAL (slot 0) cannot create MAGIC or WILDCARD;
     * MAGIC_ONLY (slot 6) can create MAGIC but NOT WILDCARD; TRUSTED (slot 7) can create both! */
    memset(&desc, 0, sizeof(desc));
    desc.kind = MICROS_GRANT_EXT_KIND_DIRECT;
    desc.permissions = MICROS_GRANT_PERMISSION_READ;
    desc.grantee = MICROS_ENDPOINT_ANY;
    desc.base_or_offset = SIM_BASE;
    desc.length = 256;
    CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[0], &desc, &ext_g)
          == MICROS_GRANT_ERROR_UNAUTHORIZED);
    CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[6], &desc, &ext_g)
          == MICROS_GRANT_ERROR_UNAUTHORIZED);

    desc.kind = MICROS_GRANT_EXT_KIND_MAGIC;
    desc.grantee = env.eps[1];
    desc.target_endpoint = env.eps[0];
    CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[0], &desc, &ext_g)
          == MICROS_GRANT_ERROR_UNAUTHORIZED);
    /* MAGIC_ONLY (slot 6) succeeds on exact grantee MAGIC */
    CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[6], &desc, &ext_g)
          == MICROS_GRANT_OK && micros_grant_ext_is_ext(ext_g));
    CHECK(micros_grant_ext_validate_range(
              &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
              env.procs[1], env.eps[6], ext_g, 0, 256, MICROS_GRANT_PERMISSION_READ
          ) == MICROS_GRANT_OK);
    /* Non-grantee (slot 2) rejected */
    CHECK(micros_grant_ext_validate_range(
              &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
              env.procs[2], env.eps[6], ext_g, 0, 256, MICROS_GRANT_PERMISSION_READ
          ) == MICROS_GRANT_ERROR_UNAUTHORIZED);
    CHECK(micros_grant_ext_revoke(&env.ext_reg, &env.registry, &env.objects, env.procs[6], ext_g, &faulted)
          == MICROS_GRANT_OK && !faulted);

    /* TRUSTED (slot 7) creates MAGIC + WILDCARD exposing proc 0's buffer to ANY process (except proc 0!) */
    desc.kind = MICROS_GRANT_EXT_KIND_MAGIC;
    desc.permissions = MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE;
    desc.flags = MICROS_GRANT_EXT_FLAG_TRY;
    desc.grantee = MICROS_ENDPOINT_ANY;
    desc.target_endpoint = env.eps[0];
    desc.base_or_offset = SIM_BASE;
    desc.length = 512;
    CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[7], &desc, &ext_g)
          == MICROS_GRANT_OK);
    /* Both proc 1 and proc 2 can validate; proc 0 (owner!) cannot self-copy via wildcard! */
    CHECK(micros_grant_ext_validate_range(
              &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
              env.procs[1], env.eps[7], ext_g, 0, 512, MICROS_GRANT_PERMISSION_READ
          ) == MICROS_GRANT_OK);
    CHECK(micros_grant_ext_validate_range(
              &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
              env.procs[2], env.eps[7], ext_g, 0, 512, MICROS_GRANT_PERMISSION_WRITE
          ) == MICROS_GRANT_OK);
    CHECK(micros_grant_ext_validate_range(
              &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
              env.procs[0], env.eps[7], ext_g, 0, 64, MICROS_GRANT_PERMISSION_READ
          ) == MICROS_GRANT_ERROR_UNAUTHORIZED);
    CHECK(micros_grant_ext_revoke(&env.ext_reg, &env.registry, &env.objects, env.procs[7], ext_g, &faulted)
          == MICROS_GRANT_OK && !faulted);

    /* 2. Indirect delegation chain: legacy direct (0->1) -> indirect depth 5 (1->2->3->4->5->6) PASS;
     * depth 6 (6->7) FAIL with STATE! Plus permission & sub-range narrowing! */
    CHECK(micros_grant_create(
              &env.direct_reg, &env.registry, &env.objects,
              env.procs[0], env.eps[1], SIM_BASE, 1024,
              MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, &direct_g
          ) == MICROS_GRANT_OK);
    /* Hop 1: proc 1 delegates direct_g to proc 2 with sub-range [100, +500), narrowing to READ only */
    memset(&desc, 0, sizeof(desc));
    desc.kind = MICROS_GRANT_EXT_KIND_INDIRECT;
    desc.permissions = MICROS_GRANT_PERMISSION_READ;
    desc.grantee = env.eps[2];
    desc.target_endpoint = env.eps[0];
    desc.parent_grant = (uint64_t)direct_g;
    desc.base_or_offset = 100;
    desc.length = 500;
    CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[1], &desc, &chain[0])
          == MICROS_GRANT_OK);
    /* Write is rejected due to narrowing; READ beyond 500 is RANGE; READ within [100..600) OK! */
    CHECK(micros_grant_ext_validate_range(
              &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
              env.procs[2], env.eps[1], chain[0], 0, 100, MICROS_GRANT_PERMISSION_WRITE
          ) == MICROS_GRANT_ERROR_UNAUTHORIZED);
    CHECK(micros_grant_ext_validate_range(
              &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
              env.procs[2], env.eps[1], chain[0], 450, 100, MICROS_GRANT_PERMISSION_READ
          ) == MICROS_GRANT_ERROR_RANGE);
    CHECK(micros_grant_ext_validate_range(
              &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
              env.procs[2], env.eps[1], chain[0], 50, 200, MICROS_GRANT_PERMISSION_READ
          ) == MICROS_GRANT_OK);

    /* Extend hops 2..6: proc k delegates chain[k-2] to proc k+1 (k=2..6 -> chain[1..5]) */
    for (size_t k = 2; k <= 6; ++k) {
        memset(&desc, 0, sizeof(desc));
        desc.kind = MICROS_GRANT_EXT_KIND_INDIRECT;
        desc.permissions = MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE;
        desc.grantee = env.eps[k + 1U];
        desc.target_endpoint = env.eps[k - 1U];
        desc.parent_grant = chain[k - 2U];
        CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[k], &desc, &chain[k - 1U])
              == MICROS_GRANT_OK);
    }
    /* Depth 5 (chain[4]: proc 6 via 5 indirect hops -> direct_g) PASSES! */
    CHECK(micros_grant_ext_validate_range(
              &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
              env.procs[6], env.eps[5], chain[4], 10, 64, MICROS_GRANT_PERMISSION_READ
          ) == MICROS_GRANT_OK);
    /* Depth 6 (chain[5]: proc 7 via 6 indirect hops) FAILS with STATE! */
    CHECK(micros_grant_ext_validate_range(
              &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
              env.procs[7], env.eps[6], chain[5], 10, 64, MICROS_GRANT_PERMISSION_READ
          ) == MICROS_GRANT_ERROR_STATE);

    /* 3. Cycle detection: 2-node indirect cycle fails closed with STATE! */
    {
        micros_grant_ext_t cyc1 = 0;
        micros_grant_ext_t cyc2 = 0;
        micros_grant_ext_t predicted_cyc2 = 0;
        size_t next_free_slot = (size_t)(env.ext_reg.free_head - 1U);
        size_t slot_after = (size_t)(env.ext_reg.slots[next_free_slot].free_next - 1U);

        CHECK(micros_grant_ext_pack(
                  slot_after, env.ext_reg.slots[slot_after].generation, &predicted_cyc2
              ) == MICROS_GRANT_OK);
        /* proc 1 creates cyc1 -> (proc 2, predicted_cyc2), grantee = proc 2 */
        memset(&desc, 0, sizeof(desc));
        desc.kind = MICROS_GRANT_EXT_KIND_INDIRECT;
        desc.permissions = MICROS_GRANT_PERMISSION_READ;
        desc.grantee = env.eps[2];
        desc.target_endpoint = env.eps[2];
        desc.parent_grant = predicted_cyc2;
        CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[1], &desc, &cyc1)
              == MICROS_GRANT_OK);
        /* proc 2 creates cyc2 -> (proc 1, cyc1), grantee = proc 1 (matches predicted_cyc2!) */
        desc.grantee = env.eps[1];
        desc.target_endpoint = env.eps[1];
        desc.parent_grant = cyc1;
        CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[2], &desc, &cyc2)
              == MICROS_GRANT_OK && cyc2 == predicted_cyc2);
        CHECK(micros_grant_ext_validate_range(
                  &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
                  env.procs[2], env.eps[1], cyc1, 0, 16, MICROS_GRANT_PERMISSION_READ
              ) == MICROS_GRANT_ERROR_STATE);
        CHECK(micros_grant_ext_revoke(&env.ext_reg, &env.registry, &env.objects, env.procs[1], cyc1, &faulted)
              == MICROS_GRANT_OK);
        CHECK(micros_grant_ext_revoke(&env.ext_reg, &env.registry, &env.objects, env.procs[2], cyc2, &faulted)
              == MICROS_GRANT_OK);
    }

    /* 4. VSAFECOPY ordering, heterogeneous direct/indirect/magic/wildcard, CPF_TRY fault marking,
     * partial-progress stop, INSPECT, and REVOKE_FAULTED! */
    {
        micros_grant_ext_t try_grant = 0;
        micros_grant_ext_t magic_grant = 0;
        struct micros_grant_vec_entry vec[4];

        /* Create a CPF_TRY extended DIRECT grant from proc 0 to proc 2 pointing to FAULT_VA */
        memset(&desc, 0, sizeof(desc));
        desc.kind = MICROS_GRANT_EXT_KIND_DIRECT;
        desc.permissions = MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE;
        desc.flags = MICROS_GRANT_EXT_FLAG_TRY;
        desc.grantee = env.eps[2];
        desc.base_or_offset = SIM_FAULT_VA;
        desc.length = 256;
        CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[0], &desc, &try_grant)
              == MICROS_GRANT_OK);

        /* Create a MAGIC grant from TRUSTED(7) exposing proc 3's buffer to proc 2 */
        memset(&desc, 0, sizeof(desc));
        desc.kind = MICROS_GRANT_EXT_KIND_MAGIC;
        desc.permissions = MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE;
        desc.grantee = env.eps[2];
        desc.target_endpoint = env.eps[3];
        desc.base_or_offset = SIM_BASE;
        desc.length = 256;
        CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[7], &desc, &magic_grant)
              == MICROS_GRANT_OK);

        /* Prepare 4-entry VSAFECOPY from proc 2:
         * [0]: indirect chain[0] (reads proc 0 [100..164) -> proc 2 [0..64)) -> OK
         * [1]: magic_grant (writes proc 2 [256..320) -> proc 3 [0..64)) -> OK
         * [2]: try_grant (reads FAULT_VA -> FAULT + sets FAULTED on try_grant!) -> stops!
         * [3]: magic_grant (must NOT execute!) */
        memset(vec, 0, sizeof(vec));
        vec[0] = (struct micros_grant_vec_entry){
            .remote_endpoint = env.eps[1],
            .direction = MICROS_GRANT_VEC_COPY_FROM,
            .grant = chain[0],
            .grant_offset = 0,
            .local_address = SIM_BASE,
            .length = 64,
        };
        vec[1] = (struct micros_grant_vec_entry){
            .remote_endpoint = env.eps[7],
            .direction = MICROS_GRANT_VEC_COPY_TO,
            .grant = magic_grant,
            .grant_offset = 0,
            .local_address = SIM_BASE + 256U,
            .length = 64,
        };
        vec[2] = (struct micros_grant_vec_entry){
            .remote_endpoint = env.eps[0],
            .direction = MICROS_GRANT_VEC_COPY_FROM,
            .grant = try_grant,
            .grant_offset = 0,
            .local_address = SIM_BASE + 512U,
            .length = 64,
        };
        vec[3] = (struct micros_grant_vec_entry){
            .remote_endpoint = env.eps[7],
            .direction = MICROS_GRANT_VEC_COPY_FROM,
            .grant = magic_grant,
            .grant_offset = 128,
            .local_address = SIM_BASE + 768U,
            .length = 64,
        };

        env.sim.copy_calls = 0;
        CHECK(micros_grant_ext_vsafecopy(
                  &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
                  env.procs[2], vec, 4, sim_copy_cb, &env.sim, &completed
              ) == MICROS_GRANT_OK && completed == 2);
        CHECK(env.sim.copy_calls == 3);
        CHECK(vec[0].result == MICROS_SYSCALL_ABI_OK);
        CHECK(vec[1].result == MICROS_SYSCALL_ABI_OK);
        CHECK(vec[2].result == MICROS_SYSCALL_ABI_MEMORY_FAULT);
        CHECK(vec[3].result == 0);
        /* Verify exact byte contents committed for entries [0] and [1]! */
        CHECK(memcmp(&env.sim.mem[2][0], &env.sim.mem[0][100], 64) == 0);
        CHECK(memcmp(&env.sim.mem[3][0], &env.sim.mem[2][256], 64) == 0);

        /* INSPECT shows FAULTED bit set on try_grant, and REVOKE returns faulted=true! */
        CHECK(micros_grant_ext_inspect(
                  &env.ext_reg, &env.registry, &env.objects, env.procs[0], try_grant, &info
              ) == MICROS_GRANT_OK
              && (info.flags & MICROS_GRANT_EXT_FLAG_FAULTED) != 0);
        /* Foreign process cannot inspect or revoke */
        CHECK(micros_grant_ext_inspect(
                  &env.ext_reg, &env.registry, &env.objects, env.procs[1], try_grant, &info
              ) == MICROS_GRANT_ERROR_UNAUTHORIZED);
        CHECK(micros_grant_ext_revoke(
                  &env.ext_reg, &env.registry, &env.objects, env.procs[0], try_grant, &faulted
              ) == MICROS_GRANT_OK && faulted);
        /* Clean revoke on magic_grant returns faulted=false! */
        CHECK(micros_grant_ext_revoke(
                  &env.ext_reg, &env.registry, &env.objects, env.procs[7], magic_grant, &faulted
              ) == MICROS_GRANT_OK && !faulted);

        /* 4b. Direct 0-hop 32-bit micros_grant_t in VALIDATE & VSAFECOPY,
         * non-TRY clean revoke vs COPY_FLAG_TRY faulted revoke, and local-fault anti-spoof! */
        micros_grant_ext_t plain_fault_g = 0;
        micros_grant_ext_t try_local_g = 0;
        struct micros_grant_vec_entry single[1];

        CHECK(micros_grant_ext_validate_range(
                  &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
                  env.procs[1], env.eps[0], (uint64_t)direct_g, 32, 32, MICROS_GRANT_PERMISSION_READ
              ) == MICROS_GRANT_OK);
        memset(single, 0, sizeof(single));
        single[0] = (struct micros_grant_vec_entry){
            .remote_endpoint = env.eps[0],
            .direction = MICROS_GRANT_VEC_COPY_FROM,
            .grant = (uint64_t)direct_g,
            .grant_offset = 32,
            .local_address = SIM_BASE + 1024U,
            .length = 32,
        };
        CHECK(micros_grant_ext_vsafecopy(
                  &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
                  env.procs[1], single, 1, sim_copy_cb, &env.sim, &completed
              ) == MICROS_GRANT_OK && completed == 1 && single[0].result == MICROS_SYSCALL_ABI_OK);
        CHECK(memcmp(&env.sim.mem[1][1024], &env.sim.mem[0][32], 32) == 0);

        /* Non-TRY grant hitting remote fault with flags=0 stays clean (faulted=false),
         * then hitting remote fault with COPY_FLAG_TRY becomes FAULTED (faulted=true)! */
        memset(&desc, 0, sizeof(desc));
        desc.kind = MICROS_GRANT_EXT_KIND_DIRECT;
        desc.permissions = MICROS_GRANT_PERMISSION_READ;
        desc.flags = 0;
        desc.grantee = env.eps[2];
        desc.base_or_offset = SIM_FAULT_VA;
        desc.length = 64;
        CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[0], &desc, &plain_fault_g)
              == MICROS_GRANT_OK);
        memset(single, 0, sizeof(single));
        single[0] = (struct micros_grant_vec_entry){
            .remote_endpoint = env.eps[0],
            .direction = MICROS_GRANT_VEC_COPY_FROM,
            .flags = 0,
            .grant = plain_fault_g,
            .grant_offset = 0,
            .local_address = SIM_BASE,
            .length = 32,
        };
        CHECK(micros_grant_ext_vsafecopy(
                  &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
                  env.procs[2], single, 1, sim_copy_cb, &env.sim, &completed
              ) == MICROS_GRANT_OK && completed == 0
              && single[0].result == MICROS_SYSCALL_ABI_MEMORY_FAULT);
        CHECK(micros_grant_ext_inspect(
                  &env.ext_reg, &env.registry, &env.objects, env.procs[0], plain_fault_g, &info
              ) == MICROS_GRANT_OK && (info.flags & MICROS_GRANT_EXT_FLAG_FAULTED) == 0);
        single[0].flags = MICROS_GRANT_EXT_COPY_FLAG_TRY;
        CHECK(micros_grant_ext_vsafecopy(
                  &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
                  env.procs[2], single, 1, sim_copy_cb, &env.sim, &completed
              ) == MICROS_GRANT_OK && completed == 0
              && single[0].result == MICROS_SYSCALL_ABI_MEMORY_FAULT);
        CHECK(micros_grant_ext_revoke(
                  &env.ext_reg, &env.registry, &env.objects, env.procs[0], plain_fault_g, &faulted
              ) == MICROS_GRANT_OK && faulted);

        /* Healthy TRY grant hit with bad LOCAL address must NOT mark FAULTED (anti-spoof)! */
        desc.flags = MICROS_GRANT_EXT_FLAG_TRY;
        desc.base_or_offset = SIM_BASE;
        CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[0], &desc, &try_local_g)
              == MICROS_GRANT_OK);
        memset(single, 0, sizeof(single));
        single[0] = (struct micros_grant_vec_entry){
            .remote_endpoint = env.eps[0],
            .direction = MICROS_GRANT_VEC_COPY_FROM,
            .flags = MICROS_GRANT_EXT_COPY_FLAG_TRY,
            .grant = try_local_g,
            .grant_offset = 0,
            .local_address = SIM_BASE - 64U, /* invalid local buffer */
            .length = 32,
        };
        CHECK(micros_grant_ext_vsafecopy(
                  &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
                  env.procs[2], single, 1, sim_copy_cb, &env.sim, &completed
              ) == MICROS_GRANT_OK && completed == 0
              && single[0].result == MICROS_SYSCALL_ABI_MEMORY_FAULT);
        CHECK(micros_grant_ext_revoke(
                  &env.ext_reg, &env.registry, &env.objects, env.procs[0], try_local_g, &faulted
              ) == MICROS_GRANT_OK && !faulted);
    }

    /* 5. Quarantine at GENERATION_MAX + endpoint close teardown */
    {
        micros_grant_ext_t qg = 0;
        size_t qslot = 0;
        uint32_t qgen = 0;

        memset(&desc, 0, sizeof(desc));
        desc.kind = MICROS_GRANT_EXT_KIND_DIRECT;
        desc.permissions = MICROS_GRANT_PERMISSION_READ;
        desc.grantee = env.eps[1];
        desc.base_or_offset = SIM_BASE;
        desc.length = 64;
        CHECK(micros_grant_ext_create(&env.ext_reg, &env.registry, &env.objects, env.procs[0], &desc, &qg)
              == MICROS_GRANT_OK);
        CHECK(micros_grant_ext_unpack(qg, &qslot, &qgen) == MICROS_GRANT_OK);
        env.ext_reg.slots[qslot].generation = MICROS_GRANT_EXT_GENERATION_MAX;
        CHECK(micros_grant_ext_pack(qslot, MICROS_GRANT_EXT_GENERATION_MAX, &qg) == MICROS_GRANT_OK);
        CHECK(micros_grant_ext_revoke(&env.ext_reg, &env.registry, &env.objects, env.procs[0], qg, &faulted)
              == MICROS_GRANT_OK);
        CHECK(env.ext_reg.slots[qslot].state == MICROS_GRANT_SLOT_QUARANTINED);
        CHECK(validate_all(&env));
    }

    /* Close proc 1 (grantor of chain[0] and target of chain[1]) -> revokes them & leaves valid state! */
    CHECK(close_and_recreate(&env, 1, 1));
    /* chain[4] (still pointing through revoked chain[1]) now fails with STALE_GRANT! */
    CHECK(micros_grant_ext_validate_range(
              &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
              env.procs[6], env.eps[5], chain[4], 0, 16, MICROS_GRANT_PERMISSION_READ
          ) == MICROS_GRANT_ERROR_STALE_GRANT);
    /* Close remaining processes to drain everything cleanly */
    for (size_t i = 0; i < TEST_PROC_COUNT; ++i) {
        uint8_t pid = (i < 6) ? 1U : (i == 6 ? 2U : 3U);

        CHECK(close_and_recreate(&env, i, pid));
    }
    CHECK(env.ext_reg.active_count == 0 && env.ext_reg.active_mask == 0 && validate_all(&env));
    return true;
}

/* ---- Independent reference model + 3,000-step randomized verification ---- */

#define MODEL_STEPS 3000U
#define MODEL_TRACE_LEN 32U

struct ref_slot {
    bool active;
    bool faulted;
    bool try_flag;
    uint32_t kind;
    uint32_t perms;
    size_t grantor;
    size_t grantee; /* TEST_PROC_COUNT means ANY */
    size_t target;
    micros_endpoint_t grantor_ep;
    micros_endpoint_t grantee_ep;
    micros_endpoint_t target_ep;
    uint64_t parent_grant;
    uint64_t base_or_offset;
    uint64_t length;
    micros_grant_ext_t token;
};

static int64_t ref_predict_entry(
    struct ref_slot ref[MICROS_GRANT_EXT_CAPACITY],
    const micros_endpoint_t eps[TEST_PROC_COUNT],
    size_t requester,
    const struct micros_grant_vec_entry *e
)
{
    uint32_t req_perm;
    micros_endpoint_t cur_grantor_ep = e->remote_endpoint;
    micros_endpoint_t cur_grantee_ep = eps[requester];
    uint64_t cur_token = e->grant;
    uint64_t acc_offset = e->grant_offset;
    uint64_t acc_length = e->length;
    uint32_t eff_perms = MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE;
    uint64_t visited = 0;
    size_t depth = 0;
    uint8_t chain[MICROS_GRANT_EXT_MAX_DEPTH + 1U];
    size_t chain_len = 0;
    bool try_enabled = false;
    bool copy_try = (e->flags & MICROS_GRANT_EXT_COPY_FLAG_TRY) != 0;

    if (e->reserved != 0 || (e->flags & ~MICROS_GRANT_EXT_COPY_FLAG_TRY) != 0) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (e->length > MICROS_GRANT_COPY_MAX) {
        return MICROS_SYSCALL_ABI_RANGE;
    }
    if (e->direction == MICROS_GRANT_VEC_COPY_FROM) {
        req_perm = MICROS_GRANT_PERMISSION_READ;
    } else if (e->direction == MICROS_GRANT_VEC_COPY_TO) {
        req_perm = MICROS_GRANT_PERMISSION_WRITE;
    } else {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }
    if (cur_grantor_ep == MICROS_ENDPOINT_NONE || cur_grantor_ep == MICROS_ENDPOINT_ANY
        || UINT64_MAX - acc_offset < acc_length) {
        return MICROS_SYSCALL_ABI_ARGUMENT;
    }

    for (;;) {
        size_t eslot = 0;
        uint32_t egen = 0;

        if (!micros_grant_ext_is_ext(cur_token)
            || micros_grant_ext_unpack(cur_token, &eslot, &egen) != MICROS_GRANT_OK) {
            return MICROS_SYSCALL_ABI_ARGUMENT;
        }
        if (!ref[eslot].active || ref[eslot].token != cur_token) {
            return MICROS_SYSCALL_ABI_STALE_GRANT;
        }
        if ((visited & (UINT64_C(1) << eslot)) != 0) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        visited |= UINT64_C(1) << eslot;
        if (ref[eslot].grantor_ep != cur_grantor_ep) {
            return MICROS_SYSCALL_ABI_UNAUTHORIZED;
        }
        if (ref[eslot].grantee_ep != MICROS_ENDPOINT_ANY
            && ref[eslot].grantee_ep != cur_grantee_ep) {
            return MICROS_SYSCALL_ABI_UNAUTHORIZED;
        }
        eff_perms &= ref[eslot].perms;
        if (chain_len > MICROS_GRANT_EXT_MAX_DEPTH) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        chain[chain_len++] = (uint8_t)eslot;
        if (ref[eslot].try_flag) {
            try_enabled = true;
        }

        if (ref[eslot].kind == MICROS_GRANT_EXT_KIND_DIRECT
            || ref[eslot].kind == MICROS_GRANT_EXT_KIND_MAGIC) {
            micros_endpoint_t owner_ep = (ref[eslot].kind == MICROS_GRANT_EXT_KIND_MAGIC)
                ? ref[eslot].target_ep
                : ref[eslot].grantor_ep;

            if (owner_ep == eps[requester] || (eff_perms & req_perm) != req_perm) {
                return MICROS_SYSCALL_ABI_UNAUTHORIZED;
            }
            if (acc_offset > ref[eslot].length || acc_length > ref[eslot].length - acc_offset) {
                return MICROS_SYSCALL_ABI_RANGE;
            }
            uint64_t remote_va = ref[eslot].base_or_offset + acc_offset;
            bool remote_fault = (remote_va >= SIM_FAULT_VA || remote_va < SIM_BASE
                                 || (remote_va - SIM_BASE) > SIM_BUF_SIZE
                                 || acc_length > SIM_BUF_SIZE - (remote_va - SIM_BASE));
            if (remote_fault) {
                if (copy_try || try_enabled) {
                    for (size_t i = 0; i < chain_len; ++i) {
                        if (ref[chain[i]].try_flag || (copy_try && i == 0)) {
                            ref[chain[i]].faulted = true;
                        }
                    }
                }
                return MICROS_SYSCALL_ABI_MEMORY_FAULT;
            }
            if (e->local_address < SIM_BASE
                || (e->local_address - SIM_BASE) > SIM_BUF_SIZE
                || acc_length > SIM_BUF_SIZE - (e->local_address - SIM_BASE)) {
                return MICROS_SYSCALL_ABI_MEMORY_FAULT;
            }
            return MICROS_SYSCALL_ABI_OK;
        }

        if (depth >= MICROS_GRANT_EXT_MAX_DEPTH) {
            return MICROS_SYSCALL_ABI_STATE;
        }
        if (ref[eslot].length != 0) {
            if (acc_offset > ref[eslot].length || acc_length > ref[eslot].length - acc_offset
                || UINT64_MAX - ref[eslot].base_or_offset < acc_offset) {
                return MICROS_SYSCALL_ABI_RANGE;
            }
            acc_offset += ref[eslot].base_or_offset;
        }
        cur_grantee_ep = ref[eslot].grantor_ep;
        cur_grantor_ep = ref[eslot].target_ep;
        cur_token = ref[eslot].parent_grant;
        ++depth;
    }
}

static uint64_t rng_next(uint64_t *s)
{
    uint64_t x = *s;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static bool test_random_model(void)
{
    const uint64_t seed = UINT64_C(0x534f4d3235); /* "SOM25" */
    uint64_t rng = seed;
    struct grant_env env;
    struct ref_slot ref[MICROS_GRANT_EXT_CAPACITY];
    size_t ref_active = 0;
    char trace[MODEL_TRACE_LEN][96];
    size_t trace_pos = 0;

    memset(ref, 0, sizeof(ref));
    memset(trace, 0, sizeof(trace));
    CHECK(env_init(&env, TEST_PROC_COUNT));

    for (size_t step = 0; step < MODEL_STEPS; ++step) {
        uint64_t r = rng_next(&rng);
        uint32_t op = (uint32_t)(r % 6U);
        size_t a = (size_t)((r >> 8) % TEST_PROC_COUNT);
        size_t b = (size_t)((r >> 16) % TEST_PROC_COUNT);
        size_t c = (size_t)((r >> 24) % TEST_PROC_COUNT);
        bool ok = true;

        if (op == 0 || op == 1) {
            /* CREATE DIRECT, MAGIC, or INDIRECT (with exact or wildcard grantee) */
            struct micros_grant_ext_create d;
            micros_grant_ext_t tok = 0;
            uint32_t kind = 1U + (uint32_t)((r >> 32) % 3U);
            bool wildcard = ((r >> 36) % 4U) == 0;
            bool try_fl = ((r >> 40) & 1U) != 0;
            uint32_t perms = 1U + (uint32_t)((r >> 42) % 3U);

            memset(&d, 0, sizeof(d));
            d.kind = kind;
            d.permissions = perms;
            d.flags = try_fl ? MICROS_GRANT_EXT_FLAG_TRY : 0U;
            d.grantee = wildcard ? MICROS_ENDPOINT_ANY : env.eps[b];
            if (kind == MICROS_GRANT_EXT_KIND_DIRECT) {
                d.base_or_offset = ((r >> 44) % 5U == 0) ? SIM_FAULT_VA : SIM_BASE;
                d.length = 256;
            } else if (kind == MICROS_GRANT_EXT_KIND_MAGIC) {
                d.target_endpoint = env.eps[c];
                d.base_or_offset = ((r >> 44) % 5U == 0) ? SIM_FAULT_VA : SIM_BASE;
                d.length = 256;
            } else {
                /* Pick an existing active ext slot (if any) or dummy */
                size_t pslot = (size_t)((r >> 48) % MICROS_GRANT_EXT_CAPACITY);
                if (ref[pslot].active) {
                    d.target_endpoint = env.eps[ref[pslot].grantor];
                    d.parent_grant = ref[pslot].token;
                } else {
                    d.target_endpoint = env.eps[c];
                    (void)micros_grant_ext_pack(0, 1, &d.parent_grant);
                }
            }
            snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                     "step=%zu CREATE kind=%u a=%zu b=%zu c=%zu wc=%u",
                     step, kind, a, b, c, (unsigned)wildcard);
            ++trace_pos;

            enum micros_grant_error err = micros_grant_ext_create(
                &env.ext_reg, &env.registry, &env.objects, env.procs[a], &d, &tok
            );
            bool has_wc = (a == 7);
            bool has_magic = (a == 6 || a == 7);
            bool exp_unauth = (wildcard && !has_wc)
                || (kind == MICROS_GRANT_EXT_KIND_MAGIC && !has_magic);
            bool exp_arg = (!wildcard && b == a)
                || (kind == MICROS_GRANT_EXT_KIND_MAGIC && !wildcard && b == c)
                || (kind == MICROS_GRANT_EXT_KIND_INDIRECT && d.target_endpoint == env.eps[a]);

            if (err == MICROS_GRANT_OK) {
                size_t sl = 0;
                uint32_t gn = 0;

                if (exp_unauth || exp_arg || ref_active >= MICROS_GRANT_EXT_CAPACITY
                    || micros_grant_ext_unpack(tok, &sl, &gn) != MICROS_GRANT_OK
                    || ref[sl].active) {
                    ok = false;
                } else {
                    ref[sl] = (struct ref_slot){
                        .active = true,
                        .faulted = false,
                        .try_flag = try_fl,
                        .kind = kind,
                        .perms = perms,
                        .grantor = a,
                        .grantee = wildcard ? TEST_PROC_COUNT : b,
                        .target = (kind == MICROS_GRANT_EXT_KIND_DIRECT)
                            ? TEST_PROC_COUNT
                            : (size_t)(d.target_endpoint & ((UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U)),
                        .grantor_ep = env.eps[a],
                        .grantee_ep = d.grantee,
                        .target_ep = d.target_endpoint,
                        .parent_grant = d.parent_grant,
                        .base_or_offset = d.base_or_offset,
                        .length = d.length,
                        .token = tok,
                    };
                    ++ref_active;
                }
            } else if (ref_active >= MICROS_GRANT_EXT_CAPACITY && !exp_unauth && !exp_arg) {
                if (err != MICROS_GRANT_ERROR_CAPACITY) {
                    ok = false;
                }
            } else if (exp_unauth) {
                if (err != MICROS_GRANT_ERROR_UNAUTHORIZED) {
                    ok = false;
                }
            } else if (exp_arg) {
                if (err != MICROS_GRANT_ERROR_ARGUMENT) {
                    ok = false;
                }
            } else {
                ok = false;
            }
        } else if (op == 2) {
            /* REVOKE a random slot */
            size_t sl = (size_t)((r >> 32) % MICROS_GRANT_EXT_CAPACITY);
            bool faulted = false;

            if (ref[sl].active) {
                size_t caller = ((r >> 40) % 4U == 0) ? a : ref[sl].grantor;

                snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                         "step=%zu REVOKE sl=%zu caller=%zu owner=%zu",
                         step, sl, caller, ref[sl].grantor);
                ++trace_pos;
                enum micros_grant_error err = micros_grant_ext_revoke(
                    &env.ext_reg, &env.registry, &env.objects,
                    env.procs[caller], ref[sl].token, &faulted
                );
                if (caller != ref[sl].grantor) {
                    if (err != MICROS_GRANT_ERROR_UNAUTHORIZED) {
                        ok = false;
                    }
                } else if (err != MICROS_GRANT_OK || faulted != ref[sl].faulted) {
                    ok = false;
                } else {
                    ref[sl].active = false;
                    --ref_active;
                }
            }
        } else if (op == 3 || op == 4) {
            /* VSAFECOPY (1..3 entries) from proc a */
            size_t n = 1U + (size_t)((r >> 32) % 3U);
            struct micros_grant_vec_entry vec[3];
            size_t done = 0;

            memset(vec, 0, sizeof(vec));
            for (size_t i = 0; i < n; ++i) {
                uint64_t er = rng_next(&rng);
                size_t sl = (size_t)(er % MICROS_GRANT_EXT_CAPACITY);

                vec[i].direction = 1U + (uint32_t)((er >> 8) % 2U);
                vec[i].flags = ((er >> 12) & 1U) ? MICROS_GRANT_EXT_COPY_FLAG_TRY : 0U;
                vec[i].grant_offset = (er >> 16) % 64U;
                vec[i].local_address = SIM_BASE + 1024U + i * 64U;
                vec[i].length = 32U;
                if (ref[sl].active) {
                    vec[i].remote_endpoint = env.eps[ref[sl].grantor];
                    vec[i].grant = ref[sl].token;
                } else {
                    vec[i].remote_endpoint = env.eps[b];
                    (void)micros_grant_ext_pack(sl, 1, &vec[i].grant);
                }
            }
            snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                     "step=%zu VSAFECOPY a=%zu n=%zu", step, a, n);
            ++trace_pos;
            size_t exp_done = 0;
            int64_t exp_res[3] = {0, 0, 0};

            for (size_t i = 0; i < n; ++i) {
                exp_res[i] = ref_predict_entry(ref, env.eps, a, &vec[i]);
                if (exp_res[i] != MICROS_SYSCALL_ABI_OK) {
                    break;
                }
                ++exp_done;
            }
            if (micros_grant_ext_vsafecopy(
                    &env.ext_reg, &env.direct_reg, &env.registry, &env.objects,
                    env.procs[a], vec, n, sim_copy_cb, &env.sim, &done
                ) != MICROS_GRANT_OK || done != exp_done) {
                ok = false;
            }
            for (size_t i = 0; ok && i < n; ++i) {
                if (vec[i].result != exp_res[i]) {
                    ok = false;
                }
            }
        } else {
            /* Periodic close + recreate generation on proc a */
            if ((step % 40U) == 0) {
                uint8_t pid = (a < 6) ? 1U : (a == 6 ? 2U : 3U);

                snprintf(trace[trace_pos % MODEL_TRACE_LEN], sizeof(trace[0]),
                         "step=%zu CLOSE_RECREATE a=%zu", step, a);
                ++trace_pos;
                if (!close_and_recreate(&env, a, pid)) {
                    ok = false;
                } else {
                    for (size_t i = 0; i < MICROS_GRANT_EXT_CAPACITY; ++i) {
                        if (ref[i].active
                            && (ref[i].grantor == a || ref[i].grantee == a
                                || ref[i].target == a)) {
                            ref[i].active = false;
                            --ref_active;
                        }
                    }
                }
            }
        }

        if (ok && (env.ext_reg.active_count != ref_active || !validate_all(&env))) {
            ok = false;
        }
        if (!ok) {
            fprintf(stderr, "grant_ext random model FAILED seed=0x%llx step=%zu\n",
                    (unsigned long long)seed, step);
            size_t start = trace_pos > MODEL_TRACE_LEN ? trace_pos - MODEL_TRACE_LEN : 0;
            for (size_t k = start; k < trace_pos; ++k) {
                fprintf(stderr, "  %s\n", trace[k % MODEL_TRACE_LEN]);
            }
            return false;
        }
    }
    return true;
}

int main(void)
{
    if (!test_unit()) {
        fprintf(stderr, "grant_ext_test: unit tests failed\n");
        return 1;
    }
    if (!test_random_model()) {
        fprintf(stderr, "grant_ext_test: random model failed\n");
        return 1;
    }
    printf("grant_ext_test: PASS (unit + %u-step randomized reference model)\n",
           (unsigned)MODEL_STEPS);
    return 0;
}

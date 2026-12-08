#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/runtime/raw_syscall.h"
#include "micros/bootstrap.h"
#include "micros/grant.h"
#include "micros/grant_ext.h"
#include "micros/ipc.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"
#include "tests/qemu/grant_ext_protocol.h"

#define UNMAPPED_TEST_VA UINT64_C(0x50000000)

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;
volatile struct micros_grant_ext_test_config micros_grant_ext_test_config;
static volatile uint64_t probe_data_magic = UINT64_C(0x4752455850524f42);

static uint8_t actor_buf[512];
static uint8_t actor_buf2[512];
static const uint8_t ro_page_data[64] = {
    0xaa, 0xbb, 0xcc, 0xdd, 0x11, 0x22, 0x33, 0x44
};

extern void micros_grant_ext_test_close_trusted(uint64_t magic);
extern _Noreturn void micros_grant_ext_test_report(uint64_t code, uint64_t detail);

static _Noreturn void fail(uint32_t step, uint64_t detail)
{
    micros_grant_ext_test_report(MICROS_GRANT_EXT_TEST_FAIL_BASE | (uint64_t)step, detail);
}

static void clear_bytes(void *p, size_t n)
{
    uint8_t *b = p;

    for (size_t i = 0; i < n; ++i) {
        b[i] = 0;
    }
}

static void write_u64(uint8_t *dst, uint64_t v)
{
    for (size_t i = 0; i < 8; ++i) {
        dst[i] = (uint8_t)(v >> (i * 8));
    }
}

static uint64_t read_u64(const uint8_t *src)
{
    uint64_t v = 0;

    for (size_t i = 0; i < 8; ++i) {
        v |= (uint64_t)src[i] << (i * 8);
    }
    return v;
}

static void pack_msg(
    struct micros_ipc_message *m,
    uint32_t type,
    uint64_t a,
    uint64_t b,
    uint64_t c,
    uint64_t d,
    uint64_t e,
    uint64_t f
)
{
    clear_bytes(m, sizeof(*m));
    m->type = type;
    write_u64(&m->payload[0], a);
    write_u64(&m->payload[8], b);
    write_u64(&m->payload[16], c);
    write_u64(&m->payload[24], d);
    write_u64(&m->payload[32], e);
    write_u64(&m->payload[40], f);
}

/* Actor 0: OWNER (priority 7, profile NORMAL) — coordinates all phases! */
static _Noreturn void run_owner(void)
{
    micros_endpoint_t del_ep = micros_grant_ext_test_config.delegator_endpoint;
    micros_endpoint_t tru_ep = micros_grant_ext_test_config.trusted_endpoint;
    micros_endpoint_t wrk_ep = micros_grant_ext_test_config.worker_endpoint;
    micros_grant_t g_direct = MICROS_GRANT_NONE;
    micros_grant_ext_t g_clean = 0;
    micros_grant_ext_t g_try_unmapped = 0;
    micros_grant_ext_t g_try_ro = 0;
    micros_grant_ext_t g_magic = 0;
    micros_grant_ext_t g_wild = 0;
    micros_grant_ext_t g_ind_narrow = 0;
    micros_grant_ext_t g_ind_d5 = 0;
    micros_grant_ext_t g_ind_d6 = 0;
    struct micros_grant_ext_create desc;
    struct micros_grant_ext_info info;
    struct micros_ipc_message msg;

    for (size_t i = 0; i < sizeof(actor_buf); ++i) {
        actor_buf[i] = (uint8_t)((0x20U + i) & 0xffU);
    }

    /* Phase 1: Privilege & ABI checks on OWNER (lacks MAGIC & WILDCARD) */
    clear_bytes(&desc, sizeof(desc));
    desc.kind = MICROS_GRANT_EXT_KIND_DIRECT;
    desc.permissions = MICROS_GRANT_PERMISSION_READ;
    desc.grantee = MICROS_ENDPOINT_ANY;
    desc.base_or_offset = (uint64_t)(uintptr_t)actor_buf;
    desc.length = 128;
    if (micros_runtime_grant_ext_create(&desc, &g_clean) != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        fail(1, 0);
    }
    desc.kind = MICROS_GRANT_EXT_KIND_MAGIC;
    desc.grantee = wrk_ep;
    desc.target_endpoint = del_ep;
    if (micros_runtime_grant_ext_create(&desc, &g_clean) != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        fail(2, 0);
    }
    /* Alignment & unmapped Sv39 span checks */
    if (micros_runtime_raw_syscall(
            MICROS_GRANT_EXT_CREATE, UINT64_C(0x100004), 0, 0, 0, 0, 0, MICROS_SYSCALL_ABI_GRANT_EXT
        ) != MICROS_SYSCALL_ABI_ARGUMENT
        || micros_runtime_raw_syscall(
            MICROS_GRANT_EXT_CREATE, UNMAPPED_TEST_VA, 0, 0, 0, 0, 0, MICROS_SYSCALL_ABI_GRANT_EXT
        ) != MICROS_SYSCALL_ABI_MEMORY_FAULT) {
        fail(3, 0);
    }

    /* Create OWNER's base grants:
     * 1. Legacy 32-bit direct grant g_direct (actor_buf[0..511], RW) -> DELEGATOR
     * 2. Extended DIRECT+TRY g_clean (actor_buf[0..255], R) -> WORKER
     * 3. Extended DIRECT+TRY g_try_unmapped (UNMAPPED_TEST_VA, R) -> WORKER
     * 4. Extended DIRECT+TRY g_try_ro (ro_page_data, W) -> WORKER */
    if (micros_runtime_grant_create(
            del_ep, (uintptr_t)actor_buf, 512,
            MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, &g_direct
        ) != MICROS_SYSCALL_ABI_OK) {
        fail(4, 0);
    }
    clear_bytes(&desc, sizeof(desc));
    desc.kind = MICROS_GRANT_EXT_KIND_DIRECT;
    desc.permissions = MICROS_GRANT_PERMISSION_READ;
    desc.flags = MICROS_GRANT_EXT_FLAG_TRY;
    desc.grantee = wrk_ep;
    desc.base_or_offset = (uint64_t)(uintptr_t)actor_buf;
    desc.length = 256;
    if (micros_runtime_grant_ext_create(&desc, &g_clean) != MICROS_SYSCALL_ABI_OK) {
        fail(5, 0);
    }
    desc.base_or_offset = UNMAPPED_TEST_VA;
    desc.length = 128;
    if (micros_runtime_grant_ext_create(&desc, &g_try_unmapped) != MICROS_SYSCALL_ABI_OK) {
        fail(6, 0);
    }
    desc.permissions = MICROS_GRANT_PERMISSION_WRITE;
    desc.base_or_offset = (uint64_t)(uintptr_t)ro_page_data;
    desc.length = 64;
    if (micros_runtime_grant_ext_create(&desc, &g_try_ro) != MICROS_SYSCALL_ABI_OK) {
        fail(7, 0);
    }

    /* Ask DELEGATOR to build narrowed indirect + 5-hop + 6-hop + test cycle */
    pack_msg(&msg, 0x101U, (uint64_t)g_direct, 0, 0, 0, 0, 0);
    if (micros_runtime_call(del_ep, &msg) != MICROS_SYSCALL_ABI_OK || msg.type != 0x102U) {
        fail(8, msg.type);
    }
    g_ind_narrow = read_u64(&msg.payload[0]);
    g_ind_d5 = read_u64(&msg.payload[8]);
    g_ind_d6 = read_u64(&msg.payload[16]);

    /* Ask TRUSTED to create g_magic (owner=OWNER, grantee=WORKER, actor_buf+256, 256, RW)
     * and g_wild (owner=OWNER, grantee=ANY, actor_buf, 128, R) */
    pack_msg(&msg, 0x201U, (uint64_t)(uintptr_t)actor_buf, 0, 0, 0, 0, 0);
    if (micros_runtime_call(tru_ep, &msg) != MICROS_SYSCALL_ABI_OK || msg.type != 0x202U) {
        fail(9, msg.type);
    }
    g_magic = read_u64(&msg.payload[0]);
    g_wild = read_u64(&msg.payload[8]);

    /* OWNER must NOT be able to self-copy via TRUSTED's wildcard MAGIC grant! */
    if (micros_runtime_grant_ext_validate(
            tru_ep, g_wild, 0, 64, MICROS_GRANT_PERMISSION_READ
        ) != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        fail(10, 0);
    }

    /* Send all grant tokens to WORKER and let WORKER execute all VSAFECOPY & fault tests */
    pack_msg(&msg, 0x301U, g_clean, g_try_unmapped, g_try_ro, g_ind_narrow, g_ind_d5, g_ind_d6);
    if (micros_runtime_call(wrk_ep, &msg) != MICROS_SYSCALL_ABI_OK || msg.type != 0x302U) {
        fail(11, msg.type);
    }
    pack_msg(&msg, 0x303U, g_magic, g_wild, 0, 0, 0, 0);
    if (micros_runtime_call(wrk_ep, &msg) != MICROS_SYSCALL_ABI_OK || msg.type != 0x304U) {
        fail(12, msg.type);
    }

    /* Verify WORKER's VSAFECOPY writes landed in actor_buf[256..383] while [384..447] stayed untouched! */
    for (size_t i = 0; i < 64; ++i) {
        if (actor_buf[256U + i] != (uint8_t)(0xa0U + i)) {
            fail(13, i);
        }
        if (actor_buf[320U + i] != (uint8_t)(0x50U + i)) {
            fail(14, i);
        }
        if (actor_buf[384U + i] != (uint8_t)((0x20U + 384U + i) & 0xffU)) {
            fail(15, i);
        }
    }

    /* Verify INSPECT + REVOKE fault markers:
     * g_clean (only local-faulted by WORKER!) MUST NOT be marked FAULTED -> REVOKE == 0!
     * g_try_unmapped and g_try_ro (remote-faulted!) MUST be FAULTED -> REVOKE == 1! */
    clear_bytes(&info, sizeof(info));
    if (micros_runtime_grant_ext_inspect(g_clean, &info) != MICROS_SYSCALL_ABI_OK
        || (info.flags & MICROS_GRANT_EXT_FLAG_FAULTED) != 0
        || micros_runtime_grant_ext_revoke(g_clean) != MICROS_GRANT_EXT_REVOKE_OK) {
        fail(16, info.flags);
    }
    clear_bytes(&info, sizeof(info));
    if (micros_runtime_grant_ext_inspect(g_try_unmapped, &info) != MICROS_SYSCALL_ABI_OK
        || (info.flags & MICROS_GRANT_EXT_FLAG_FAULTED) == 0
        || micros_runtime_grant_ext_revoke(g_try_unmapped) != MICROS_GRANT_EXT_REVOKE_FAULTED) {
        fail(17, info.flags);
    }
    clear_bytes(&info, sizeof(info));
    if (micros_runtime_grant_ext_inspect(g_try_ro, &info) != MICROS_SYSCALL_ABI_OK
        || (info.flags & MICROS_GRANT_EXT_FLAG_FAULTED) == 0
        || micros_runtime_grant_ext_revoke(g_try_ro) != MICROS_GRANT_EXT_REVOKE_FAULTED) {
        fail(18, info.flags);
    }

    /* Phase 6: Close TRUSTED -> kernel reclaims g_magic, g_wild, and TRUSTED's indirect hops! */
    micros_grant_ext_test_close_trusted(MICROS_GRANT_EXT_TEST_CLOSE_MAGIC);

    /* Confirm WORKER now gets STALE_GRANT on g_magic, g_wild, and g_ind_d5! */
    pack_msg(&msg, 0x305U, g_magic, g_wild, g_ind_d5, 0, 0, 0);
    if (micros_runtime_call(wrk_ep, &msg) != MICROS_SYSCALL_ABI_OK || msg.type != 0x306U) {
        fail(19, msg.type);
    }

    micros_grant_ext_test_report(MICROS_GRANT_EXT_TEST_PASS_MAGIC, 0);
}

/* Actor 1: DELEGATOR (priority 8, profile NORMAL) */
static _Noreturn void run_delegator(void)
{
    micros_endpoint_t own_ep = micros_grant_ext_test_config.owner_endpoint;
    micros_endpoint_t tru_ep = micros_grant_ext_test_config.trusted_endpoint;
    micros_endpoint_t wrk_ep = micros_grant_ext_test_config.worker_endpoint;
    struct micros_ipc_message msg;
    struct micros_ipc_message rep;
    struct micros_grant_ext_create desc;
    micros_grant_ext_t g_narrow = 0;
    micros_grant_ext_t h1 = 0;
    micros_grant_ext_t h2 = 0;
    micros_grant_ext_t h3 = 0;
    micros_grant_ext_t h4 = 0;
    micros_grant_ext_t h5 = 0;
    micros_grant_ext_t h6 = 0;
    uint64_t g_direct;

    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(own_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.type != 0x101U || msg.reply_token == 0) {
        fail(101, msg.type);
    }
    g_direct = read_u64(&msg.payload[0]);

    /* Narrowed 1-hop indirect: [64, +256), READ only -> WORKER */
    clear_bytes(&desc, sizeof(desc));
    desc.kind = MICROS_GRANT_EXT_KIND_INDIRECT;
    desc.permissions = MICROS_GRANT_PERMISSION_READ;
    desc.grantee = wrk_ep;
    desc.target_endpoint = own_ep;
    desc.parent_grant = g_direct;
    desc.base_or_offset = 64;
    desc.length = 256;
    if (micros_runtime_grant_ext_create(&desc, &g_narrow) != MICROS_SYSCALL_ABI_OK) {
        fail(102, 0);
    }

    /* Ping-pong 5-hop and 6-hop chains between DELEGATOR and TRUSTED:
     * h1 (DEL -> TRU, parent=(OWN, g_direct))
     * h2 (TRU -> DEL, parent=(DEL, h1))
     * h3 (DEL -> TRU, parent=(TRU, h2))
     * h4 (TRU -> DEL, parent=(DEL, h3))
     * h5 (DEL -> WRK, parent=(TRU, h4)) => exact 5 indirect hops -> OK!
     * h6 (TRU -> WRK, parent=(DEL, h5_to_tru)) => 6 indirect hops -> STATE! */
    clear_bytes(&desc, sizeof(desc));
    desc.kind = MICROS_GRANT_EXT_KIND_INDIRECT;
    desc.permissions = MICROS_GRANT_PERMISSION_READ;
    desc.grantee = tru_ep;
    desc.target_endpoint = own_ep;
    desc.parent_grant = g_direct;
    if (micros_runtime_grant_ext_create(&desc, &h1) != MICROS_SYSCALL_ABI_OK) {
        fail(103, 0);
    }
    {
        struct micros_ipc_message tmsg;

        pack_msg(&tmsg, 0x150U, h1, 0, 0, 0, 0, 0);
        if (micros_runtime_call(tru_ep, &tmsg) != MICROS_SYSCALL_ABI_OK || tmsg.type != 0x151U) {
            fail(104, tmsg.type);
        }
        h2 = read_u64(&tmsg.payload[0]);

        desc.grantee = tru_ep;
        desc.target_endpoint = tru_ep;
        desc.parent_grant = h2;
        if (micros_runtime_grant_ext_create(&desc, &h3) != MICROS_SYSCALL_ABI_OK) {
            fail(105, 0);
        }
        pack_msg(&tmsg, 0x152U, h3, 0, 0, 0, 0, 0);
        if (micros_runtime_call(tru_ep, &tmsg) != MICROS_SYSCALL_ABI_OK || tmsg.type != 0x153U) {
            fail(106, tmsg.type);
        }
        h4 = read_u64(&tmsg.payload[0]);

        /* h5 -> WORKER (depth 5!) */
        desc.grantee = wrk_ep;
        desc.target_endpoint = tru_ep;
        desc.parent_grant = h4;
        if (micros_runtime_grant_ext_create(&desc, &h5) != MICROS_SYSCALL_ABI_OK) {
            fail(107, 0);
        }
        /* h5_tru -> TRUSTED so TRUSTED can wrap h6 -> WORKER (depth 6!) */
        micros_grant_ext_t h5_tru = 0;

        desc.grantee = tru_ep;
        if (micros_runtime_grant_ext_create(&desc, &h5_tru) != MICROS_SYSCALL_ABI_OK) {
            fail(108, 0);
        }
        pack_msg(&tmsg, 0x154U, h5_tru, 0, 0, 0, 0, 0);
        if (micros_runtime_call(tru_ep, &tmsg) != MICROS_SYSCALL_ABI_OK || tmsg.type != 0x155U) {
            fail(109, tmsg.type);
        }
        h6 = read_u64(&tmsg.payload[0]);

        /* Also construct a real 2-node indirect cycle with TRUSTED and verify STATE! */
        micros_grant_ext_t dummy = 0;
        micros_grant_ext_t cyc_tru = 0;
        micros_grant_ext_t cyc_del = 0;

        /* Create and revoke a scratch slot to know exact next (slot, gen+1) deterministically! */
        desc.grantee = tru_ep;
        desc.target_endpoint = own_ep;
        desc.parent_grant = g_direct;
        if (micros_runtime_grant_ext_create(&desc, &dummy) != MICROS_SYSCALL_ABI_OK
            || micros_runtime_grant_ext_revoke(dummy) != MICROS_GRANT_EXT_REVOKE_OK) {
            fail(110, 0);
        }
        micros_grant_ext_t predicted_del = dummy + (UINT64_C(1) << MICROS_GRANT_EXT_SLOT_BITS);

        /* Wait: TRUSTED allocates first -> give TRUSTED dummy+1 as predicted_del? No:
         * allocate cyc_del on the second pop: let TRUSTED allocate cyc_tru first pointing to
         * predicted_del? Wait: pop order is LIFO! So scratch1 -> scratch2 -> revoke scratch2 -> revoke scratch1:
         * free_head = scratch1, next = scratch2! */
        micros_grant_ext_t s1 = 0;
        micros_grant_ext_t s2 = 0;

        if (micros_runtime_grant_ext_create(&desc, &s1) != MICROS_SYSCALL_ABI_OK
            || micros_runtime_grant_ext_create(&desc, &s2) != MICROS_SYSCALL_ABI_OK
            || micros_runtime_grant_ext_revoke(s2) != MICROS_GRANT_EXT_REVOKE_OK
            || micros_runtime_grant_ext_revoke(s1) != MICROS_GRANT_EXT_REVOKE_OK) {
            fail(111, 0);
        }
        /* Now LIFO free_head = s1 (next gen), followed by s2 (next gen)! */
        micros_grant_ext_t pred_tru = s2 + (UINT64_C(1) << MICROS_GRANT_EXT_SLOT_BITS);

        desc.grantee = tru_ep;
        desc.target_endpoint = tru_ep;
        desc.parent_grant = pred_tru;
        if (micros_runtime_grant_ext_create(&desc, &cyc_del) != MICROS_SYSCALL_ABI_OK) {
            fail(112, 0);
        }
        pack_msg(&tmsg, 0x156U, cyc_del, pred_tru, 0, 0, 0, 0);
        if (micros_runtime_call(tru_ep, &tmsg) != MICROS_SYSCALL_ABI_OK || tmsg.type != 0x157U) {
            fail(113, tmsg.type);
        }
        cyc_tru = read_u64(&tmsg.payload[0]);
        if (cyc_tru != pred_tru
            || micros_runtime_grant_ext_validate(
                tru_ep, cyc_tru, 0, 16, MICROS_GRANT_PERMISSION_READ
            ) != MICROS_SYSCALL_ABI_STATE) {
            fail(114, cyc_tru);
        }
        if (micros_runtime_grant_ext_revoke(cyc_del) != MICROS_GRANT_EXT_REVOKE_OK) {
            fail(115, 0);
        }
        (void)predicted_del;
    }

    pack_msg(&rep, 0x102U, g_narrow, h5, h6, 0, 0, 0);
    if (micros_runtime_reply_receive(msg.reply_token, &rep, own_ep, &msg)
            != MICROS_SYSCALL_ABI_OK) {
        fail(116, 0);
    }
    for (;;) {
        (void)micros_runtime_receive(own_ep, &msg);
    }
}

/* Actor 2: TRUSTED (priority 9, profile TRUSTED = GRANT_MAGIC | GRANT_WILDCARD) */
static _Noreturn void run_trusted(void)
{
    micros_endpoint_t own_ep = micros_grant_ext_test_config.owner_endpoint;
    micros_endpoint_t del_ep = micros_grant_ext_test_config.delegator_endpoint;
    micros_endpoint_t wrk_ep = micros_grant_ext_test_config.worker_endpoint;
    struct micros_ipc_message msg;
    struct micros_ipc_message rep;
    struct micros_grant_ext_create desc;
    micros_grant_ext_t g = 0;

    for (;;) {
        clear_bytes(&msg, sizeof(msg));
        if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg) != MICROS_SYSCALL_ABI_OK
            || msg.reply_token == 0) {
            fail(201, msg.type);
        }
        if (msg.type == 0x150U || msg.type == 0x152U) {
            clear_bytes(&desc, sizeof(desc));
            desc.kind = MICROS_GRANT_EXT_KIND_INDIRECT;
            desc.permissions = MICROS_GRANT_PERMISSION_READ;
            desc.grantee = del_ep;
            desc.target_endpoint = del_ep;
            desc.parent_grant = read_u64(&msg.payload[0]);
            if (micros_runtime_grant_ext_create(&desc, &g) != MICROS_SYSCALL_ABI_OK) {
                fail(202, msg.type);
            }
            pack_msg(&rep, msg.type + 1U, g, 0, 0, 0, 0, 0);
            if (micros_runtime_reply(msg.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
                fail(203, 0);
            }
        } else if (msg.type == 0x154U) {
            clear_bytes(&desc, sizeof(desc));
            desc.kind = MICROS_GRANT_EXT_KIND_INDIRECT;
            desc.permissions = MICROS_GRANT_PERMISSION_READ;
            desc.grantee = wrk_ep;
            desc.target_endpoint = del_ep;
            desc.parent_grant = read_u64(&msg.payload[0]);
            if (micros_runtime_grant_ext_create(&desc, &g) != MICROS_SYSCALL_ABI_OK) {
                fail(204, 0);
            }
            pack_msg(&rep, 0x155U, g, 0, 0, 0, 0, 0);
            if (micros_runtime_reply(msg.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
                fail(205, 0);
            }
        } else if (msg.type == 0x156U) {
            clear_bytes(&desc, sizeof(desc));
            desc.kind = MICROS_GRANT_EXT_KIND_INDIRECT;
            desc.permissions = MICROS_GRANT_PERMISSION_READ;
            desc.grantee = del_ep;
            desc.target_endpoint = del_ep;
            desc.parent_grant = read_u64(&msg.payload[0]);
            if (micros_runtime_grant_ext_create(&desc, &g) != MICROS_SYSCALL_ABI_OK) {
                fail(206, 0);
            }
            pack_msg(&rep, 0x157U, g, 0, 0, 0, 0, 0);
            if (micros_runtime_reply(msg.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
                fail(207, 0);
            }
        } else if (msg.type == 0x201U) {
            uint64_t owner_buf_va = read_u64(&msg.payload[0]);
            micros_grant_ext_t g_magic = 0;
            micros_grant_ext_t g_wild = 0;

            clear_bytes(&desc, sizeof(desc));
            desc.kind = MICROS_GRANT_EXT_KIND_MAGIC;
            desc.permissions = MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE;
            desc.grantee = wrk_ep;
            desc.target_endpoint = own_ep;
            desc.base_or_offset = owner_buf_va + 256U;
            desc.length = 256;
            if (micros_runtime_grant_ext_create(&desc, &g_magic) != MICROS_SYSCALL_ABI_OK) {
                fail(208, 0);
            }
            desc.permissions = MICROS_GRANT_PERMISSION_READ;
            desc.grantee = MICROS_ENDPOINT_ANY;
            desc.base_or_offset = owner_buf_va;
            desc.length = 128;
            if (micros_runtime_grant_ext_create(&desc, &g_wild) != MICROS_SYSCALL_ABI_OK) {
                fail(209, 0);
            }
            pack_msg(&rep, 0x202U, g_magic, g_wild, 0, 0, 0, 0);
            if (micros_runtime_reply(msg.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
                fail(210, 0);
            }
        } else {
            fail(299, msg.type);
        }
    }
}

/* Actor 3: WORKER (priority 10, profile NORMAL) */
static _Noreturn void run_worker(void)
{
    micros_endpoint_t own_ep = micros_grant_ext_test_config.owner_endpoint;
    micros_endpoint_t del_ep = micros_grant_ext_test_config.delegator_endpoint;
    micros_endpoint_t tru_ep = micros_grant_ext_test_config.trusted_endpoint;
    struct micros_ipc_message msg;
    struct micros_ipc_message rep;
    micros_grant_ext_t g_clean;
    micros_grant_ext_t g_try_unmapped;
    micros_grant_ext_t g_try_ro;
    micros_grant_ext_t g_ind_narrow;
    micros_grant_ext_t g_ind_d5;
    micros_grant_ext_t g_ind_d6;
    micros_grant_ext_t g_magic;
    micros_grant_ext_t g_wild;
    struct micros_grant_vec_entry vec[4];

    for (size_t i = 0; i < 64; ++i) {
        actor_buf2[i] = (uint8_t)(0xa0U + i);
        actor_buf2[64U + i] = (uint8_t)(0x50U + i);
        actor_buf2[128U + i] = (uint8_t)(0xeeU);
    }

    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(own_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.type != 0x301U || msg.reply_token == 0) {
        fail(301, msg.type);
    }
    g_clean = read_u64(&msg.payload[0]);
    g_try_unmapped = read_u64(&msg.payload[8]);
    g_try_ro = read_u64(&msg.payload[16]);
    g_ind_narrow = read_u64(&msg.payload[24]);
    g_ind_d5 = read_u64(&msg.payload[32]);
    g_ind_d6 = read_u64(&msg.payload[40]);
    pack_msg(&rep, 0x302U, 0, 0, 0, 0, 0, 0);
    if (micros_runtime_reply(msg.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
        fail(302, 0);
    }

    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(own_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.type != 0x303U || msg.reply_token == 0) {
        fail(303, msg.type);
    }
    g_magic = read_u64(&msg.payload[0]);
    g_wild = read_u64(&msg.payload[8]);

    /* Depth 6 indirect must fail with STATE; write on READ-only narrowed indirect -> UNAUTHORIZED */
    if (micros_runtime_grant_ext_validate(
            tru_ep, g_ind_d6, 0, 16, MICROS_GRANT_PERMISSION_READ
        ) != MICROS_SYSCALL_ABI_STATE
        || micros_runtime_grant_ext_validate(
            del_ep, g_ind_narrow, 0, 16, MICROS_GRANT_PERMISSION_WRITE
        ) != MICROS_SYSCALL_ABI_UNAUTHORIZED
        || micros_runtime_grant_ext_validate(
            del_ep, g_ind_narrow, 240, 32, MICROS_GRANT_PERMISSION_READ
        ) != MICROS_SYSCALL_ABI_RANGE) {
        fail(304, 0);
    }

    /* Full 4-entry heterogeneous VSAFECOPY: indirect-narrow + depth-5 + MAGIC + WILDCARD */
    clear_bytes(vec, sizeof(vec));
    vec[0] = (struct micros_grant_vec_entry){
        .remote_endpoint = del_ep,
        .direction = MICROS_GRANT_VEC_COPY_FROM,
        .grant = g_ind_narrow,
        .grant_offset = 0,
        .local_address = (uint64_t)(uintptr_t)&actor_buf[0],
        .length = 64,
    };
    vec[1] = (struct micros_grant_vec_entry){
        .remote_endpoint = del_ep,
        .direction = MICROS_GRANT_VEC_COPY_FROM,
        .grant = g_ind_d5,
        .grant_offset = 0,
        .local_address = (uint64_t)(uintptr_t)&actor_buf[64],
        .length = 64,
    };
    vec[2] = (struct micros_grant_vec_entry){
        .remote_endpoint = tru_ep,
        .direction = MICROS_GRANT_VEC_COPY_TO,
        .grant = g_magic,
        .grant_offset = 0,
        .local_address = (uint64_t)(uintptr_t)&actor_buf2[0],
        .length = 64,
    };
    vec[3] = (struct micros_grant_vec_entry){
        .remote_endpoint = tru_ep,
        .direction = MICROS_GRANT_VEC_COPY_FROM,
        .grant = g_wild,
        .grant_offset = 0,
        .local_address = (uint64_t)(uintptr_t)&actor_buf[128],
        .length = 64,
    };
    if (micros_runtime_grant_ext_vsafecopy(vec, 4) != 4
        || vec[0].result != 0 || vec[1].result != 0
        || vec[2].result != 0 || vec[3].result != 0) {
        fail(305, (uint64_t)vec[0].result);
    }
    for (size_t i = 0; i < 64; ++i) {
        if (actor_buf[i] != (uint8_t)((0x20U + 64U + i) & 0xffU)
            || actor_buf[64U + i] != (uint8_t)((0x20U + i) & 0xffU)
            || actor_buf[128U + i] != (uint8_t)((0x20U + i) & 0xffU)) {
            fail(306, i);
        }
    }

    /* Anti-spoof test: local unmapped VA on g_clean returns MEMORY_FAULT without marking FAULTED! */
    clear_bytes(vec, sizeof(vec));
    vec[0] = (struct micros_grant_vec_entry){
        .remote_endpoint = own_ep,
        .direction = MICROS_GRANT_VEC_COPY_FROM,
        .flags = MICROS_GRANT_EXT_COPY_FLAG_TRY,
        .grant = g_clean,
        .grant_offset = 0,
        .local_address = UNMAPPED_TEST_VA,
        .length = 64,
    };
    if (micros_runtime_grant_ext_vsafecopy(vec, 1) != 0
        || vec[0].result != MICROS_SYSCALL_ABI_MEMORY_FAULT) {
        fail(307, (uint64_t)vec[0].result);
    }

    /* Partial-progress VSAFECOPY: [0]=g_clean(OK), [1]=g_magic(OK), [2]=g_try_unmapped(FAULT), [3]=skipped! */
    clear_bytes(vec, sizeof(vec));
    vec[0] = (struct micros_grant_vec_entry){
        .remote_endpoint = own_ep,
        .direction = MICROS_GRANT_VEC_COPY_FROM,
        .grant = g_clean,
        .grant_offset = 0,
        .local_address = (uint64_t)(uintptr_t)&actor_buf[256],
        .length = 64,
    };
    vec[1] = (struct micros_grant_vec_entry){
        .remote_endpoint = tru_ep,
        .direction = MICROS_GRANT_VEC_COPY_TO,
        .grant = g_magic,
        .grant_offset = 64,
        .local_address = (uint64_t)(uintptr_t)&actor_buf2[64],
        .length = 64,
    };
    vec[2] = (struct micros_grant_vec_entry){
        .remote_endpoint = own_ep,
        .direction = MICROS_GRANT_VEC_COPY_FROM,
        .grant = g_try_unmapped,
        .grant_offset = 0,
        .local_address = (uint64_t)(uintptr_t)&actor_buf[320],
        .length = 64,
    };
    vec[3] = (struct micros_grant_vec_entry){
        .remote_endpoint = tru_ep,
        .direction = MICROS_GRANT_VEC_COPY_TO,
        .grant = g_magic,
        .grant_offset = 128,
        .local_address = (uint64_t)(uintptr_t)&actor_buf2[128],
        .length = 64,
    };
    if (micros_runtime_grant_ext_vsafecopy(vec, 4) != 2
        || vec[0].result != MICROS_SYSCALL_ABI_OK
        || vec[1].result != MICROS_SYSCALL_ABI_OK
        || vec[2].result != MICROS_SYSCALL_ABI_MEMORY_FAULT
        || vec[3].result != 0) {
        fail(308, (uint64_t)vec[2].result);
    }

    /* Remote read-only page Sv39 write fault on g_try_ro marks FAULTED! */
    clear_bytes(vec, sizeof(vec));
    vec[0] = (struct micros_grant_vec_entry){
        .remote_endpoint = own_ep,
        .direction = MICROS_GRANT_VEC_COPY_TO,
        .grant = g_try_ro,
        .grant_offset = 0,
        .local_address = (uint64_t)(uintptr_t)&actor_buf2[0],
        .length = 16,
    };
    if (micros_runtime_grant_ext_vsafecopy(vec, 1) != 0
        || vec[0].result != MICROS_SYSCALL_ABI_MEMORY_FAULT) {
        fail(309, (uint64_t)vec[0].result);
    }

    pack_msg(&rep, 0x304U, 0, 0, 0, 0, 0, 0);
    if (micros_runtime_reply(msg.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
        fail(310, 0);
    }

    /* Phase 6: After TRUSTED is closed, g_magic, g_wild, and g_ind_d5 MUST all return STALE_GRANT! */
    clear_bytes(&msg, sizeof(msg));
    if (micros_runtime_receive(own_ep, &msg) != MICROS_SYSCALL_ABI_OK
        || msg.type != 0x305U || msg.reply_token == 0) {
        fail(311, msg.type);
    }
    if (micros_runtime_grant_ext_validate(
            tru_ep, g_magic, 0, 16, MICROS_GRANT_PERMISSION_READ
        ) != MICROS_SYSCALL_ABI_STALE_GRANT
        || micros_runtime_grant_ext_validate(
            tru_ep, g_wild, 0, 16, MICROS_GRANT_PERMISSION_READ
        ) != MICROS_SYSCALL_ABI_STALE_GRANT
        || micros_runtime_grant_ext_validate(
            del_ep, g_ind_d5, 0, 16, MICROS_GRANT_PERMISSION_READ
        ) != MICROS_SYSCALL_ABI_STALE_GRANT) {
        fail(312, 0);
    }
    pack_msg(&rep, 0x306U, 0, 0, 0, 0, 0, 0);
    if (micros_runtime_reply_receive(msg.reply_token, &rep, own_ep, &msg)
            != MICROS_SYSCALL_ABI_OK) {
        fail(313, 0);
    }
    for (;;) {
        (void)micros_runtime_receive(own_ep, &msg);
    }
}

void micros_service_main(void);

void micros_service_main(void)
{
    if (probe_data_magic != UINT64_C(0x4752455850524f42)
        || micros_bootstrap_service_config.version != 0) {
        fail(998, probe_data_magic);
    }
    switch (micros_grant_ext_test_config.role) {
    case MICROS_GRANT_EXT_ACTOR_OWNER:
        run_owner();
    case MICROS_GRANT_EXT_ACTOR_DELEGATOR:
        run_delegator();
    case MICROS_GRANT_EXT_ACTOR_TRUSTED:
        run_trusted();
    case MICROS_GRANT_EXT_ACTOR_WORKER:
        run_worker();
    default:
        fail(999, micros_grant_ext_test_config.role);
    }
}

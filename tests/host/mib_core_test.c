#include "micros/mib.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "mib_core_test FAIL at %s:%d: %s\n",               \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

struct test_hook_ctx {
    uint64_t live_queries;
    int32_t last_written_debug;
    bool fail_next_write;
};

static bool hook_on_read(
    void *ctx,
    const struct mib_node *node,
    uint8_t *val_out,
    uint32_t *len_out
)
{
    struct test_hook_ctx *h = (struct test_hook_ctx *)ctx;

    if (strcmp(node->name, "minix.mib.queries") == 0) {
        memcpy(val_out, &h->live_queries, sizeof(h->live_queries));
        *len_out = (uint32_t)sizeof(h->live_queries);
        return true;
    }
    return false;
}

static int32_t hook_on_write(
    void *ctx,
    const struct mib_node *node,
    const uint8_t *val,
    uint32_t len
)
{
    struct test_hook_ctx *h = (struct test_hook_ctx *)ctx;

    if (h->fail_next_write) {
        h->fail_next_write = false;
        return MIB_ERR_ACCES;
    }
    if (strcmp(node->name, "minix.debug_level") == 0 && len == sizeof(int32_t)) {
        memcpy(&h->last_written_debug, val, sizeof(int32_t));
    }
    return MIB_OK;
}

static void init_sample_tree(struct mib_state *st)
{
    static const int32_t oid_ostype[2] = {1, 1};
    static const int32_t oid_host[2] = {1, 10};
    static const int32_t oid_ncpu[2] = {6, 3};
    static const int32_t oid_dbg[2] = {10, 2};
    static const int32_t oid_q[2] = {10, 3};

    mib_init(st);
    (void)mib_register_string(st, oid_ostype, 2U, "kern.ostype", "micros", MIB_FLAG_READABLE, false);
    (void)mib_register_string(
        st, oid_host, 2U, "kern.hostname", "micros", MIB_FLAG_READABLE | MIB_FLAG_WRITABLE, true
    );
    (void)mib_register_int(st, oid_ncpu, 2U, "hw.ncpu", 4, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_int(
        st, oid_dbg, 2U, "minix.debug_level", 0,
        MIB_FLAG_READABLE | MIB_FLAG_WRITABLE, true, 0, 10, true
    );
    (void)mib_register_quad(st, oid_q, 2U, "minix.mib.queries", 0U, MIB_FLAG_READABLE, false, 0, 0, false);
}

static bool test_mib_queries_writes_and_lu(void)
{
    struct mib_state st;
    struct mib_state st2;
    struct mib_lu_state lu;
    struct test_hook_ctx hctx;
    struct mib_ops ops = {
        .context = &hctx,
        .on_read = hook_on_read,
        .on_write = hook_on_write,
    };
    struct mib_req req;
    struct mib_resp resp;
    int32_t iv = 0;
    uint64_t qv = 0U;

    memset(&hctx, 0, sizeof(hctx));
    hctx.live_queries = 42U;
    init_sample_tree(&st);

    /* Duplicate OID/name rejected */
    {
        static const int32_t oid_dup[2] = {1, 1};
        CHECK(!mib_register_string(&st, oid_dup, 2U, "kern.dup", "x", MIB_FLAG_READABLE, false));
    }

    /* GET by OID */
    memset(&req, 0, sizeof(req));
    req.magic = MIB_PROTO_MAGIC;
    req.version = MIB_PROTO_VERSION;
    req.op = MIB_OP_GET_OID;
    req.oid_len = 2U;
    req.oid[0] = 6;
    req.oid[1] = 3;
    mib_handle_request(&st, &ops, &req, false, &resp);
    CHECK(resp.status == MIB_OK && resp.val_type == MIB_TYPE_INT && resp.val_len == 4U);
    memcpy(&iv, resp.val, sizeof(iv));
    CHECK(iv == 4);

    /* Dynamic read hook */
    memset(&req, 0, sizeof(req));
    req.magic = MIB_PROTO_MAGIC;
    req.version = MIB_PROTO_VERSION;
    req.op = MIB_OP_GET_NAME;
    strcpy(req.name, "minix.mib.queries");
    mib_handle_request(&st, &ops, &req, false, &resp);
    CHECK(resp.status == MIB_OK && resp.val_type == MIB_TYPE_QUAD);
    memcpy(&qv, resp.val, sizeof(qv));
    CHECK(qv == 42U);

    /* NAME2OID */
    req.op = MIB_OP_NAME2OID;
    strcpy(req.name, "minix.debug_level");
    mib_handle_request(&st, &ops, &req, false, &resp);
    CHECK(resp.status == MIB_OK && resp.oid_len == 2U && resp.oid[0] == 10 && resp.oid[1] == 2);

    /* Non-root write rejected with MIB_ERR_PERM */
    req.op = MIB_OP_SET_NAME;
    req.val_type = MIB_TYPE_INT;
    req.val_len = 4U;
    iv = 7;
    memcpy(req.val, &iv, sizeof(iv));
    mib_handle_request(&st, &ops, &req, false, &resp);
    CHECK(resp.status == MIB_ERR_PERM);

    /* Read-only node write rejected even for root */
    strcpy(req.name, "hw.ncpu");
    mib_handle_request(&st, &ops, &req, true, &resp);
    CHECK(resp.status == MIB_ERR_PERM);

    /* Out-of-range write rejected with MIB_ERR_RANGE */
    strcpy(req.name, "minix.debug_level");
    iv = 99;
    memcpy(req.val, &iv, sizeof(iv));
    mib_handle_request(&st, &ops, &req, true, &resp);
    CHECK(resp.status == MIB_ERR_RANGE);

    /* Hook rejection preserves old value */
    hctx.fail_next_write = true;
    iv = 5;
    memcpy(req.val, &iv, sizeof(iv));
    mib_handle_request(&st, &ops, &req, true, &resp);
    CHECK(resp.status == MIB_ERR_ACCES);

    /* Valid root write updates value and invokes hook */
    iv = 7;
    memcpy(req.val, &iv, sizeof(iv));
    mib_handle_request(&st, &ops, &req, true, &resp);
    CHECK(resp.status == MIB_OK && hctx.last_written_debug == 7);

    /* Control-char and embedded-NUL string writes rejected */
    strcpy(req.name, "kern.hostname");
    req.val_type = MIB_TYPE_STRING;
    req.val_len = 4U;
    memcpy(req.val, "a\nb", 4U);
    mib_handle_request(&st, &ops, &req, true, &resp);
    CHECK(resp.status == MIB_ERR_INVAL);
    req.val_len = 6U;
    memcpy(req.val, "ok\0xyz", 6U);
    mib_handle_request(&st, &ops, &req, true, &resp);
    CHECK(resp.status == MIB_ERR_INVAL);

    /* Non-NUL-terminated 48-byte wire name rejected (no silent truncation) */
    memset(&req, 0, sizeof(req));
    req.magic = MIB_PROTO_MAGIC;
    req.version = MIB_PROTO_VERSION;
    req.op = MIB_OP_GET_NAME;
    memset(req.name, 'a', sizeof(req.name));
    mib_handle_request(&st, &ops, &req, false, &resp);
    CHECK(resp.status == MIB_ERR_INVAL);

    /* BSD C-caller non-NUL string write ("box", len=3) normalized to NUL-terminated (len=4) */
    memset(&req, 0, sizeof(req));
    req.magic = MIB_PROTO_MAGIC;
    req.version = MIB_PROTO_VERSION;
    req.op = MIB_OP_SET_NAME;
    strcpy(req.name, "kern.hostname");
    req.val_type = MIB_TYPE_STRING;
    req.val_len = 3U;
    memcpy(req.val, "box", 3U);
    mib_handle_request(&st, &ops, &req, true, &resp);
    CHECK(resp.status == MIB_OK && resp.val_len == 4U && strcmp((const char *)resp.val, "box") == 0);

    /* Prefix LIST_AT ("kern" matches exactly 2 nodes) */
    memset(&req, 0, sizeof(req));
    req.magic = MIB_PROTO_MAGIC;
    req.version = MIB_PROTO_VERSION;
    req.op = MIB_OP_LIST_AT;
    req.oid_len = 1U;
    strcpy(req.name, "kern");
    req.oid[0] = 0;
    mib_handle_request(&st, &ops, &req, false, &resp);
    CHECK(resp.status == MIB_OK && strcmp(resp.name, "kern.ostype") == 0);
    req.oid[0] = 1;
    mib_handle_request(&st, &ops, &req, false, &resp);
    CHECK(resp.status == MIB_OK && strcmp(resp.name, "kern.hostname") == 0);
    req.oid[0] = 2;
    mib_handle_request(&st, &ops, &req, false, &resp);
    CHECK(resp.status == MIB_ERR_NOENT);

    /* SEF Live Update save & restore preserves tunable values & counters */
    mib_save_lu_state(&st, &lu);
    init_sample_tree(&st2);
    CHECK(mib_restore_lu_state(&st2, &lu));
    CHECK(st2.lu_transfers == 1U && st2.write_count == 2U);
    memset(&req, 0, sizeof(req));
    req.magic = MIB_PROTO_MAGIC;
    req.version = MIB_PROTO_VERSION;
    req.op = MIB_OP_GET_NAME;
    strcpy(req.name, "minix.debug_level");
    mib_handle_request(&st2, NULL, &req, false, &resp);
    CHECK(resp.status == MIB_OK);
    memcpy(&iv, resp.val, sizeof(iv));
    CHECK(iv == 7);

    lu.magic = 0U;
    CHECK(!mib_restore_lu_state(&st2, &lu));

    /* Out-of-range tunable in LU state must be rejected */
    mib_save_lu_state(&st, &lu);
    for (uint32_t k = 0U; k < lu.tunable_count; ++k) {
        if (lu.tunables[k].val_type == MIB_TYPE_INT) {
            int32_t bad_v = 999;
            memcpy(lu.tunables[k].val, &bad_v, sizeof(bad_v));
        }
    }
    CHECK(!mib_restore_lu_state(&st2, &lu));
    return true;
}

int main(void)
{
    if (!test_mib_queries_writes_and_lu()) {
        return 1;
    }
    printf("mib_core_test: PASS\n");
    return 0;
}

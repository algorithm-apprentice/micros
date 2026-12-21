#ifndef MICROS_MIB_H
#define MICROS_MIB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Independent user-space MIB (sysctl) service protocol and portable core
 * tree state machine (ADR-0270).
 */
#define MIB_SOCKET_PATH "/var/run/mib.sock"
#define MIB_PROTO_MAGIC UINT32_C(0x4d494253)
#define MIB_PROTO_VERSION UINT32_C(1)
#define MIB_LU_MAGIC UINT32_C(0x4d49424c)
#define MIB_LU_VERSION UINT32_C(1)

enum {
    MIB_MAX_OID_LEN = 4,
    MIB_NAME_MAX = 48,
    MIB_VAL_MAX = 128,
    MIB_MAX_NODES = 48,
    MIB_LU_MAX_TUNABLES = 8,
};

enum mib_val_type {
    MIB_TYPE_NONE = 0,
    MIB_TYPE_INT = 1,    /* int32_t (4 bytes) */
    MIB_TYPE_QUAD = 2,   /* uint64_t (8 bytes) */
    MIB_TYPE_STRING = 3, /* NUL-terminated UTF-8/ASCII string (val_len includes NUL) */
};

#define MIB_FLAG_READABLE UINT32_C(0x00000001)
#define MIB_FLAG_WRITABLE UINT32_C(0x00000002)

enum mib_op {
    MIB_OP_GET_OID = 1,
    MIB_OP_SET_OID = 2,
    MIB_OP_GET_NAME = 3,
    MIB_OP_SET_NAME = 4,
    MIB_OP_NAME2OID = 5,
    MIB_OP_LIST_AT = 6,
};

enum mib_status {
    MIB_OK = 0,
    MIB_ERR_PERM = -1,
    MIB_ERR_NOENT = -2,
    MIB_ERR_NOMEM = -12,
    MIB_ERR_ACCES = -13,
    MIB_ERR_INVAL = -22,
    MIB_ERR_RANGE = -34,
};

struct mib_req {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    uint32_t oid_len;
    int32_t oid[MIB_MAX_OID_LEN];
    char name[MIB_NAME_MAX];
    uint32_t val_type;
    uint32_t val_len;
    uint8_t val[MIB_VAL_MAX];
};

struct mib_resp {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    int32_t status;
    uint32_t oid_len;
    int32_t oid[MIB_MAX_OID_LEN];
    char name[MIB_NAME_MAX];
    uint32_t val_type;
    uint32_t val_len;
    uint32_t flags;
    uint8_t val[MIB_VAL_MAX];
};

struct mib_lu_tunable {
    uint32_t oid_len;
    int32_t oid[MIB_MAX_OID_LEN];
    uint32_t val_type;
    uint32_t val_len;
    uint8_t val[MIB_VAL_MAX];
};

struct mib_lu_state {
    uint32_t magic;
    uint32_t version;
    uint64_t query_count;
    uint64_t write_count;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
    uint32_t tunable_count;
    uint32_t reserved;
    struct mib_lu_tunable tunables[MIB_LU_MAX_TUNABLES];
};

_Static_assert(sizeof(struct mib_req) == 216U, "mib_req wire ABI");
_Static_assert(sizeof(struct mib_resp) == 224U, "mib_resp wire ABI");
_Static_assert(sizeof(struct mib_lu_state) <= 4096U, "mib_lu_state fits SEF 4 KiB grant");

struct mib_node {
    bool in_use;
    uint32_t oid_len;
    int32_t oid[MIB_MAX_OID_LEN];
    char name[MIB_NAME_MAX];
    uint32_t val_type;
    uint32_t flags;
    uint32_t val_len;
    uint8_t val[MIB_VAL_MAX];
    int64_t min_val;
    int64_t max_val;
    bool has_range;
    bool persist_lu;
};

struct mib_ops {
    void *context;
    /* Optional dynamic read hook: returns true if handled (writes val_out & *len_out). */
    bool (*on_read)(
        void *context,
        const struct mib_node *node,
        uint8_t *val_out,
        uint32_t *len_out
    );
    /* Optional write hook: returns MIB_OK if applied, or negative mib_status on error. */
    int32_t (*on_write)(
        void *context,
        const struct mib_node *node,
        const uint8_t *val,
        uint32_t len
    );
};

struct mib_state {
    size_t node_count;
    struct mib_node nodes[MIB_MAX_NODES];
    uint64_t query_count;
    uint64_t write_count;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
};

void mib_init(struct mib_state *st);

bool mib_register_int(
    struct mib_state *st,
    const int32_t *oid,
    uint32_t oid_len,
    const char *name,
    int32_t initial,
    uint32_t flags,
    bool has_range,
    int64_t min_val,
    int64_t max_val,
    bool persist_lu
);

bool mib_register_quad(
    struct mib_state *st,
    const int32_t *oid,
    uint32_t oid_len,
    const char *name,
    uint64_t initial,
    uint32_t flags,
    bool has_range,
    int64_t min_val,
    int64_t max_val,
    bool persist_lu
);

bool mib_register_string(
    struct mib_state *st,
    const int32_t *oid,
    uint32_t oid_len,
    const char *name,
    const char *initial,
    uint32_t flags,
    bool persist_lu
);

void mib_handle_request(
    struct mib_state *st,
    const struct mib_ops *ops,
    const struct mib_req *req,
    bool caller_is_root,
    struct mib_resp *resp
);

void mib_save_lu_state(const struct mib_state *st, struct mib_lu_state *out);
bool mib_restore_lu_state(struct mib_state *st, const struct mib_lu_state *in);

#endif

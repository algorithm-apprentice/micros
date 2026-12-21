#include "micros/mib.h"

#include <string.h>

static bool mib_name_valid(const char *name)
{
    size_t len = 0U;

    if (name == NULL || name[0] == '\0' || name[0] == '.') {
        return false;
    }
    while (len < MIB_NAME_MAX && name[len] != '\0') {
        char c = name[len];
        bool ok = (c >= 'a' && c <= 'z')
            || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9')
            || c == '.' || c == '_' || c == '-';

        if (!ok) {
            return false;
        }
        ++len;
    }
    return len > 0U && len < MIB_NAME_MAX && name[len - 1U] != '.';
}

static bool mib_oid_eq(
    const int32_t *a,
    uint32_t alen,
    const int32_t *b,
    uint32_t blen
)
{
    if (alen != blen) {
        return false;
    }
    for (uint32_t i = 0U; i < alen; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static struct mib_node *mib_find_by_oid(
    struct mib_state *st,
    const int32_t *oid,
    uint32_t oid_len
)
{
    if (oid_len == 0U || oid_len > MIB_MAX_OID_LEN) {
        return NULL;
    }
    for (size_t i = 0U; i < st->node_count; ++i) {
        if (st->nodes[i].in_use && mib_oid_eq(st->nodes[i].oid, st->nodes[i].oid_len, oid, oid_len)) {
            return &st->nodes[i];
        }
    }
    return NULL;
}

static struct mib_node *mib_find_by_name(struct mib_state *st, const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return NULL;
    }
    for (size_t i = 0U; i < st->node_count; ++i) {
        if (st->nodes[i].in_use && strcmp(st->nodes[i].name, name) == 0) {
            return &st->nodes[i];
        }
    }
    return NULL;
}

static bool mib_prefix_matches(const char *node_name, const char *prefix)
{
    size_t plen;

    if (prefix == NULL || prefix[0] == '\0') {
        return true;
    }
    plen = strlen(prefix);
    if (strncmp(node_name, prefix, plen) != 0) {
        return false;
    }
    return node_name[plen] == '\0' || node_name[plen] == '.';
}

void mib_init(struct mib_state *st)
{
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
}

static struct mib_node *mib_alloc_node(
    struct mib_state *st,
    const int32_t *oid,
    uint32_t oid_len,
    const char *name,
    uint32_t val_type,
    uint32_t flags,
    bool has_range,
    int64_t min_val,
    int64_t max_val,
    bool persist_lu
)
{
    struct mib_node *n;

    if (
        st == NULL
        || oid == NULL
        || oid_len == 0U
        || oid_len > MIB_MAX_OID_LEN
        || !mib_name_valid(name)
        || st->node_count >= MIB_MAX_NODES
        || mib_find_by_oid(st, oid, oid_len) != NULL
        || mib_find_by_name(st, name) != NULL
    ) {
        return NULL;
    }
    n = &st->nodes[st->node_count++];
    memset(n, 0, sizeof(*n));
    n->in_use = true;
    n->oid_len = oid_len;
    for (uint32_t i = 0U; i < oid_len; ++i) {
        n->oid[i] = oid[i];
    }
    strncpy(n->name, name, sizeof(n->name) - 1U);
    n->val_type = val_type;
    n->flags = flags | MIB_FLAG_READABLE;
    n->has_range = has_range;
    n->min_val = min_val;
    n->max_val = max_val;
    n->persist_lu = persist_lu;
    return n;
}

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
)
{
    struct mib_node *n = mib_alloc_node(
        st, oid, oid_len, name, MIB_TYPE_INT, flags, has_range, min_val, max_val, persist_lu
    );

    if (n == NULL) {
        return false;
    }
    memcpy(n->val, &initial, sizeof(initial));
    n->val_len = (uint32_t)sizeof(initial);
    return true;
}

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
)
{
    struct mib_node *n = mib_alloc_node(
        st, oid, oid_len, name, MIB_TYPE_QUAD, flags, has_range, min_val, max_val, persist_lu
    );

    if (n == NULL) {
        return false;
    }
    memcpy(n->val, &initial, sizeof(initial));
    n->val_len = (uint32_t)sizeof(initial);
    return true;
}

bool mib_register_string(
    struct mib_state *st,
    const int32_t *oid,
    uint32_t oid_len,
    const char *name,
    const char *initial,
    uint32_t flags,
    bool persist_lu
)
{
    struct mib_node *n;
    size_t len;

    if (initial == NULL) {
        return false;
    }
    len = strlen(initial);
    if (len >= MIB_VAL_MAX) {
        return false;
    }
    n = mib_alloc_node(
        st, oid, oid_len, name, MIB_TYPE_STRING, flags, false, 0, 0, persist_lu
    );
    if (n == NULL) {
        return false;
    }
    memcpy(n->val, initial, len + 1U);
    n->val_len = (uint32_t)(len + 1U);
    return true;
}

static void mib_fill_node_resp(
    const struct mib_ops *ops,
    const struct mib_node *node,
    struct mib_resp *resp
)
{
    resp->status = MIB_OK;
    resp->oid_len = node->oid_len;
    for (uint32_t i = 0U; i < node->oid_len; ++i) {
        resp->oid[i] = node->oid[i];
    }
    memcpy(resp->name, node->name, sizeof(resp->name));
    resp->val_type = node->val_type;
    resp->flags = node->flags;
    if (ops != NULL && ops->on_read != NULL) {
        uint32_t dyn_len = MIB_VAL_MAX;

        if (ops->on_read(ops->context, node, resp->val, &dyn_len) && dyn_len <= MIB_VAL_MAX) {
            resp->val_len = dyn_len;
            return;
        }
    }
    resp->val_len = node->val_len;
    if (node->val_len > 0U && node->val_len <= MIB_VAL_MAX) {
        memcpy(resp->val, node->val, node->val_len);
    }
}

static int32_t mib_validate_value(
    const struct mib_node *node,
    const uint8_t *raw_val,
    uint32_t raw_len,
    uint8_t norm_val[MIB_VAL_MAX],
    uint32_t *norm_len_out
)
{
    if (raw_len == 0U || raw_len > MIB_VAL_MAX) {
        return MIB_ERR_INVAL;
    }
    if (node->val_type == MIB_TYPE_INT) {
        int32_t v = 0;

        if (raw_len != sizeof(int32_t)) {
            return MIB_ERR_INVAL;
        }
        memcpy(&v, raw_val, sizeof(v));
        if (node->has_range && ((int64_t)v < node->min_val || (int64_t)v > node->max_val)) {
            return MIB_ERR_RANGE;
        }
        memcpy(norm_val, &v, sizeof(v));
        *norm_len_out = (uint32_t)sizeof(v);
        return MIB_OK;
    }
    if (node->val_type == MIB_TYPE_QUAD) {
        uint64_t v = 0U;

        if (raw_len != sizeof(uint64_t)) {
            return MIB_ERR_INVAL;
        }
        memcpy(&v, raw_val, sizeof(v));
        if (node->has_range && (v > (uint64_t)node->max_val || (int64_t)v < node->min_val)) {
            return MIB_ERR_RANGE;
        }
        memcpy(norm_val, &v, sizeof(v));
        *norm_len_out = (uint32_t)sizeof(v);
        return MIB_OK;
    }
    if (node->val_type == MIB_TYPE_STRING) {
        uint32_t slen = raw_len;

        /* Accept either exact NUL-terminated string or BSD sysctl(3) non-NUL string (< MIB_VAL_MAX). */
        if (raw_val[raw_len - 1U] == 0U) {
            slen = raw_len - 1U;
        } else if (raw_len >= MIB_VAL_MAX) {
            return MIB_ERR_INVAL;
        }
        if (slen == 0U) {
            return MIB_ERR_INVAL;
        }
        for (uint32_t i = 0U; i < slen; ++i) {
            /* Reject embedded NULs (trailing garbage) and non-printable control characters. */
            if (raw_val[i] < 0x20U || raw_val[i] >= 0x7fU) {
                return MIB_ERR_INVAL;
            }
        }
        memcpy(norm_val, raw_val, slen);
        norm_val[slen] = 0U;
        *norm_len_out = slen + 1U;
        return MIB_OK;
    }
    return MIB_ERR_INVAL;
}

static int32_t mib_apply_write(
    struct mib_state *st,
    const struct mib_ops *ops,
    struct mib_node *node,
    const struct mib_req *req,
    bool caller_is_root
)
{
    uint8_t norm_val[MIB_VAL_MAX];
    uint32_t norm_len = 0U;
    int32_t rc;

    if (!caller_is_root) {
        return MIB_ERR_PERM;
    }
    if ((node->flags & MIB_FLAG_WRITABLE) == 0U) {
        return MIB_ERR_PERM;
    }
    if (req->val_type != MIB_TYPE_NONE && req->val_type != node->val_type) {
        return MIB_ERR_INVAL;
    }
    memset(norm_val, 0, sizeof(norm_val));
    rc = mib_validate_value(node, req->val, req->val_len, norm_val, &norm_len);
    if (rc != MIB_OK) {
        return rc;
    }

    if (ops != NULL && ops->on_write != NULL) {
        int32_t hook_rc = ops->on_write(ops->context, node, norm_val, norm_len);

        if (hook_rc != MIB_OK) {
            return hook_rc;
        }
    }
    memset(node->val, 0, sizeof(node->val));
    memcpy(node->val, norm_val, norm_len);
    node->val_len = norm_len;
    ++st->write_count;
    return MIB_OK;
}

void mib_handle_request(
    struct mib_state *st,
    const struct mib_ops *ops,
    const struct mib_req *req,
    bool caller_is_root,
    struct mib_resp *resp
)
{
    char safe_name[MIB_NAME_MAX];
    struct mib_node *node = NULL;
    bool needs_name;

    if (resp == NULL) {
        return;
    }
    memset(resp, 0, sizeof(*resp));
    resp->magic = MIB_PROTO_MAGIC;
    resp->version = MIB_PROTO_VERSION;
    if (st == NULL || req == NULL || req->magic != MIB_PROTO_MAGIC || req->version != MIB_PROTO_VERSION) {
        resp->status = MIB_ERR_INVAL;
        return;
    }
    resp->op = req->op;
    needs_name = (req->op == MIB_OP_GET_NAME || req->op == MIB_OP_SET_NAME
        || req->op == MIB_OP_NAME2OID || req->op == MIB_OP_LIST_AT);
    if (needs_name && memchr(req->name, '\0', sizeof(req->name)) == NULL) {
        resp->status = MIB_ERR_INVAL;
        return;
    }
    memcpy(safe_name, req->name, sizeof(safe_name));
    safe_name[sizeof(safe_name) - 1U] = '\0';

    if (req->op == MIB_OP_GET_OID) {
        ++st->query_count;
        node = mib_find_by_oid(st, req->oid, req->oid_len);
        if (node == NULL) {
            resp->status = MIB_ERR_NOENT;
            return;
        }
        mib_fill_node_resp(ops, node, resp);
        return;
    }
    if (req->op == MIB_OP_GET_NAME) {
        ++st->query_count;
        node = mib_find_by_name(st, safe_name);
        if (node == NULL) {
            resp->status = MIB_ERR_NOENT;
            return;
        }
        mib_fill_node_resp(ops, node, resp);
        return;
    }
    if (req->op == MIB_OP_NAME2OID) {
        ++st->query_count;
        node = mib_find_by_name(st, safe_name);
        if (node == NULL) {
            resp->status = MIB_ERR_NOENT;
            return;
        }
        resp->status = MIB_OK;
        resp->oid_len = node->oid_len;
        for (uint32_t i = 0U; i < node->oid_len; ++i) {
            resp->oid[i] = node->oid[i];
        }
        memcpy(resp->name, node->name, sizeof(resp->name));
        resp->val_type = node->val_type;
        resp->flags = node->flags;
        return;
    }
    if (req->op == MIB_OP_SET_OID || req->op == MIB_OP_SET_NAME) {
        int32_t rc;

        node = req->op == MIB_OP_SET_OID
            ? mib_find_by_oid(st, req->oid, req->oid_len)
            : mib_find_by_name(st, safe_name);
        if (node == NULL) {
            resp->status = MIB_ERR_NOENT;
            return;
        }
        rc = mib_apply_write(st, ops, node, req, caller_is_root);
        if (rc != MIB_OK) {
            resp->status = rc;
            return;
        }
        mib_fill_node_resp(ops, node, resp);
        return;
    }
    if (req->op == MIB_OP_LIST_AT) {
        uint32_t want_idx = req->oid_len >= 1U && req->oid[0] >= 0 ? (uint32_t)req->oid[0] : 0U;
        uint32_t seen = 0U;

        ++st->query_count;
        for (size_t i = 0U; i < st->node_count; ++i) {
            if (!st->nodes[i].in_use) {
                continue;
            }
            if (!mib_prefix_matches(st->nodes[i].name, safe_name)) {
                continue;
            }
            if (seen == want_idx) {
                mib_fill_node_resp(ops, &st->nodes[i], resp);
                return;
            }
            ++seen;
        }
        resp->status = MIB_ERR_NOENT;
        return;
    }

    resp->status = MIB_ERR_INVAL;
}

void mib_save_lu_state(const struct mib_state *st, struct mib_lu_state *out)
{
    if (st == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->magic = MIB_LU_MAGIC;
    out->version = MIB_LU_VERSION;
    out->query_count = st->query_count;
    out->write_count = st->write_count;
    out->lu_transfers = st->lu_transfers;
    out->lu_rollbacks = st->lu_rollbacks;
    for (size_t i = 0U; i < st->node_count && out->tunable_count < MIB_LU_MAX_TUNABLES; ++i) {
        const struct mib_node *n = &st->nodes[i];

        if (!n->in_use || !n->persist_lu) {
            continue;
        }
        {
            struct mib_lu_tunable *t = &out->tunables[out->tunable_count++];

            t->oid_len = n->oid_len;
            for (uint32_t k = 0U; k < n->oid_len; ++k) {
                t->oid[k] = n->oid[k];
            }
            t->val_type = n->val_type;
            t->val_len = n->val_len;
            if (n->val_len <= MIB_VAL_MAX) {
                memcpy(t->val, n->val, n->val_len);
            }
        }
    }
}

bool mib_restore_lu_state(struct mib_state *st, const struct mib_lu_state *in)
{
    if (
        st == NULL
        || in == NULL
        || in->magic != MIB_LU_MAGIC
        || in->version != MIB_LU_VERSION
        || in->tunable_count > MIB_LU_MAX_TUNABLES
    ) {
        return false;
    }
    st->query_count = in->query_count;
    st->write_count = in->write_count;
    st->lu_transfers = in->lu_transfers + 1U;
    st->lu_rollbacks = in->lu_rollbacks;
    for (uint32_t i = 0U; i < in->tunable_count; ++i) {
        const struct mib_lu_tunable *t = &in->tunables[i];
        struct mib_node *n = mib_find_by_oid(st, t->oid, t->oid_len);
        uint8_t norm_val[MIB_VAL_MAX];
        uint32_t norm_len = 0U;

        if (n == NULL) {
            continue;
        }
        if (!n->persist_lu || n->val_type != t->val_type) {
            return false;
        }
        memset(norm_val, 0, sizeof(norm_val));
        if (mib_validate_value(n, t->val, t->val_len, norm_val, &norm_len) != MIB_OK) {
            return false;
        }
        memset(n->val, 0, sizeof(n->val));
        memcpy(n->val, norm_val, norm_len);
        n->val_len = norm_len;
    }
    return true;
}

#include "lib/posix/posix_ndbm_core.h"

#include <stdlib.h>
#include <string.h>

static const uint8_t NDBM_MAGIC[8] = {'M', 'D', 'B', 'M', '0', '0', '0', '1'};

static uint64_t ndbm_fnv1a(const uint8_t *data, size_t len)
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0U; i < len; ++i) {
        h ^= (uint64_t)data[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static uint32_t ndbm_rd32(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t ndbm_rd64(const uint8_t *p)
{
    return (uint64_t)ndbm_rd32(p) | ((uint64_t)ndbm_rd32(p + 4U) << 32);
}

static void ndbm_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void ndbm_wr64(uint8_t *p, uint64_t v)
{
    ndbm_wr32(p, (uint32_t)(v & UINT32_MAX));
    ndbm_wr32(p + 4U, (uint32_t)(v >> 32));
}

void micros_ndbm_init(struct micros_ndbm_db *db, bool read_only)
{
    memset(db, 0, sizeof(*db));
    db->read_only = read_only;
}

void micros_ndbm_destroy(struct micros_ndbm_db *db)
{
    if (db == NULL) {
        return;
    }
    for (size_t i = 0U; i < db->count; ++i) {
        free(db->entries[i].key);
        free(db->entries[i].val);
    }
    free(db->entries);
    memset(db, 0, sizeof(*db));
}

static int ndbm_find_index(const struct micros_ndbm_db *db, const uint8_t *key, size_t klen, uint64_t h)
{
    for (size_t i = 0U; i < db->count; ++i) {
        if (db->entries[i].hash == h && db->entries[i].klen == klen
            && (klen == 0U || memcmp(db->entries[i].key, key, klen) == 0)) {
            return (int)i;
        }
    }
    return -1;
}

static uint8_t *ndbm_dup_bytes(const uint8_t *src, size_t len)
{
    uint8_t *out = (uint8_t *)malloc(len > 0U ? len : 1U);
    if (out == NULL) {
        return NULL;
    }
    if (len > 0U && src != NULL) {
        memcpy(out, src, len);
    } else if (len == 0U) {
        out[0] = 0U;
    }
    return out;
}

int micros_ndbm_store(
    struct micros_ndbm_db *db,
    const uint8_t *key,
    size_t klen,
    const uint8_t *val,
    size_t vlen,
    int mode
)
{
    if (db == NULL || db->read_only || (key == NULL && klen > 0U) || (val == NULL && vlen > 0U)
        || (mode != MICROS_NDBM_INSERT && mode != MICROS_NDBM_REPLACE)) {
        if (db != NULL) db->err_flag = 1;
        return -1;
    }
    if (klen > MICROS_NDBM_MAX_BYTES || vlen > MICROS_NDBM_MAX_BYTES) {
        db->err_flag = 1;
        return -1;
    }
    uint64_t h = ndbm_fnv1a(key, klen);
    int idx = ndbm_find_index(db, key, klen, h);
    if (idx >= 0) {
        if (mode == MICROS_NDBM_INSERT) {
            return 1;
        }
        size_t base_bytes = db->total_pag_bytes - db->entries[idx].vlen;
        if (vlen > MICROS_NDBM_MAX_BYTES - base_bytes) {
            db->err_flag = 1;
            return -1;
        }
        uint8_t *nv = ndbm_dup_bytes(val, vlen);
        if (nv == NULL) {
            db->err_flag = 1;
            return -1;
        }
        free(db->entries[idx].val);
        db->entries[idx].val = nv;
        db->entries[idx].vlen = vlen;
        db->total_pag_bytes = base_bytes + vlen;
        db->dirty = true;
        return 0;
    }
    if (db->count >= MICROS_NDBM_MAX_RECORDS
        || klen > MICROS_NDBM_MAX_BYTES - 8U
        || vlen > MICROS_NDBM_MAX_BYTES - 8U - klen
        || 8U + klen + vlen > MICROS_NDBM_MAX_BYTES - db->total_pag_bytes) {
        db->err_flag = 1;
        return -1;
    }
    uint8_t *nk = ndbm_dup_bytes(key, klen);
    uint8_t *nv = ndbm_dup_bytes(val, vlen);
    if (nk == NULL || nv == NULL) {
        free(nk);
        free(nv);
        db->err_flag = 1;
        return -1;
    }
    if (db->count >= db->cap) {
        size_t nc = db->cap == 0U ? 16U : db->cap * 2U;
        struct micros_ndbm_entry *ne = (struct micros_ndbm_entry *)realloc(db->entries, nc * sizeof(*ne));
        if (ne == NULL) {
            free(nk);
            free(nv);
            db->err_flag = 1;
            return -1;
        }
        db->entries = ne;
        db->cap = nc;
    }
    db->entries[db->count++] = (struct micros_ndbm_entry){
        .key = nk,
        .klen = klen,
        .val = nv,
        .vlen = vlen,
        .hash = h,
    };
    db->total_pag_bytes += 8U + klen + vlen;
    db->dirty = true;
    return 0;
}

const uint8_t *micros_ndbm_fetch(
    const struct micros_ndbm_db *db,
    const uint8_t *key,
    size_t klen,
    size_t *vlen_out
)
{
    if (vlen_out != NULL) *vlen_out = 0U;
    if (db == NULL || (key == NULL && klen > 0U)) {
        return NULL;
    }
    uint64_t h = ndbm_fnv1a(key, klen);
    int idx = ndbm_find_index(db, key, klen, h);
    if (idx < 0) {
        return NULL;
    }
    if (vlen_out != NULL) *vlen_out = db->entries[idx].vlen;
    return db->entries[idx].val;
}

int micros_ndbm_delete(struct micros_ndbm_db *db, const uint8_t *key, size_t klen)
{
    if (db == NULL || db->read_only || (key == NULL && klen > 0U)) {
        if (db != NULL) db->err_flag = 1;
        return -1;
    }
    uint64_t h = ndbm_fnv1a(key, klen);
    int idx = ndbm_find_index(db, key, klen, h);
    if (idx < 0) {
        return -1;
    }
    db->total_pag_bytes -= 8U + db->entries[idx].klen + db->entries[idx].vlen;
    free(db->entries[idx].key);
    free(db->entries[idx].val);
    size_t ui = (size_t)idx;
    if (ui + 1U < db->count) {
        memmove(&db->entries[ui], &db->entries[ui + 1U], (db->count - ui - 1U) * sizeof(*db->entries));
    }
    --db->count;
    if (db->iter_pos > ui) {
        --db->iter_pos;
    }
    db->dirty = true;
    return 0;
}

const uint8_t *micros_ndbm_firstkey(struct micros_ndbm_db *db, size_t *klen_out)
{
    if (klen_out != NULL) *klen_out = 0U;
    if (db == NULL || db->count == 0U) {
        return NULL;
    }
    db->iter_pos = 1U;
    if (klen_out != NULL) *klen_out = db->entries[0].klen;
    return db->entries[0].key;
}

const uint8_t *micros_ndbm_nextkey(struct micros_ndbm_db *db, size_t *klen_out)
{
    if (klen_out != NULL) *klen_out = 0U;
    if (db == NULL || db->iter_pos >= db->count) {
        return NULL;
    }
    size_t pos = db->iter_pos++;
    if (klen_out != NULL) *klen_out = db->entries[pos].klen;
    return db->entries[pos].key;
}

int micros_ndbm_deserialize(
    struct micros_ndbm_db *db,
    const uint8_t *dir_bytes,
    size_t dir_len,
    const uint8_t *pag_bytes,
    size_t pag_len
)
{
    if (db == NULL) {
        return -1;
    }
    if (dir_len == 0U && pag_len == 0U) {
        return 0;
    }
    if (dir_bytes == NULL || dir_len < MICROS_NDBM_DIR_HEADER_SIZE) {
        return -1;
    }
    if (memcmp(dir_bytes, NDBM_MAGIC, 8U) != 0) {
        return -1;
    }
    uint32_t ver = ndbm_rd32(dir_bytes + 8U);
    uint32_t cnt = ndbm_rd32(dir_bytes + 12U);
    uint64_t expected_pag_len = ndbm_rd64(dir_bytes + 16U);
    uint64_t expected_hash = ndbm_rd64(dir_bytes + 24U);

    if (ver != 1U || cnt > MICROS_NDBM_MAX_RECORDS || expected_pag_len != (uint64_t)pag_len
        || pag_len > MICROS_NDBM_MAX_BYTES) {
        return -1;
    }
    if (pag_len > 0U && pag_bytes == NULL) {
        return -1;
    }
    if (ndbm_fnv1a(pag_bytes, pag_len) != expected_hash) {
        return -1;
    }

    bool saved_ro = db->read_only;
    db->read_only = false;
    size_t off = 0U;
    for (uint32_t i = 0U; i < cnt; ++i) {
        if (pag_len - off < 8U) {
            micros_ndbm_destroy(db);
            micros_ndbm_init(db, saved_ro);
            return -1;
        }
        uint32_t klen = ndbm_rd32(pag_bytes + off);
        uint32_t vlen = ndbm_rd32(pag_bytes + off + 4U);
        off += 8U;
        if ((size_t)klen > pag_len - off || (size_t)vlen > pag_len - off - (size_t)klen) {
            micros_ndbm_destroy(db);
            micros_ndbm_init(db, saved_ro);
            return -1;
        }
        const uint8_t *kp = pag_bytes + off;
        off += (size_t)klen;
        const uint8_t *vp = pag_bytes + off;
        off += (size_t)vlen;
        if (micros_ndbm_store(db, kp, (size_t)klen, vp, (size_t)vlen, MICROS_NDBM_REPLACE) < 0) {
            micros_ndbm_destroy(db);
            micros_ndbm_init(db, saved_ro);
            return -1;
        }
    }
    if (off != pag_len) {
        micros_ndbm_destroy(db);
        micros_ndbm_init(db, saved_ro);
        return -1;
    }
    db->read_only = saved_ro;
    db->dirty = false;
    return 0;
}

int micros_ndbm_serialize(
    const struct micros_ndbm_db *db,
    uint8_t **dir_out,
    size_t *dir_len_out,
    uint8_t **pag_out,
    size_t *pag_len_out
)
{
    if (db == NULL || dir_out == NULL || dir_len_out == NULL || pag_out == NULL || pag_len_out == NULL) {
        return -1;
    }
    size_t total = 0U;
    for (size_t i = 0U; i < db->count; ++i) {
        if (db->entries[i].klen > MICROS_NDBM_MAX_BYTES
            || db->entries[i].vlen > MICROS_NDBM_MAX_BYTES
            || 8U + db->entries[i].klen + db->entries[i].vlen > MICROS_NDBM_MAX_BYTES - total) {
            return -1;
        }
        total += 8U + db->entries[i].klen + db->entries[i].vlen;
    }

    uint8_t *dir_buf = (uint8_t *)calloc(1U, MICROS_NDBM_DIR_HEADER_SIZE);
    uint8_t *pag_buf = (uint8_t *)malloc(total > 0U ? total : 1U);
    if (dir_buf == NULL || pag_buf == NULL) {
        free(dir_buf);
        free(pag_buf);
        return -1;
    }

    size_t off = 0U;
    for (size_t i = 0U; i < db->count; ++i) {
        ndbm_wr32(pag_buf + off, (uint32_t)db->entries[i].klen);
        ndbm_wr32(pag_buf + off + 4U, (uint32_t)db->entries[i].vlen);
        off += 8U;
        if (db->entries[i].klen > 0U) {
            memcpy(pag_buf + off, db->entries[i].key, db->entries[i].klen);
            off += db->entries[i].klen;
        }
        if (db->entries[i].vlen > 0U) {
            memcpy(pag_buf + off, db->entries[i].val, db->entries[i].vlen);
            off += db->entries[i].vlen;
        }
    }

    memcpy(dir_buf, NDBM_MAGIC, 8U);
    ndbm_wr32(dir_buf + 8U, 1U);
    ndbm_wr32(dir_buf + 12U, (uint32_t)db->count);
    ndbm_wr64(dir_buf + 16U, (uint64_t)total);
    ndbm_wr64(dir_buf + 24U, ndbm_fnv1a(pag_buf, total));

    *dir_out = dir_buf;
    *dir_len_out = MICROS_NDBM_DIR_HEADER_SIZE;
    *pag_out = pag_buf;
    *pag_len_out = total;
    return 0;
}

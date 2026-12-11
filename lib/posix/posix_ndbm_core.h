#ifndef MICROS_LIB_POSIX_NDBM_CORE_H
#define MICROS_LIB_POSIX_NDBM_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_NDBM_INSERT = 0,
    MICROS_NDBM_REPLACE = 1,
    MICROS_NDBM_DIR_HEADER_SIZE = 32U,
    MICROS_NDBM_MAX_RECORDS = 65536U,
    MICROS_NDBM_MAX_BYTES = 16U * 1024U * 1024U
};

struct micros_ndbm_entry {
    uint8_t *key;
    size_t klen;
    uint8_t *val;
    size_t vlen;
    uint64_t hash;
};

struct micros_ndbm_db {
    struct micros_ndbm_entry *entries;
    size_t count;
    size_t cap;
    size_t total_pag_bytes;
    size_t iter_pos;
    bool dirty;
    bool read_only;
    int err_flag;
};

void micros_ndbm_init(struct micros_ndbm_db *db, bool read_only);
void micros_ndbm_destroy(struct micros_ndbm_db *db);

/* Returns 0 on success, -1 on corrupt/truncated input or OOM. */
int micros_ndbm_deserialize(
    struct micros_ndbm_db *db,
    const uint8_t *dir_bytes,
    size_t dir_len,
    const uint8_t *pag_bytes,
    size_t pag_len
);

/* Serializes into newly allocated *dir_out (32 bytes) and *pag_out. Returns 0 or -1. */
int micros_ndbm_serialize(
    const struct micros_ndbm_db *db,
    uint8_t **dir_out,
    size_t *dir_len_out,
    uint8_t **pag_out,
    size_t *pag_len_out
);

/* Returns pointer to internal value bytes (NULL if not found). */
const uint8_t *micros_ndbm_fetch(
    const struct micros_ndbm_db *db,
    const uint8_t *key,
    size_t klen,
    size_t *vlen_out
);

/* Returns 0 on stored, 1 if DBM_INSERT and key exists, -1 on error/read_only/OOM. */
int micros_ndbm_store(
    struct micros_ndbm_db *db,
    const uint8_t *key,
    size_t klen,
    const uint8_t *val,
    size_t vlen,
    int mode
);

/* Returns 0 on deleted, -1 if not found or read_only. */
int micros_ndbm_delete(
    struct micros_ndbm_db *db,
    const uint8_t *key,
    size_t klen
);

const uint8_t *micros_ndbm_firstkey(struct micros_ndbm_db *db, size_t *klen_out);
const uint8_t *micros_ndbm_nextkey(struct micros_ndbm_db *db, size_t *klen_out);

#endif

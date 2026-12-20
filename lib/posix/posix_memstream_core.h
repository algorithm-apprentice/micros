#ifndef PLIBC_LIB_POSIX_MEMSTREAM_CORE_H
#define PLIBC_LIB_POSIX_MEMSTREAM_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PLIBC_MEM_SEEK_SET = 0,
    PLIBC_MEM_SEEK_CUR = 1,
    PLIBC_MEM_SEEK_END = 2,
};

struct plibc_fmem_state {
    uint8_t *buf;
    size_t cap;
    size_t pos;
    size_t len;
    bool owned;
    bool readable;
    bool writable;
    bool append;
    bool binary;
    bool update;
    bool dirty;
};

struct plibc_mstream_state {
    char **user_bufp;
    size_t *user_sizep;
    uint8_t *buf;
    size_t cap;
    size_t pos;
    size_t len;
    bool has_saved;
    size_t saved_pos;
    uint8_t saved_byte;
};

struct plibc_fmem_state *plibc_fmem_create(
    void *buf,
    size_t size,
    const char *mode,
    int *err_out
);
int64_t plibc_fmem_read(struct plibc_fmem_state *st, uint8_t *dst, size_t len);
int64_t plibc_fmem_write(
    struct plibc_fmem_state *st,
    const uint8_t *src,
    size_t len,
    int *err_out
);
int64_t plibc_fmem_seek(
    struct plibc_fmem_state *st,
    int64_t offset,
    int whence,
    int *err_out
);
int plibc_fmem_flush(struct plibc_fmem_state *st);
int plibc_fmem_close(struct plibc_fmem_state *st);

struct plibc_mstream_state *plibc_mstream_create(
    char **bufp,
    size_t *sizep,
    int *err_out
);
int64_t plibc_mstream_write(
    struct plibc_mstream_state *st,
    const uint8_t *src,
    size_t len,
    int *err_out
);
int64_t plibc_mstream_seek(
    struct plibc_mstream_state *st,
    int64_t offset,
    int whence,
    int *err_out
);
int plibc_mstream_flush(struct plibc_mstream_state *st);
int plibc_mstream_close(struct plibc_mstream_state *st);
void plibc_mstream_destroy(struct plibc_mstream_state *st);

#endif

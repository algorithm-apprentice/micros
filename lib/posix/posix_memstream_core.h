#ifndef MICROS_LIB_POSIX_MEMSTREAM_CORE_H
#define MICROS_LIB_POSIX_MEMSTREAM_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_MEM_SEEK_SET = 0,
    MICROS_MEM_SEEK_CUR = 1,
    MICROS_MEM_SEEK_END = 2,
};

struct micros_fmem_state {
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

struct micros_mstream_state {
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

struct micros_fmem_state *micros_fmem_create(
    void *buf,
    size_t size,
    const char *mode,
    int *err_out
);
int64_t micros_fmem_read(struct micros_fmem_state *st, uint8_t *dst, size_t len);
int64_t micros_fmem_write(
    struct micros_fmem_state *st,
    const uint8_t *src,
    size_t len,
    int *err_out
);
int64_t micros_fmem_seek(
    struct micros_fmem_state *st,
    int64_t offset,
    int whence,
    int *err_out
);
int micros_fmem_flush(struct micros_fmem_state *st);
int micros_fmem_close(struct micros_fmem_state *st);

struct micros_mstream_state *micros_mstream_create(
    char **bufp,
    size_t *sizep,
    int *err_out
);
int64_t micros_mstream_write(
    struct micros_mstream_state *st,
    const uint8_t *src,
    size_t len,
    int *err_out
);
int64_t micros_mstream_seek(
    struct micros_mstream_state *st,
    int64_t offset,
    int whence,
    int *err_out
);
int micros_mstream_flush(struct micros_mstream_state *st);
int micros_mstream_close(struct micros_mstream_state *st);
void micros_mstream_destroy(struct micros_mstream_state *st);

#endif

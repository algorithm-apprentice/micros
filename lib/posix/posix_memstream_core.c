#include "lib/posix/posix_memstream_core.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static bool fmem_parse_mode(
    const char *mode,
    bool *readable_out,
    bool *writable_out,
    bool *append_out,
    bool *binary_out,
    bool *update_out,
    char *kind_out
)
{
    bool seen_b = false;
    bool seen_plus = false;

    if (mode == NULL || (mode[0] != 'r' && mode[0] != 'w' && mode[0] != 'a')) {
        return false;
    }
    for (size_t i = 1; mode[i] != '\0'; ++i) {
        if (mode[i] == 'b') {
            if (seen_b) {
                return false;
            }
            seen_b = true;
        } else if (mode[i] == '+') {
            if (seen_plus) {
                return false;
            }
            seen_plus = true;
        } else {
            return false;
        }
    }
    *kind_out = mode[0];
    *binary_out = seen_b;
    *update_out = seen_plus;
    *append_out = (mode[0] == 'a');
    *readable_out = (mode[0] == 'r') || seen_plus;
    *writable_out = (mode[0] != 'r') || seen_plus;
    return true;
}

struct micros_fmem_state *micros_fmem_create(
    void *buf,
    size_t size,
    const char *mode,
    int *err_out
)
{
    bool readable = false;
    bool writable = false;
    bool append = false;
    bool binary = false;
    bool update = false;
    char kind = '\0';
    struct micros_fmem_state *st;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (!fmem_parse_mode(mode, &readable, &writable, &append, &binary, &update, &kind)) {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return NULL;
    }
    if (buf == NULL && !update) {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return NULL;
    }
    st = (struct micros_fmem_state *)calloc(1U, sizeof(*st));
    if (st == NULL) {
        if (err_out != NULL) {
            *err_out = ENOMEM;
        }
        return NULL;
    }
    st->cap = size;
    st->readable = readable;
    st->writable = writable;
    st->append = append;
    st->binary = binary;
    st->update = update;
    if (buf == NULL) {
        size_t alloc_size = size > 0 ? size : 1U;

        st->buf = (uint8_t *)calloc(alloc_size, 1U);
        if (st->buf == NULL) {
            free(st);
            if (err_out != NULL) {
                *err_out = ENOMEM;
            }
            return NULL;
        }
        st->owned = true;
        st->pos = 0;
        st->len = 0;
    } else {
        st->buf = (uint8_t *)buf;
        st->owned = false;
        if (kind == 'r') {
            st->pos = 0;
            st->len = size;
        } else if (kind == 'w') {
            st->pos = 0;
            st->len = 0;
            if (size > 0) {
                st->buf[0] = '\0';
            }
        } else {
            const uint8_t *nul = size > 0 ? (const uint8_t *)memchr(st->buf, '\0', size) : NULL;

            st->pos = nul != NULL ? (size_t)(nul - st->buf) : size;
            st->len = st->pos;
        }
    }
    return st;
}

int64_t micros_fmem_read(struct micros_fmem_state *st, uint8_t *dst, size_t len)
{
    size_t avail;
    size_t take;

    if (st == NULL || dst == NULL || len == 0 || st->pos >= st->len) {
        return 0;
    }
    avail = st->len - st->pos;
    take = len < avail ? len : avail;
    if ((uint64_t)take > (uint64_t)INT64_MAX) {
        take = (size_t)INT64_MAX;
    }
    memcpy(dst, st->buf + st->pos, take);
    st->pos += take;
    return (int64_t)take;
}

int64_t micros_fmem_write(
    struct micros_fmem_state *st,
    const uint8_t *src,
    size_t len,
    int *err_out
)
{
    size_t space;
    size_t take;

    if (st == NULL || src == NULL) {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return -1;
    }
    if (len == 0) {
        return 0;
    }
    if (st->append) {
        st->pos = st->len;
    }
    if (st->pos >= st->cap) {
        if (err_out != NULL) {
            *err_out = ENOSPC;
        }
        return -1;
    }
    space = st->cap - st->pos;
    take = len < space ? len : space;
    if ((uint64_t)take > (uint64_t)INT64_MAX) {
        take = (size_t)INT64_MAX;
    }
    if (st->pos > st->len) {
        memset(st->buf + st->len, 0, st->pos - st->len);
    }
    memcpy(st->buf + st->pos, src, take);
    st->pos += take;
    if (st->pos > st->len) {
        st->len = st->pos;
    }
    st->dirty = true;
    return (int64_t)take;
}

int64_t micros_fmem_seek(
    struct micros_fmem_state *st,
    int64_t offset,
    int whence,
    int *err_out
)
{
    size_t base;
    size_t target;

    if (st == NULL) {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return -1;
    }
    if (whence == MICROS_MEM_SEEK_SET) {
        base = 0;
    } else if (whence == MICROS_MEM_SEEK_CUR) {
        base = st->pos;
    } else if (whence == MICROS_MEM_SEEK_END) {
        base = st->len;
    } else {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return -1;
    }
    if (offset < 0) {
        uint64_t mag = (uint64_t)(-(offset + 1)) + UINT64_C(1);

        if (mag > (uint64_t)base) {
            if (err_out != NULL) {
                *err_out = EINVAL;
            }
            return -1;
        }
        target = base - (size_t)mag;
    } else {
        if ((uint64_t)offset > (uint64_t)(st->cap - base)) {
            if (err_out != NULL) {
                *err_out = EINVAL;
            }
            return -1;
        }
        target = base + (size_t)offset;
    }
    if ((uint64_t)target > (uint64_t)INT64_MAX) {
        if (err_out != NULL) {
            *err_out = EOVERFLOW;
        }
        return -1;
    }
    st->pos = target;
    return (int64_t)target;
}

int micros_fmem_flush(struct micros_fmem_state *st)
{
    if (st == NULL) {
        return 0;
    }
    if (st->writable && st->dirty) {
        if (!st->update) {
            if (st->pos < st->cap) {
                st->buf[st->pos] = '\0';
            }
        } else if (st->len < st->cap) {
            st->buf[st->len] = '\0';
        }
        st->dirty = false;
    }
    return 0;
}

int micros_fmem_close(struct micros_fmem_state *st)
{
    if (st == NULL) {
        return 0;
    }
    (void)micros_fmem_flush(st);
    if (st->owned) {
        free(st->buf);
    }
    free(st);
    return 0;
}

/* ---- open_memstream() dynamic growing memory stream ---- */

static void mstream_restore_saved(struct micros_mstream_state *st)
{
    if (st->has_saved) {
        st->buf[st->saved_pos] = st->saved_byte;
        st->has_saved = false;
    }
}

struct micros_mstream_state *micros_mstream_create(
    char **bufp,
    size_t *sizep,
    int *err_out
)
{
    struct micros_mstream_state *st;

    if (err_out != NULL) {
        *err_out = 0;
    }
    if (bufp == NULL || sizep == NULL) {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return NULL;
    }
    st = (struct micros_mstream_state *)calloc(1U, sizeof(*st));
    if (st == NULL) {
        if (err_out != NULL) {
            *err_out = ENOMEM;
        }
        return NULL;
    }
    st->buf = (uint8_t *)calloc(64U, 1U);
    if (st->buf == NULL) {
        free(st);
        if (err_out != NULL) {
            *err_out = ENOMEM;
        }
        return NULL;
    }
    st->cap = 64U;
    st->user_bufp = bufp;
    st->user_sizep = sizep;
    return st;
}

int64_t micros_mstream_write(
    struct micros_mstream_state *st,
    const uint8_t *src,
    size_t len,
    int *err_out
)
{
    size_t end;

    if (st == NULL || src == NULL) {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return -1;
    }
    mstream_restore_saved(st);
    if (len == 0) {
        return 0;
    }
    if ((uint64_t)len > (uint64_t)INT64_MAX) {
        len = (size_t)INT64_MAX;
    }
    if (st->pos > SIZE_MAX - len - 1U) {
        if (err_out != NULL) {
            *err_out = ENOMEM;
        }
        return -1;
    }
    end = st->pos + len;
    if (end + 1U > st->cap) {
        size_t ncap = st->cap == 0 ? 64U : st->cap;
        uint8_t *grown;

        while (ncap < end + 1U) {
            if (ncap > SIZE_MAX / 2U) {
                ncap = end + 1U;
                break;
            }
            ncap *= 2U;
        }
        grown = (uint8_t *)realloc(st->buf, ncap);
        if (grown == NULL) {
            if (err_out != NULL) {
                *err_out = ENOMEM;
            }
            return -1;
        }
        st->buf = grown;
        st->cap = ncap;
    }
    if (st->pos > st->len) {
        memset(st->buf + st->len, 0, st->pos - st->len);
    }
    memcpy(st->buf + st->pos, src, len);
    st->pos = end;
    if (st->pos > st->len) {
        st->len = st->pos;
    }
    st->buf[st->len] = '\0';
    return (int64_t)len;
}

int64_t micros_mstream_seek(
    struct micros_mstream_state *st,
    int64_t offset,
    int whence,
    int *err_out
)
{
    size_t base;
    size_t target;

    if (st == NULL) {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return -1;
    }
    if (whence == MICROS_MEM_SEEK_SET) {
        base = 0;
    } else if (whence == MICROS_MEM_SEEK_CUR) {
        base = st->pos;
    } else if (whence == MICROS_MEM_SEEK_END) {
        base = st->len;
    } else {
        if (err_out != NULL) {
            *err_out = EINVAL;
        }
        return -1;
    }
    if (offset < 0) {
        uint64_t mag = (uint64_t)(-(offset + 1)) + UINT64_C(1);

        if (mag > (uint64_t)base) {
            if (err_out != NULL) {
                *err_out = EINVAL;
            }
            return -1;
        }
        target = base - (size_t)mag;
    } else {
        if ((uint64_t)offset > (uint64_t)INT64_MAX - (uint64_t)base) {
            if (err_out != NULL) {
                *err_out = EOVERFLOW;
            }
            return -1;
        }
        target = base + (size_t)offset;
    }
    if (target != st->pos) {
        mstream_restore_saved(st);
        st->pos = target;
    }
    return (int64_t)target;
}

int micros_mstream_flush(struct micros_mstream_state *st)
{
    size_t eff;

    if (st == NULL) {
        return 0;
    }
    mstream_restore_saved(st);
    eff = st->pos < st->len ? st->pos : st->len;
    if (eff < st->len) {
        st->saved_pos = eff;
        st->saved_byte = st->buf[eff];
        st->has_saved = true;
        st->buf[eff] = '\0';
    } else {
        st->buf[st->len] = '\0';
    }
    *st->user_bufp = (char *)st->buf;
    *st->user_sizep = eff;
    return 0;
}

int micros_mstream_close(struct micros_mstream_state *st)
{
    if (st == NULL) {
        return 0;
    }
    (void)micros_mstream_flush(st);
    free(st);
    return 0;
}

void micros_mstream_destroy(struct micros_mstream_state *st)
{
    if (st == NULL) {
        return;
    }
    free(st->buf);
    free(st);
}

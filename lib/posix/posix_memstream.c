#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_memstream_core.h"

#include <errno.h>
#include <stdio.h>

static int pm_whence_to_core(int whence)
{
    if (whence == SEEK_SET) return MICROS_MEM_SEEK_SET;
    if (whence == SEEK_CUR) return MICROS_MEM_SEEK_CUR;
    if (whence == SEEK_END) return MICROS_MEM_SEEK_END;
    return -1;
}

static ssize_t pm_fmem_read(void *ctx, uint8_t *dst, size_t len)
{
    return (ssize_t)micros_fmem_read((struct micros_fmem_state *)ctx, dst, len);
}

static ssize_t pm_fmem_write(void *ctx, const uint8_t *src, size_t len)
{
    int err = 0;
    int64_t rc = micros_fmem_write((struct micros_fmem_state *)ctx, src, len, &err);

    if (rc < 0) {
        errno = err != 0 ? err : EIO;
        return -1;
    }
    return (ssize_t)rc;
}

static off_t pm_fmem_seek(void *ctx, off_t offset, int whence)
{
    int err = 0;
    int64_t rc = micros_fmem_seek(
        (struct micros_fmem_state *)ctx, (int64_t)offset, pm_whence_to_core(whence), &err
    );

    if (rc < 0) {
        errno = err != 0 ? err : EINVAL;
        return (off_t)-1;
    }
    return (off_t)rc;
}

static int pm_fmem_flush(void *ctx)
{
    return micros_fmem_flush((struct micros_fmem_state *)ctx);
}

static int pm_fmem_close(void *ctx)
{
    return micros_fmem_close((struct micros_fmem_state *)ctx);
}

static const struct micros_stdio_backend pm_fmem_backend = {
    .read = pm_fmem_read,
    .write = pm_fmem_write,
    .seek = pm_fmem_seek,
    .flush = pm_fmem_flush,
    .close = pm_fmem_close,
};

FILE *fmemopen(void *restrict buf, size_t size, const char *restrict mode)
{
    int err = 0;
    struct micros_fmem_state *st = micros_fmem_create(buf, size, mode, &err);
    uint32_t open_flags = 0;
    FILE *fp;

    if (st == NULL) {
        errno = err != 0 ? err : EINVAL;
        return NULL;
    }
    if (st->readable) {
        open_flags |= MICROS_STDIO_OPEN_READ;
    }
    if (st->writable) {
        open_flags |= MICROS_STDIO_OPEN_WRITE;
    }
    if (st->append) {
        open_flags |= MICROS_STDIO_OPEN_APPEND;
    }
    fp = micros_posix_stdio_open_backend(open_flags, 0, &pm_fmem_backend, st);
    if (fp == NULL) {
        int saved = errno;

        (void)micros_fmem_close(st);
        errno = saved;
    }
    return fp;
}

static ssize_t pm_mstream_read(void *ctx, uint8_t *dst, size_t len)
{
    (void)ctx;
    (void)dst;
    (void)len;
    errno = EBADF;
    return -1;
}

static ssize_t pm_mstream_write(void *ctx, const uint8_t *src, size_t len)
{
    int err = 0;
    int64_t rc = micros_mstream_write((struct micros_mstream_state *)ctx, src, len, &err);

    if (rc < 0) {
        errno = err != 0 ? err : ENOMEM;
        return -1;
    }
    return (ssize_t)rc;
}

static off_t pm_mstream_seek(void *ctx, off_t offset, int whence)
{
    int err = 0;
    int64_t rc = micros_mstream_seek(
        (struct micros_mstream_state *)ctx, (int64_t)offset, pm_whence_to_core(whence), &err
    );

    if (rc < 0) {
        errno = err != 0 ? err : EINVAL;
        return (off_t)-1;
    }
    return (off_t)rc;
}

static int pm_mstream_flush(void *ctx)
{
    return micros_mstream_flush((struct micros_mstream_state *)ctx);
}

static int pm_mstream_close(void *ctx)
{
    return micros_mstream_close((struct micros_mstream_state *)ctx);
}

static const struct micros_stdio_backend pm_mstream_backend = {
    .read = pm_mstream_read,
    .write = pm_mstream_write,
    .seek = pm_mstream_seek,
    .flush = pm_mstream_flush,
    .close = pm_mstream_close,
};

FILE *open_memstream(char **bufp, size_t *sizep)
{
    int err = 0;
    struct micros_mstream_state *st = micros_mstream_create(bufp, sizep, &err);
    FILE *fp;

    if (st == NULL) {
        errno = err != 0 ? err : EINVAL;
        return NULL;
    }
    /* POSIX.1-2024: open_memstream() streams are byte-oriented. */
    fp = micros_posix_stdio_open_backend(MICROS_STDIO_OPEN_WRITE, -1, &pm_mstream_backend, st);
    if (fp == NULL) {
        int saved = errno;

        micros_mstream_destroy(st);
        errno = saved;
        return NULL;
    }
    (void)micros_mstream_flush(st);
    return fp;
}

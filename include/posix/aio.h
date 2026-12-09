#ifndef _MICROS_POSIX_AIO_H
#define _MICROS_POSIX_AIO_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define AIO_ALLDONE 0
#define AIO_CANCELED 1
#define AIO_NOTCANCELED 2

#define LIO_NOP 0
#define LIO_READ 1
#define LIO_WRITE 2

#define LIO_NOWAIT 0
#define LIO_WAIT 1

struct aiocb {
    int aio_fildes;
    off_t aio_offset;
    volatile void *aio_buf;
    size_t aio_nbytes;
    int aio_reqprio;
    struct sigevent aio_sigevent;
    int aio_lio_opcode;
    /* Internal tracking fields managed by libc. */
    int __aio_state;
    int __aio_error;
    ssize_t __aio_return;
    uint32_t __aio_seq;
};

int aio_read(struct aiocb *aiocbp);
int aio_write(struct aiocb *aiocbp);
int aio_fsync(int op, struct aiocb *aiocbp);
int aio_error(const struct aiocb *aiocbp);
ssize_t aio_return(struct aiocb *aiocbp);
int aio_cancel(int fildes, struct aiocb *aiocbp);
int aio_suspend(
    const struct aiocb *const list[],
    int nent,
    const struct timespec *timeout
);
int lio_listio(
    int mode,
    struct aiocb *restrict const list[restrict],
    int nent,
    struct sigevent *restrict sig
);

#endif

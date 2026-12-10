#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "lib/runtime/memory.h"

#define SIO_FLAG_OPEN UINT32_C(0x01)
#define SIO_FLAG_READ UINT32_C(0x02)
#define SIO_FLAG_WRITE UINT32_C(0x04)
#define SIO_FLAG_EOF UINT32_C(0x08)
#define SIO_FLAG_ERR UINT32_C(0x10)
#define SIO_FLAG_OWN_BUF UINT32_C(0x20)
#define SIO_FLAG_STATIC_STREAM UINT32_C(0x40)
#define SIO_FLAG_APPEND UINT32_C(0x80)
#define SIO_FLAG_UNGET_WC UINT32_C(0x100)

_Static_assert(SIO_FLAG_READ == MICROS_STDIO_OPEN_READ, "stdio read flag mismatch");
_Static_assert(SIO_FLAG_WRITE == MICROS_STDIO_OPEN_WRITE, "stdio write flag mismatch");
_Static_assert(SIO_FLAG_APPEND == MICROS_STDIO_OPEN_APPEND, "stdio append flag mismatch");

struct sio_rlock {
    uint64_t owner;
    uint32_t count;
};

struct __micros_file {
    int fd;
    int buf_mode;
    uint32_t flags;
    uint8_t unget_buf[4]; /* LIFO pushback stack */
    uint8_t *buf;
    size_t buf_cap;
    size_t rpos;
    size_t rlen;
    size_t wlen;
    struct sio_rlock lock;
    int8_t orient;
    uint8_t unget_len;
    uint32_t unget_wc;
    const struct micros_stdio_backend *backend;
    void *backend_ctx;
};

static struct __micros_file sio_streams[FOPEN_MAX];
static uint8_t sio_stdin_buf[256];
static uint8_t sio_stdout_buf[256];
static struct sio_rlock sio_table_rlock;

FILE *stdin = &sio_streams[0];
FILE *stdout = &sio_streams[1];
FILE *stderr = &sio_streams[2];

static __attribute__((noinline)) uint64_t sio_self_owner(void)
{
    if (micros_posix_pthread_hooks != NULL && micros_posix_pthread_hooks->thread_key_hook != NULL) {
        return micros_posix_pthread_hooks->thread_key_hook() + UINT64_C(1);
    }
    return UINT64_C(1);
}

static __attribute__((noinline)) void sio_rlock_acquire(struct sio_rlock *lk)
{
    uint64_t self = sio_self_owner();

    if (__atomic_load_n(&lk->owner, __ATOMIC_RELAXED) == self) {
        if (lk->count < UINT32_MAX) {
            ++lk->count;
        }
        return;
    }
    for (uint32_t spins = 0;;) {
        uint64_t expected = 0U;

        if (__atomic_compare_exchange_n(
                &lk->owner, &expected, self, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
            )) {
            lk->count = 1U;
            return;
        }
        if (++spins >= 64U) {
            spins = 0U;
            (void)micros_runtime_thread_yield();
        }
    }
}

static __attribute__((noinline)) void sio_rlock_release(struct sio_rlock *lk)
{
    if (__atomic_load_n(&lk->owner, __ATOMIC_RELAXED) == sio_self_owner() && lk->count > 0) {
        --lk->count;
        if (lk->count == 0) {
            __atomic_store_n(&lk->owner, 0U, __ATOMIC_RELEASE);
        }
    }
}

static void sio_atfork_child(void)
{
    uint64_t self = sio_self_owner();

    if (sio_table_rlock.owner != self) {
        sio_table_rlock.owner = 0;
        sio_table_rlock.count = 0;
    }
    for (size_t i = 0; i < FOPEN_MAX; ++i) {
        if (sio_streams[i].lock.owner != 0 && sio_streams[i].lock.owner != self) {
            sio_streams[i].lock.owner = 0;
            sio_streams[i].lock.count = 0;
        }
    }
}

void flockfile(FILE *file)
{
    if (file != NULL) {
        sio_rlock_acquire(&file->lock);
    }
}

int ftrylockfile(FILE *file)
{
    uint64_t self;
    uint64_t expected = 0U;

    if (file == NULL) {
        return -1;
    }
    self = sio_self_owner();
    if (__atomic_load_n(&file->lock.owner, __ATOMIC_RELAXED) == self) {
        if (file->lock.count == UINT32_MAX) {
            return EAGAIN;
        }
        ++file->lock.count;
        return 0;
    }
    if (__atomic_compare_exchange_n(
            &file->lock.owner, &expected, self, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
        )) {
        file->lock.count = 1U;
        return 0;
    }
    return EBUSY;
}

void funlockfile(FILE *file)
{
    if (file != NULL) {
        sio_rlock_release(&file->lock);
    }
}

static void sio_cleanup_unlock(void *arg)
{
    funlockfile((FILE *)arg);
}

static void sio_cleanup_free(void *arg)
{
    free(arg);
}

static __attribute__((noinline)) void sio_lock_guard_enter(
    FILE *stream,
    struct __micros_pthread_cleanup_node *node
)
{
    flockfile(stream);
    node->__routine = NULL;
    if (micros_posix_pthread_hooks != NULL && micros_posix_pthread_hooks->cleanup_push != NULL) {
        micros_posix_pthread_hooks->cleanup_push(node, sio_cleanup_unlock, stream);
    }
}

static __attribute__((noinline)) void sio_lock_guard_leave(
    FILE *stream,
    struct __micros_pthread_cleanup_node *node,
    bool unlock
)
{
    if (
        node->__routine != NULL
        && micros_posix_pthread_hooks != NULL
        && micros_posix_pthread_hooks->cleanup_pop != NULL
    ) {
        micros_posix_pthread_hooks->cleanup_pop(node, unlock ? 1 : 0);
    } else if (unlock) {
        funlockfile(stream);
    }
}

void micros_posix_stdio_lock_enter(
    struct __micros_file *stream,
    struct __micros_pthread_cleanup_node *node
)
{
    sio_lock_guard_enter(stream, node);
}

void micros_posix_stdio_lock_leave(
    struct __micros_file *stream,
    struct __micros_pthread_cleanup_node *node,
    bool unlock
)
{
    sio_lock_guard_leave(stream, node, unlock);
}

bool micros_posix_stdio_wide_state(
    struct __micros_file *stream,
    int8_t **orient_out,
    uint32_t **unget_wc_out,
    uint32_t **flags_out,
    uint32_t *unget_wc_flag_out,
    uint32_t *err_flag_out,
    uint32_t *eof_flag_out,
    uint32_t *write_flag_out
)
{
    if (stream == NULL || (stream->flags & SIO_FLAG_OPEN) == 0) {
        return false;
    }
    if (orient_out != NULL) *orient_out = &stream->orient;
    if (unget_wc_out != NULL) *unget_wc_out = &stream->unget_wc;
    if (flags_out != NULL) *flags_out = &stream->flags;
    if (unget_wc_flag_out != NULL) *unget_wc_flag_out = SIO_FLAG_UNGET_WC;
    if (err_flag_out != NULL) *err_flag_out = SIO_FLAG_ERR;
    if (eof_flag_out != NULL) *eof_flag_out = SIO_FLAG_EOF;
    if (write_flag_out != NULL) *write_flag_out = SIO_FLAG_WRITE;
    return true;
}

int micros_posix_stdio_backend_putwc_unlocked(struct __micros_file *stream, int32_t wc)
{
    if (stream != NULL && stream->backend != NULL && stream->backend->putwc != NULL) {
        if ((stream->flags & SIO_FLAG_WRITE) == 0) {
            stream->flags |= SIO_FLAG_ERR;
            errno = EBADF;
            return -1;
        }
        if (stream->backend->putwc(stream->backend_ctx, wc) != 0) {
            stream->flags |= SIO_FLAG_ERR;
            return -1;
        }
        return 1;
    }
    return 0;
}

bool micros_posix_stdio_is_readable_unlocked(struct __micros_file *stream)
{
    return stream != NULL
        && (stream->flags & SIO_FLAG_OPEN) != 0
        && (stream->flags & SIO_FLAG_READ) != 0;
}

void micros_posix_stdio_set_err_unlocked(struct __micros_file *stream)
{
    if (stream != NULL) {
        stream->flags |= SIO_FLAG_ERR;
    }
}

void micros_posix_stdio_set_byte_orient_unlocked(struct __micros_file *stream)
{
    if (stream != NULL && stream->orient == 0) {
        stream->orient = -1;
    }
}

int micros_posix_stdio_ungetc_unlocked(int c, struct __micros_file *stream)
{
    if (stream == NULL || c == EOF || stream->unget_len >= sizeof(stream->unget_buf)) {
        return EOF;
    }
    if (stream->orient == 0) {
        stream->orient = -1;
    }
    stream->unget_buf[stream->unget_len++] = (uint8_t)(unsigned char)c;
    stream->flags &= ~SIO_FLAG_EOF;
    return (unsigned char)c;
}

struct __micros_file *micros_posix_stdio_open_backend(
    uint32_t open_flags,
    int8_t initial_orient,
    const struct micros_stdio_backend *backend,
    void *backend_ctx
)
{
    FILE *slot = NULL;

    if (backend == NULL) {
        errno = EINVAL;
        return NULL;
    }
    sio_rlock_acquire(&sio_table_rlock);
    for (size_t i = 3; i < FOPEN_MAX; ++i) {
        if ((sio_streams[i].flags & SIO_FLAG_OPEN) == 0 && sio_streams[i].lock.owner == 0) {
            slot = &sio_streams[i];
            *slot = (struct __micros_file){
                .fd = -1,
                .buf_mode = _IONBF,
                .flags = SIO_FLAG_OPEN | (open_flags & (SIO_FLAG_READ | SIO_FLAG_WRITE | SIO_FLAG_APPEND)),
                .orient = initial_orient,
                .backend = backend,
                .backend_ctx = backend_ctx,
            };
            break;
        }
    }
    sio_rlock_release(&sio_table_rlock);
    if (slot == NULL) {
        errno = EMFILE;
        return NULL;
    }
    return slot;
}

void micros_posix_stdio_init(void)
{
    (void)micros_runtime_memset(sio_streams, 0, sizeof(sio_streams));
    sio_table_rlock = (struct sio_rlock){0};
    micros_posix_stdio_atfork_child_hook = sio_atfork_child;
    sio_streams[0] = (struct __micros_file){
        .fd = STDIN_FILENO,
        .buf_mode = _IOLBF,
        .flags = SIO_FLAG_OPEN | SIO_FLAG_READ | SIO_FLAG_STATIC_STREAM,
        .buf = sio_stdin_buf,
        .buf_cap = sizeof(sio_stdin_buf),
    };
    sio_streams[1] = (struct __micros_file){
        .fd = STDOUT_FILENO,
        .buf_mode = _IOLBF,
        .flags = SIO_FLAG_OPEN | SIO_FLAG_WRITE | SIO_FLAG_STATIC_STREAM,
        .buf = sio_stdout_buf,
        .buf_cap = sizeof(sio_stdout_buf),
    };
    sio_streams[2] = (struct __micros_file){
        .fd = STDERR_FILENO,
        .buf_mode = _IONBF,
        .flags = SIO_FLAG_OPEN | SIO_FLAG_WRITE | SIO_FLAG_STATIC_STREAM,
    };
    stdin = &sio_streams[0];
    stdout = &sio_streams[1];
    stderr = &sio_streams[2];
}

static int sio_write_all_fd(int fd, const uint8_t *data, size_t len, size_t *written_out)
{
    size_t off = 0;

    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (written_out != NULL) {
                *written_out = off;
            }
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            if (written_out != NULL) {
                *written_out = off;
            }
            return -1;
        }
        off += (size_t)n;
    }
    if (written_out != NULL) {
        *written_out = off;
    }
    return 0;
}

static ssize_t sio_read_raw(FILE *stream, uint8_t *dst, size_t len)
{
    if (stream->backend != NULL) {
        return stream->backend->read(stream->backend_ctx, dst, len);
    }
    return read(stream->fd, dst, len);
}

static off_t sio_seek_raw(FILE *stream, off_t offset, int whence)
{
    if (stream->backend != NULL) {
        return stream->backend->seek(stream->backend_ctx, offset, whence);
    }
    return lseek(stream->fd, offset, whence);
}

static int sio_write_all_stream(
    FILE *stream,
    const uint8_t *data,
    size_t len,
    size_t *written_out
)
{
    size_t off = 0;

    while (off < len) {
        ssize_t n = stream->backend != NULL
            ? stream->backend->write(stream->backend_ctx, data + off, len - off)
            : write(stream->fd, data + off, len - off);

        if (n < 0) {
            if (stream->backend == NULL && errno == EINTR) {
                continue;
            }
            if (written_out != NULL) {
                *written_out = off;
            }
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            if (written_out != NULL) {
                *written_out = off;
            }
            return -1;
        }
        off += (size_t)n;
    }
    if (written_out != NULL) {
        *written_out = off;
    }
    return 0;
}

static __attribute__((noinline)) int sio_flush_one_unlocked(FILE *stream)
{
    if (stream == NULL || (stream->flags & SIO_FLAG_OPEN) == 0) {
        return 0;
    }
    if (stream->wlen > 0) {
        size_t done = 0;

        if (sio_write_all_stream(stream, stream->buf, stream->wlen, &done) != 0) {
            if (done > 0 && done < stream->wlen) {
                (void)memmove(stream->buf, stream->buf + done, stream->wlen - done);
                stream->wlen -= done;
            } else if (done >= stream->wlen) {
                stream->wlen = 0;
            }
            stream->flags |= SIO_FLAG_ERR;
            return EOF;
        }
        stream->wlen = 0;
    }
    if (stream->backend != NULL && stream->backend->flush != NULL) {
        if (stream->backend->flush(stream->backend_ctx) != 0) {
            stream->flags |= SIO_FLAG_ERR;
            return EOF;
        }
    }
    return 0;
}

void micros_posix_stdio_flush_all(void)
{
    for (size_t i = 0; i < FOPEN_MAX; ++i) {
        if ((sio_streams[i].flags & SIO_FLAG_OPEN) != 0) {
            (void)sio_flush_one_unlocked(&sio_streams[i]);
        }
    }
}

int fflush(FILE *stream)
{
    struct __micros_pthread_cleanup_node guard;

    if (stream == NULL) {
        int rc = 0;

        for (size_t i = 0; i < FOPEN_MAX; ++i) {
            sio_lock_guard_enter(&sio_streams[i], &guard);
            if ((sio_streams[i].flags & SIO_FLAG_OPEN) != 0) {
                if (sio_flush_one_unlocked(&sio_streams[i]) != 0) {
                    rc = EOF;
                }
            }
            sio_lock_guard_leave(&sio_streams[i], &guard, true);
        }
        return rc;
    }
    sio_lock_guard_enter(stream, &guard);
    {
        int rc = sio_flush_one_unlocked(stream);

        sio_lock_guard_leave(stream, &guard, true);
        return rc;
    }
}

static bool sio_parse_mode(const char *mode, int *oflags_out, uint32_t *sio_flags_out)
{
    int acc = 0;
    int extra = 0;
    uint32_t sflags = 0;
    bool plus = false;

    if (mode == NULL || mode[0] == '\0') {
        return false;
    }
    for (size_t i = 1; mode[i] != '\0'; ++i) {
        if (mode[i] == '+') {
            plus = true;
        } else if (mode[i] == 'e') {
            extra |= O_CLOEXEC;
        } else if (mode[i] == 'x') {
            if (mode[0] != 'w') {
                return false;
            }
            extra |= O_EXCL;
        } else if (mode[i] != 'b') {
            return false;
        }
    }
    if (mode[0] == 'r') {
        acc = plus ? O_RDWR : O_RDONLY;
        sflags = plus ? (SIO_FLAG_READ | SIO_FLAG_WRITE) : SIO_FLAG_READ;
    } else if (mode[0] == 'w') {
        acc = plus ? O_RDWR : O_WRONLY;
        extra |= O_CREAT | O_TRUNC;
        sflags = plus ? (SIO_FLAG_READ | SIO_FLAG_WRITE) : SIO_FLAG_WRITE;
    } else if (mode[0] == 'a') {
        acc = plus ? O_RDWR : O_WRONLY;
        extra |= O_CREAT | O_APPEND;
        sflags = (plus ? (SIO_FLAG_READ | SIO_FLAG_WRITE) : SIO_FLAG_WRITE) | SIO_FLAG_APPEND;
    } else {
        return false;
    }
    *oflags_out = acc | extra;
    *sio_flags_out = sflags;
    return true;
}

FILE *fdopen(int fd, const char *mode)
{
    int ignored_oflags = 0;
    uint32_t sflags = 0;
    int fd_fl;
    int fd_acc;
    FILE *slot = NULL;
    uint8_t *buf;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        errno = EBADF;
        return NULL;
    }
    if (!sio_parse_mode(mode, &ignored_oflags, &sflags)) {
        errno = EINVAL;
        return NULL;
    }
    fd_fl = fcntl(fd, F_GETFL);
    if (fd_fl < 0) {
        return NULL;
    }
    fd_acc = fd_fl & O_ACCMODE;
    if (
        ((sflags & SIO_FLAG_READ) != 0 && fd_acc == O_WRONLY)
        || ((sflags & SIO_FLAG_WRITE) != 0 && fd_acc == O_RDONLY)
    ) {
        errno = EINVAL;
        return NULL;
    }
    if ((fd_fl & O_APPEND) != 0) {
        sflags |= SIO_FLAG_APPEND;
    }
    buf = (uint8_t *)malloc(BUFSIZ);
    if (buf == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    sio_rlock_acquire(&sio_table_rlock);
    for (size_t i = 3; i < FOPEN_MAX; ++i) {
        if ((sio_streams[i].flags & SIO_FLAG_OPEN) == 0 && sio_streams[i].lock.owner == 0) {
            slot = &sio_streams[i];
            *slot = (struct __micros_file){
                .fd = fd,
                .buf_mode = _IOFBF,
                .flags = SIO_FLAG_OPEN | SIO_FLAG_OWN_BUF | sflags,
                .buf = buf,
                .buf_cap = BUFSIZ,
            };
            break;
        }
    }
    sio_rlock_release(&sio_table_rlock);
    if (slot == NULL) {
        free(buf);
        errno = EMFILE;
        return NULL;
    }
    return slot;
}

FILE *fopen(const char *restrict pathname, const char *restrict mode)
{
    int oflags = 0;
    uint32_t sflags = 0;
    int fd;
    FILE *stream;

    if (!micros_posix_check_path(pathname)) {
        return NULL;
    }
    if (!sio_parse_mode(mode, &oflags, &sflags)) {
        errno = EINVAL;
        return NULL;
    }
    fd = open(pathname, oflags, 0666);
    if (fd < 0) {
        return NULL;
    }
    stream = fdopen(fd, mode);
    if (stream == NULL) {
        int saved = errno;

        (void)close(fd);
        errno = saved;
    }
    return stream;
}

int fclose(FILE *stream)
{
    struct __micros_pthread_cleanup_node guard;
    int rc = 0;
    int saved_errno = 0;
    int fd;
    uint8_t *owned_buf = NULL;

    if (stream == NULL) {
        errno = EBADF;
        return EOF;
    }
    sio_lock_guard_enter(stream, &guard);
    if ((stream->flags & SIO_FLAG_OPEN) == 0) {
        sio_lock_guard_leave(stream, &guard, true);
        errno = EBADF;
        return EOF;
    }
    if (sio_flush_one_unlocked(stream) != 0) {
        rc = EOF;
        saved_errno = errno;
    }
    fd = stream->fd;
    if ((stream->flags & SIO_FLAG_OWN_BUF) != 0) {
        owned_buf = stream->buf;
    }
    if (stream->backend != NULL) {
        if (stream->backend->close != NULL
            && stream->backend->close(stream->backend_ctx) != 0
            && rc == 0) {
            rc = EOF;
            saved_errno = errno;
        }
    } else if (close(fd) != 0 && rc == 0) {
        rc = EOF;
        saved_errno = errno;
    }
    if (owned_buf != NULL) {
        free(owned_buf);
    }
    if ((stream->flags & SIO_FLAG_STATIC_STREAM) != 0) {
        stream->flags = SIO_FLAG_STATIC_STREAM;
        stream->fd = -1;
        stream->buf = NULL;
        stream->buf_cap = 0;
        stream->rpos = 0;
        stream->rlen = 0;
        stream->wlen = 0;
        stream->unget_len = 0;
        stream->orient = 0;
        stream->unget_wc = 0;
        stream->backend = NULL;
        stream->backend_ctx = NULL;
        sio_lock_guard_leave(stream, &guard, true);
    } else {
        sio_lock_guard_leave(stream, &guard, false);
        sio_rlock_acquire(&sio_table_rlock);
        (void)micros_runtime_memset(stream, 0, sizeof(*stream));
        sio_rlock_release(&sio_table_rlock);
    }
    if (rc != 0) {
        errno = saved_errno;
    }
    return rc;
}

static __attribute__((noinline)) size_t sio_fread_unlocked(
    void *restrict ptr,
    size_t size,
    size_t nmemb,
    FILE *restrict stream
)
{
    uint8_t *dst = (uint8_t *)ptr;
    size_t total;
    size_t got = 0;

    if (stream == NULL || ptr == NULL || size == 0 || nmemb == 0) {
        return 0;
    }
    if (size > SIZE_MAX / nmemb) {
        stream->flags |= SIO_FLAG_ERR;
        return 0;
    }
    if ((stream->flags & SIO_FLAG_READ) == 0) {
        stream->flags |= SIO_FLAG_ERR;
        errno = EBADF;
        return 0;
    }
    if (stream->orient == 0) {
        stream->orient = -1;
    }
    total = size * nmemb;
    if (stream->wlen > 0 && sio_flush_one_unlocked(stream) != 0) {
        return 0;
    }
    while (stream->unget_len > 0 && got < total) {
        dst[got++] = stream->unget_buf[--stream->unget_len];
    }
    while (got < total) {
        if (stream->rpos < stream->rlen) {
            size_t avail = stream->rlen - stream->rpos;
            size_t take = (total - got) < avail ? (total - got) : avail;

            (void)micros_runtime_memcpy(dst + got, stream->buf + stream->rpos, take);
            stream->rpos += take;
            got += take;
            continue;
        }
        stream->rpos = 0;
        stream->rlen = 0;
        if (stream->buf != NULL && stream->buf_mode != _IONBF && (total - got) < stream->buf_cap) {
            ssize_t n = sio_read_raw(stream, stream->buf, stream->buf_cap);

            if (n < 0) {
                if (stream->backend == NULL && errno == EINTR) {
                    continue;
                }
                stream->flags |= SIO_FLAG_ERR;
                break;
            }
            if (n == 0) {
                stream->flags |= SIO_FLAG_EOF;
                break;
            }
            stream->rlen = (size_t)n;
        } else {
            ssize_t n = sio_read_raw(stream, dst + got, total - got);

            if (n < 0) {
                if (stream->backend == NULL && errno == EINTR) {
                    continue;
                }
                stream->flags |= SIO_FLAG_ERR;
                break;
            }
            if (n == 0) {
                stream->flags |= SIO_FLAG_EOF;
                break;
            }
            got += (size_t)n;
        }
    }
    return got / size;
}

size_t fread(void *restrict ptr, size_t size, size_t nmemb, FILE *restrict stream)
{
    struct __micros_pthread_cleanup_node guard;
    size_t rc;

    if (stream == NULL) {
        return 0;
    }
    sio_lock_guard_enter(stream, &guard);
    rc = sio_fread_unlocked(ptr, size, nmemb, stream);
    sio_lock_guard_leave(stream, &guard, true);
    return rc;
}

static __attribute__((noinline)) size_t sio_fwrite_unlocked(
    const void *restrict ptr,
    size_t size,
    size_t nmemb,
    FILE *restrict stream
)
{
    const uint8_t *src = (const uint8_t *)ptr;
    size_t total;
    size_t written = 0;

    if (stream == NULL || ptr == NULL || size == 0 || nmemb == 0) {
        return 0;
    }
    if (size > SIZE_MAX / nmemb) {
        stream->flags |= SIO_FLAG_ERR;
        return 0;
    }
    if ((stream->flags & SIO_FLAG_WRITE) == 0) {
        stream->flags |= SIO_FLAG_ERR;
        errno = EBADF;
        return 0;
    }
    if (stream->orient == 0) {
        stream->orient = -1;
    }
    total = size * nmemb;
    stream->rpos = 0;
    stream->rlen = 0;
    stream->unget_len = 0;
    stream->flags &= ~SIO_FLAG_UNGET_WC;

    if (stream->buf == NULL || stream->buf_mode == _IONBF) {
        size_t done = 0;

        if (sio_write_all_stream(stream, src, total, &done) != 0) {
            stream->flags |= SIO_FLAG_ERR;
            return done / size;
        }
        return nmemb;
    }
    while (written < total) {
        size_t space = stream->buf_cap - stream->wlen;
        size_t chunk = (total - written) < space ? (total - written) : space;
        bool has_nl = false;

        if (stream->buf_mode == _IOLBF) {
            for (size_t i = 0; i < chunk; ++i) {
                if (src[written + i] == '\n') {
                    has_nl = true;
                    break;
                }
            }
        }
        (void)micros_runtime_memcpy(stream->buf + stream->wlen, src + written, chunk);
        stream->wlen += chunk;
        written += chunk;
        if (stream->wlen == stream->buf_cap || has_nl) {
            if (sio_flush_one_unlocked(stream) != 0) {
                size_t committed = written > stream->wlen ? written - stream->wlen : 0;

                return committed / size;
            }
        }
    }
    return nmemb;
}

size_t fwrite(const void *restrict ptr, size_t size, size_t nmemb, FILE *restrict stream)
{
    struct __micros_pthread_cleanup_node guard;
    size_t rc;

    if (stream == NULL) {
        return 0;
    }
    sio_lock_guard_enter(stream, &guard);
    rc = sio_fwrite_unlocked(ptr, size, nmemb, stream);
    sio_lock_guard_leave(stream, &guard, true);
    return rc;
}

static int sio_fgetc_unlocked(FILE *stream)
{
    uint8_t ch = 0;

    return sio_fread_unlocked(&ch, 1, 1, stream) == 1 ? (int)ch : EOF;
}

int getc_unlocked(FILE *stream) { return sio_fgetc_unlocked(stream); }
int getchar_unlocked(void) { return sio_fgetc_unlocked(stdin); }

int fgetc(FILE *stream)
{
    struct __micros_pthread_cleanup_node guard;
    int rc;

    if (stream == NULL) {
        return EOF;
    }
    sio_lock_guard_enter(stream, &guard);
    rc = sio_fgetc_unlocked(stream);
    sio_lock_guard_leave(stream, &guard, true);
    return rc;
}

int getc(FILE *stream) { return fgetc(stream); }
int getchar(void) { return fgetc(stdin); }

int ungetc(int c, FILE *stream)
{
    int rc;

    if (stream == NULL || c == EOF) {
        return EOF;
    }
    flockfile(stream);
    rc = micros_posix_stdio_ungetc_unlocked(c, stream);
    funlockfile(stream);
    return rc;
}

char *fgets(char *restrict s, int size, FILE *restrict stream)
{
    struct __micros_pthread_cleanup_node guard;
    int pos = 0;

    if (s == NULL || size <= 0 || stream == NULL) {
        return NULL;
    }
    sio_lock_guard_enter(stream, &guard);
    while (pos + 1 < size) {
        int ch = sio_fgetc_unlocked(stream);

        if (ch == EOF) {
            if (pos == 0 || (stream->flags & SIO_FLAG_ERR) != 0) {
                sio_lock_guard_leave(stream, &guard, true);
                return NULL;
            }
            break;
        }
        s[pos++] = (char)ch;
        if (ch == '\n') {
            break;
        }
    }
    s[pos] = '\0';
    sio_lock_guard_leave(stream, &guard, true);
    return s;
}

static int sio_fputc_unlocked(int c, FILE *stream)
{
    uint8_t ch = (uint8_t)c;

    return sio_fwrite_unlocked(&ch, 1, 1, stream) == 1 ? (int)ch : EOF;
}

int putc_unlocked(int c, FILE *stream) { return sio_fputc_unlocked(c, stream); }
int putchar_unlocked(int c) { return sio_fputc_unlocked(c, stdout); }

int fputc(int c, FILE *stream)
{
    struct __micros_pthread_cleanup_node guard;
    int rc;

    if (stream == NULL) {
        return EOF;
    }
    sio_lock_guard_enter(stream, &guard);
    rc = sio_fputc_unlocked(c, stream);
    sio_lock_guard_leave(stream, &guard, true);
    return rc;
}

int putc(int c, FILE *stream) { return fputc(c, stream); }
int putchar(int c) { return fputc(c, stdout); }

static int sio_fputs_unlocked(const char *restrict s, FILE *restrict stream)
{
    size_t len;

    if (s == NULL || stream == NULL) {
        return EOF;
    }
    len = strlen(s);
    if (len == 0) {
        return 0;
    }
    return sio_fwrite_unlocked(s, 1, len, stream) == len ? 0 : EOF;
}

int fputs(const char *restrict s, FILE *restrict stream)
{
    struct __micros_pthread_cleanup_node guard;
    int rc;

    if (s == NULL || stream == NULL) {
        return EOF;
    }
    sio_lock_guard_enter(stream, &guard);
    rc = sio_fputs_unlocked(s, stream);
    sio_lock_guard_leave(stream, &guard, true);
    return rc;
}

int puts(const char *s)
{
    struct __micros_pthread_cleanup_node guard;
    int rc;

    if (s == NULL) {
        return EOF;
    }
    sio_lock_guard_enter(stdout, &guard);
    rc = (sio_fputs_unlocked(s, stdout) == EOF || sio_fputc_unlocked('\n', stdout) == EOF)
        ? EOF : 0;
    sio_lock_guard_leave(stdout, &guard, true);
    return rc;
}

static __attribute__((noinline)) int sio_fseeko_unlocked(FILE *stream, off_t offset, int whence)
{
    if (stream == NULL || (stream->flags & SIO_FLAG_OPEN) == 0) {
        return micros_posix_set_errno(EBADF);
    }
    if (sio_flush_one_unlocked(stream) != 0) {
        return -1;
    }
    if (whence == SEEK_CUR) {
        size_t buffered = stream->rlen - stream->rpos + (size_t)stream->unget_len;

        if (buffered > 0) {
            off_t cur = sio_seek_raw(stream, 0, SEEK_CUR);
            off_t logical;

            if (cur == (off_t)-1) {
                return -1;
            }
            logical = cur > (off_t)buffered ? cur - (off_t)buffered : 0;
            if (offset > 0 && logical > INT64_MAX - offset) {
                return micros_posix_set_errno(EOVERFLOW);
            }
            if (offset < 0 && (offset == INT64_MIN || logical < -offset)) {
                return micros_posix_set_errno(EINVAL);
            }
            if (sio_seek_raw(stream, logical + offset, SEEK_SET) == (off_t)-1) {
                return -1;
            }
        } else if (sio_seek_raw(stream, offset, SEEK_CUR) == (off_t)-1) {
            return -1;
        }
    } else if (sio_seek_raw(stream, offset, whence) == (off_t)-1) {
        return -1;
    }
    stream->rpos = 0;
    stream->rlen = 0;
    stream->unget_len = 0;
    stream->flags &= ~(SIO_FLAG_EOF | SIO_FLAG_UNGET_WC);
    return 0;
}

int fseeko(FILE *stream, off_t offset, int whence)
{
    struct __micros_pthread_cleanup_node guard;
    int rc;

    if (stream == NULL) {
        return micros_posix_set_errno(EBADF);
    }
    sio_lock_guard_enter(stream, &guard);
    rc = sio_fseeko_unlocked(stream, offset, whence);
    sio_lock_guard_leave(stream, &guard, true);
    return rc;
}

int fseek(FILE *stream, long offset, int whence)
{
    return fseeko(stream, (off_t)offset, whence);
}

off_t ftello(FILE *stream)
{
    struct __micros_pthread_cleanup_node guard;
    off_t pos;

    if (stream == NULL) {
        return (off_t)micros_posix_set_errno(EBADF);
    }
    sio_lock_guard_enter(stream, &guard);
    if ((stream->flags & SIO_FLAG_OPEN) == 0) {
        sio_lock_guard_leave(stream, &guard, true);
        return (off_t)micros_posix_set_errno(EBADF);
    }
    if ((stream->flags & SIO_FLAG_APPEND) != 0 && stream->wlen > 0) {
        if (sio_flush_one_unlocked(stream) != 0) {
            sio_lock_guard_leave(stream, &guard, true);
            return (off_t)-1;
        }
    }
    pos = sio_seek_raw(stream, 0, SEEK_CUR);
    if (pos == (off_t)-1) {
        sio_lock_guard_leave(stream, &guard, true);
        return (off_t)-1;
    }
    if (stream->wlen > 0) {
        pos += (off_t)stream->wlen;
    } else {
        size_t buffered = stream->rlen - stream->rpos + (size_t)stream->unget_len;

        pos = pos > (off_t)buffered ? pos - (off_t)buffered : 0;
    }
    sio_lock_guard_leave(stream, &guard, true);
    return pos;
}

long ftell(FILE *stream)
{
    return (long)ftello(stream);
}

void rewind(FILE *stream)
{
    struct __micros_pthread_cleanup_node guard;

    if (stream == NULL) {
        return;
    }
    sio_lock_guard_enter(stream, &guard);
    (void)sio_fseeko_unlocked(stream, 0, SEEK_SET);
    stream->flags &= ~(SIO_FLAG_EOF | SIO_FLAG_ERR);
    sio_lock_guard_leave(stream, &guard, true);
}

int feof(FILE *stream)
{
    int rc;

    if (stream == NULL) {
        return 0;
    }
    flockfile(stream);
    rc = (stream->flags & SIO_FLAG_EOF) != 0;
    funlockfile(stream);
    return rc;
}

int ferror(FILE *stream)
{
    int rc;

    if (stream == NULL) {
        return 0;
    }
    flockfile(stream);
    rc = (stream->flags & SIO_FLAG_ERR) != 0;
    funlockfile(stream);
    return rc;
}

void clearerr(FILE *stream)
{
    if (stream == NULL) {
        return;
    }
    flockfile(stream);
    stream->flags &= ~(SIO_FLAG_EOF | SIO_FLAG_ERR);
    funlockfile(stream);
}

int fileno(FILE *stream)
{
    int fd;

    if (stream == NULL) {
        return micros_posix_set_errno(EBADF);
    }
    flockfile(stream);
    if ((stream->flags & SIO_FLAG_OPEN) == 0 || stream->fd < 0) {
        funlockfile(stream);
        return micros_posix_set_errno(EBADF);
    }
    fd = stream->fd;
    funlockfile(stream);
    return fd;
}

int setvbuf(FILE *restrict stream, char *restrict buf, int mode, size_t size)
{
    struct __micros_pthread_cleanup_node guard;

    if (stream == NULL || (mode != _IOFBF && mode != _IOLBF && mode != _IONBF)) {
        return -1;
    }
    sio_lock_guard_enter(stream, &guard);
    if ((stream->flags & SIO_FLAG_OPEN) == 0) {
        sio_lock_guard_leave(stream, &guard, true);
        return -1;
    }
    (void)sio_flush_one_unlocked(stream);
    stream->rpos = 0;
    stream->rlen = 0;
    stream->buf_mode = mode;
    if (mode == _IONBF) {
        sio_lock_guard_leave(stream, &guard, true);
        return 0;
    }
    if (buf != NULL && size > 0) {
        if ((stream->flags & SIO_FLAG_OWN_BUF) != 0 && stream->buf != NULL) {
            free(stream->buf);
            stream->flags &= ~SIO_FLAG_OWN_BUF;
        }
        stream->buf = (uint8_t *)buf;
        stream->buf_cap = size;
    } else if (stream->buf == NULL) {
        size_t alloc_size = size > 0 ? size : BUFSIZ;
        uint8_t *nbuf = (uint8_t *)malloc(alloc_size);

        if (nbuf == NULL) {
            sio_lock_guard_leave(stream, &guard, true);
            errno = ENOMEM;
            return -1;
        }
        stream->buf = nbuf;
        stream->buf_cap = alloc_size;
        stream->flags |= SIO_FLAG_OWN_BUF;
    }
    sio_lock_guard_leave(stream, &guard, true);
    return 0;
}

void setbuf(FILE *restrict stream, char *restrict buf)
{
    (void)setvbuf(stream, buf, buf != NULL ? _IOFBF : _IONBF, BUFSIZ);
}

static bool sio_fmt_has_pct_n(const char *fmt)
{
    if (fmt == NULL) {
        return false;
    }
    for (const char *p = fmt; *p != '\0'; ++p) {
        if (*p == '%') {
            ++p;
            if (*p == '\0') {
                break;
            }
            if (*p == '%') {
                continue;
            }
            while (*p != '\0' && (*p == '-' || *p == '+' || *p == ' ' || *p == '0' || *p == '#'
                                  || (*p >= '0' && *p <= '9') || *p == '.' || *p == '*'
                                  || *p == 'h' || *p == 'l' || *p == 'z' || *p == 't'
                                  || *p == 'j' || *p == 'L')) {
                ++p;
            }
            if (*p == 'n') {
                return true;
            }
            if (*p == '\0') {
                break;
            }
        }
    }
    return false;
}

int vfprintf(FILE *restrict stream, const char *restrict fmt, va_list ap)
{
    struct __micros_pthread_cleanup_node guard;
    char small[256];
    va_list ap_copy;
    int needed;

    if (stream == NULL) {
        return micros_posix_set_errno(EBADF);
    }
    sio_lock_guard_enter(stream, &guard);
    if (
        (stream->flags & SIO_FLAG_OPEN) == 0
        || (stream->flags & SIO_FLAG_WRITE) == 0
    ) {
        stream->flags |= SIO_FLAG_ERR;
        sio_lock_guard_leave(stream, &guard, true);
        return micros_posix_set_errno(EBADF);
    }
    va_copy(ap_copy, ap);
    needed = micros_posix_vsnprintf_ex(small, sizeof(small), fmt, ap, false);
    if (needed < 0) {
        va_end(ap_copy);
        sio_lock_guard_leave(stream, &guard, true);
        errno = fmt == NULL ? EINVAL : EOVERFLOW;
        return -1;
    }
    if ((size_t)needed < sizeof(small)) {
        if (sio_fmt_has_pct_n(fmt)) {
            (void)micros_posix_vsnprintf_ex(small, sizeof(small), fmt, ap_copy, true);
        }
        va_end(ap_copy);
        if (needed > 0 && sio_fwrite_unlocked(small, 1, (size_t)needed, stream) != (size_t)needed) {
            sio_lock_guard_leave(stream, &guard, true);
            return -1;
        }
        sio_lock_guard_leave(stream, &guard, true);
        return needed;
    }
    {
        struct __micros_pthread_cleanup_node heap_guard;
        char *heap = (char *)malloc((size_t)needed + 1U);
        int rc;

        if (heap == NULL) {
            va_end(ap_copy);
            sio_lock_guard_leave(stream, &guard, true);
            errno = ENOMEM;
            return -1;
        }
        heap_guard.__routine = NULL;
        if (
            micros_posix_pthread_hooks != NULL
            && micros_posix_pthread_hooks->cleanup_push != NULL
        ) {
            micros_posix_pthread_hooks->cleanup_push(&heap_guard, sio_cleanup_free, heap);
        }
        (void)micros_posix_vsnprintf_ex(heap, (size_t)needed + 1U, fmt, ap_copy, true);
        va_end(ap_copy);
        rc = sio_fwrite_unlocked(heap, 1, (size_t)needed, stream) == (size_t)needed ? needed : -1;
        if (
            heap_guard.__routine != NULL
            && micros_posix_pthread_hooks != NULL
            && micros_posix_pthread_hooks->cleanup_pop != NULL
        ) {
            micros_posix_pthread_hooks->cleanup_pop(&heap_guard, 1);
        } else {
            free(heap);
        }
        sio_lock_guard_leave(stream, &guard, true);
        return rc;
    }
}

int fprintf(FILE *restrict stream, const char *restrict fmt, ...)
{
    va_list ap;
    int ret;

    va_start(ap, fmt);
    ret = vfprintf(stream, fmt, ap);
    va_end(ap);
    return ret;
}

int vprintf(const char *restrict fmt, va_list ap)
{
    return vfprintf(stdout, fmt, ap);
}

int printf(const char *restrict fmt, ...)
{
    va_list ap;
    int ret;

    va_start(ap, fmt);
    ret = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return ret;
}

int vdprintf(int fd, const char *restrict fmt, va_list ap)
{
    char small[256];
    va_list ap_copy;
    int needed;

    if (fd < 0 || fd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    va_copy(ap_copy, ap);
    needed = micros_posix_vsnprintf_ex(small, sizeof(small), fmt, ap, false);
    if (needed < 0) {
        va_end(ap_copy);
        errno = fmt == NULL ? EINVAL : EOVERFLOW;
        return -1;
    }
    if ((size_t)needed < sizeof(small)) {
        if (sio_fmt_has_pct_n(fmt)) {
            (void)micros_posix_vsnprintf_ex(small, sizeof(small), fmt, ap_copy, true);
        }
        va_end(ap_copy);
        if (needed == 0) {
            int fl = fcntl(fd, F_GETFL);

            if (fl < 0 || (fl & O_ACCMODE) == O_RDONLY) {
                return micros_posix_set_errno(EBADF);
            }
            return 0;
        }
        if (sio_write_all_fd(fd, (const uint8_t *)small, (size_t)needed, NULL) != 0) {
            return -1;
        }
        return needed;
    }
    {
        char *heap = (char *)malloc((size_t)needed + 1U);
        int rc;

        if (heap == NULL) {
            va_end(ap_copy);
            errno = ENOMEM;
            return -1;
        }
        (void)micros_posix_vsnprintf_ex(heap, (size_t)needed + 1U, fmt, ap_copy, true);
        va_end(ap_copy);
        rc = sio_write_all_fd(fd, (const uint8_t *)heap, (size_t)needed, NULL) == 0 ? needed : -1;
        free(heap);
        return rc;
    }
}

int dprintf(int fd, const char *restrict fmt, ...)
{
    va_list ap;
    int ret;

    va_start(ap, fmt);
    ret = vdprintf(fd, fmt, ap);
    va_end(ap);
    return ret;
}

void perror(const char *s)
{
    struct __micros_pthread_cleanup_node guard;
    int saved = errno;
    const char *msg = strerror(saved);

    sio_lock_guard_enter(stderr, &guard);
    if (s != NULL && s[0] != '\0') {
        (void)sio_fputs_unlocked(s, stderr);
        (void)sio_fputs_unlocked(": ", stderr);
    }
    (void)sio_fputs_unlocked(msg != NULL ? msg : "unknown error", stderr);
    (void)sio_fputc_unlocked('\n', stderr);
    sio_lock_guard_leave(stderr, &guard, true);
}

int remove(const char *pathname)
{
    if (unlink(pathname) == 0) {
        return 0;
    }
    if (errno == EISDIR || errno == EPERM) {
        return rmdir(pathname);
    }
    return -1;
}

FILE *freopen(const char *restrict pathname, const char *restrict mode, FILE *restrict stream)
{
    struct __micros_pthread_cleanup_node guard;
    int oflags = 0;
    uint32_t sflags = 0;
    bool was_static;
    int saved_errno = 0;

    if (stream == NULL) {
        errno = EBADF;
        return NULL;
    }
    sio_lock_guard_enter(stream, &guard);
    if ((stream->flags & SIO_FLAG_OPEN) == 0) {
        sio_lock_guard_leave(stream, &guard, true);
        errno = EBADF;
        return NULL;
    }
    was_static = (stream->flags & SIO_FLAG_STATIC_STREAM) != 0;
    (void)sio_flush_one_unlocked(stream);

    if (pathname == NULL) {
        int fd_fl;
        int fd_acc;
        int new_fl;
        uint32_t keep_flags;

        if (stream->backend != NULL || stream->fd < 0) {
            saved_errno = EBADF;
            goto close_and_fail;
        }
        if (!sio_parse_mode(mode, &oflags, &sflags)) {
            saved_errno = EINVAL;
            goto close_and_fail;
        }
        fd_fl = fcntl(stream->fd, F_GETFL);
        if (fd_fl < 0) {
            saved_errno = errno;
            goto close_and_fail;
        }
        fd_acc = fd_fl & O_ACCMODE;
        if (
            ((sflags & SIO_FLAG_READ) != 0 && fd_acc == O_WRONLY)
            || ((sflags & SIO_FLAG_WRITE) != 0 && fd_acc == O_RDONLY)
        ) {
            saved_errno = EBADF;
            goto close_and_fail;
        }
        new_fl = (sflags & SIO_FLAG_APPEND) != 0 ? (fd_fl | O_APPEND) : (fd_fl & ~O_APPEND);
        (void)fcntl(stream->fd, F_SETFL, new_fl);
        if ((oflags & O_CLOEXEC) != 0) {
            int fd_flags = fcntl(stream->fd, F_GETFD);

            if (fd_flags >= 0) {
                (void)fcntl(stream->fd, F_SETFD, fd_flags | FD_CLOEXEC);
            }
        }
        {
            size_t unread = stream->rlen - stream->rpos + (size_t)stream->unget_len;

            if (unread > 0) {
                int old_err = errno;
                off_t cur = lseek(stream->fd, 0, SEEK_CUR);

                if (cur != (off_t)-1) {
                    off_t target = cur > (off_t)unread ? cur - (off_t)unread : 0;

                    (void)lseek(stream->fd, target, SEEK_SET);
                }
                errno = old_err;
            }
        }
        keep_flags = stream->flags & (SIO_FLAG_OPEN | SIO_FLAG_OWN_BUF | SIO_FLAG_STATIC_STREAM);
        stream->flags = keep_flags | sflags;
        stream->rpos = 0;
        stream->rlen = 0;
        stream->wlen = 0;
        stream->unget_len = 0;
        stream->orient = 0;
        stream->unget_wc = 0;
        sio_lock_guard_leave(stream, &guard, true);
        return stream;
    }

    if (stream->backend != NULL) {
        if (stream->backend->close != NULL) {
            (void)stream->backend->close(stream->backend_ctx);
        }
        stream->backend = NULL;
        stream->backend_ctx = NULL;
    } else if (stream->fd >= 0) {
        (void)close(stream->fd);
        stream->fd = -1;
    }
    if ((stream->flags & SIO_FLAG_OWN_BUF) != 0 && stream->buf != NULL) {
        free(stream->buf);
        stream->buf = NULL;
        stream->buf_cap = 0;
        stream->flags &= ~SIO_FLAG_OWN_BUF;
    }

    if (!sio_parse_mode(mode, &oflags, &sflags)) {
        saved_errno = EINVAL;
        goto fail_already_closed;
    }
    if (!micros_posix_check_path(pathname)) {
        saved_errno = errno;
        goto fail_already_closed;
    }
    {
        int new_fd = open(pathname, oflags, 0666);
        uint8_t *buf = NULL;
        size_t buf_cap = 0;
        int buf_mode = _IOFBF;
        uint32_t own_flag = 0;

        if (new_fd < 0) {
            saved_errno = errno;
            goto fail_already_closed;
        }
        if (stream == &sio_streams[0]) {
            buf = sio_stdin_buf;
            buf_cap = sizeof(sio_stdin_buf);
            buf_mode = _IOLBF;
        } else if (stream == &sio_streams[1]) {
            buf = sio_stdout_buf;
            buf_cap = sizeof(sio_stdout_buf);
            buf_mode = _IOLBF;
        } else if (stream == &sio_streams[2]) {
            buf = NULL;
            buf_cap = 0;
            buf_mode = _IONBF;
        } else {
            buf = (uint8_t *)malloc(BUFSIZ);
            if (buf == NULL) {
                (void)close(new_fd);
                saved_errno = ENOMEM;
                goto fail_already_closed;
            }
            buf_cap = BUFSIZ;
            buf_mode = _IOFBF;
            own_flag = SIO_FLAG_OWN_BUF;
        }
        stream->fd = new_fd;
        stream->buf_mode = buf_mode;
        stream->flags = SIO_FLAG_OPEN | sflags | own_flag | (was_static ? SIO_FLAG_STATIC_STREAM : 0U);
        stream->unget_len = 0;
        stream->buf = buf;
        stream->buf_cap = buf_cap;
        stream->rpos = 0;
        stream->rlen = 0;
        stream->wlen = 0;
        stream->orient = 0;
        stream->unget_wc = 0;
        stream->backend = NULL;
        stream->backend_ctx = NULL;
        sio_lock_guard_leave(stream, &guard, true);
        return stream;
    }

close_and_fail:
    if (stream->backend != NULL) {
        if (stream->backend->close != NULL) {
            (void)stream->backend->close(stream->backend_ctx);
        }
        stream->backend = NULL;
        stream->backend_ctx = NULL;
    } else if (stream->fd >= 0) {
        (void)close(stream->fd);
        stream->fd = -1;
    }
    if ((stream->flags & SIO_FLAG_OWN_BUF) != 0 && stream->buf != NULL) {
        free(stream->buf);
        stream->buf = NULL;
        stream->buf_cap = 0;
    }

fail_already_closed:
    if (was_static) {
        stream->flags = SIO_FLAG_STATIC_STREAM;
        stream->fd = -1;
        stream->buf = NULL;
        stream->buf_cap = 0;
        stream->rpos = 0;
        stream->rlen = 0;
        stream->wlen = 0;
        stream->unget_len = 0;
        stream->orient = 0;
        stream->unget_wc = 0;
        stream->backend = NULL;
        stream->backend_ctx = NULL;
        sio_lock_guard_leave(stream, &guard, true);
    } else {
        sio_lock_guard_leave(stream, &guard, false);
        sio_rlock_acquire(&sio_table_rlock);
        (void)micros_runtime_memset(stream, 0, sizeof(*stream));
        sio_rlock_release(&sio_table_rlock);
    }
    errno = saved_errno;
    return NULL;
}

int fgetpos(FILE *restrict stream, fpos_t *restrict pos)
{
    off_t off;

    if (stream == NULL) {
        return micros_posix_set_errno(EBADF);
    }
    if (pos == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    off = ftello(stream);
    if (off == (off_t)-1) {
        return -1;
    }
    pos->__offset = off;
    return 0;
}

int fsetpos(FILE *stream, const fpos_t *pos)
{
    if (stream == NULL) {
        return micros_posix_set_errno(EBADF);
    }
    if (pos == NULL || pos->__offset < 0) {
        return micros_posix_set_errno(EINVAL);
    }
    return fseeko(stream, pos->__offset, SEEK_SET);
}

ssize_t getdelim(char **restrict lineptr, size_t *restrict n, int delimiter, FILE *restrict stream)
{
    struct __micros_pthread_cleanup_node guard;
    size_t pos = 0;
    int target = (unsigned char)delimiter;

    if (lineptr == NULL || n == NULL) {
        return (ssize_t)micros_posix_set_errno(EINVAL);
    }
    if (stream == NULL) {
        return (ssize_t)micros_posix_set_errno(EBADF);
    }
    sio_lock_guard_enter(stream, &guard);
    if ((stream->flags & SIO_FLAG_OPEN) == 0 || (stream->flags & SIO_FLAG_READ) == 0) {
        stream->flags |= SIO_FLAG_ERR;
        sio_lock_guard_leave(stream, &guard, true);
        return (ssize_t)micros_posix_set_errno(EBADF);
    }
    if (*lineptr == NULL || *n == 0) {
        size_t init_cap = 128U;
        char *nbuf = (char *)realloc(*lineptr, init_cap);

        if (nbuf == NULL) {
            stream->flags |= SIO_FLAG_ERR;
            sio_lock_guard_leave(stream, &guard, true);
            return (ssize_t)micros_posix_set_errno(ENOMEM);
        }
        *lineptr = nbuf;
        *n = init_cap;
    }
    for (;;) {
        bool had_err = (stream->flags & SIO_FLAG_ERR) != 0;
        int ch;
        bool read_err;

        stream->flags &= ~SIO_FLAG_ERR;
        ch = sio_fgetc_unlocked(stream);
        read_err = (stream->flags & SIO_FLAG_ERR) != 0;
        if (had_err) {
            stream->flags |= SIO_FLAG_ERR;
        }
        if (ch == EOF) {
            (*lineptr)[pos] = '\0';
            if (pos == 0 || read_err) {
                sio_lock_guard_leave(stream, &guard, true);
                return -1;
            }
            sio_lock_guard_leave(stream, &guard, true);
            return (ssize_t)pos;
        }
        if (pos >= (size_t)SSIZE_MAX) {
            (*lineptr)[pos] = '\0';
            stream->flags |= SIO_FLAG_ERR;
            sio_lock_guard_leave(stream, &guard, true);
            return (ssize_t)micros_posix_set_errno(EOVERFLOW);
        }
        if (pos + 2U > *n) {
            size_t ncap = *n;
            char *grown;

            if (ncap > SIZE_MAX / 2U) {
                ncap = pos + 2U;
            } else {
                ncap *= 2U;
                if (ncap < pos + 2U) {
                    ncap = pos + 2U;
                }
            }
            grown = (char *)realloc(*lineptr, ncap);
            if (grown == NULL) {
                (*lineptr)[pos] = '\0';
                stream->flags |= SIO_FLAG_ERR;
                sio_lock_guard_leave(stream, &guard, true);
                return (ssize_t)micros_posix_set_errno(ENOMEM);
            }
            *lineptr = grown;
            *n = ncap;
        }
        (*lineptr)[pos++] = (char)ch;
        if (ch == target) {
            (*lineptr)[pos] = '\0';
            sio_lock_guard_leave(stream, &guard, true);
            return (ssize_t)pos;
        }
    }
}

ssize_t getline(char **restrict lineptr, size_t *restrict n, FILE *restrict stream)
{
    return getdelim(lineptr, n, '\n', stream);
}

int vasprintf(char **restrict ptr, const char *restrict fmt, va_list ap)
{
    va_list ap_copy;
    int needed;
    char *buf;
    int written;

    if (ptr == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    *ptr = NULL;
    if (fmt == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    va_copy(ap_copy, ap);
    needed = micros_posix_vsnprintf_ex(NULL, 0, fmt, ap, false);
    if (needed < 0) {
        va_end(ap_copy);
        return micros_posix_set_errno(EOVERFLOW);
    }
    buf = (char *)malloc((size_t)needed + 1U);
    if (buf == NULL) {
        va_end(ap_copy);
        return micros_posix_set_errno(ENOMEM);
    }
    written = micros_posix_vsnprintf_ex(buf, (size_t)needed + 1U, fmt, ap_copy, true);
    va_end(ap_copy);
    if (written < 0) {
        free(buf);
        return micros_posix_set_errno(EOVERFLOW);
    }
    *ptr = buf;
    return written;
}

int asprintf(char **restrict ptr, const char *restrict fmt, ...)
{
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = vasprintf(ptr, fmt, ap);
    va_end(ap);
    return rc;
}

static uint32_t sio_tmp_seq;

FILE *tmpfile(void)
{
    static const char *const dirs[2] = {"/tmp", ""};
    pid_t pid = getpid();

    for (size_t d = 0; d < 2U; ++d) {
        for (unsigned int attempt = 0; attempt < 64U; ++attempt) {
            char path[L_tmpnam];
            uint32_t seq = __atomic_add_fetch(&sio_tmp_seq, 1U, __ATOMIC_RELAXED);
            int fd;
            FILE *fp;

            (void)micros_posix_snprintf(
                path, sizeof(path), "%s/.tmpf_%lld_%u",
                dirs[d], (long long)pid, (unsigned int)seq
            );
            fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
            if (fd < 0) {
                if (errno == EEXIST) {
                    continue;
                }
                if (d == 0 && (errno == ENOENT || errno == ENOTDIR
                               || errno == EACCES || errno == EROFS)) {
                    break;
                }
                return NULL;
            }
            (void)unlink(path);
            fp = fdopen(fd, "w+b");
            if (fp == NULL) {
                int saved = errno;

                (void)close(fd);
                errno = saved;
                return NULL;
            }
            return fp;
        }
    }
    errno = EEXIST;
    return NULL;
}

char *tmpnam(char *s)
{
    static char static_buf[L_tmpnam];
    char *dst = s != NULL ? s : static_buf;
    int saved_errno = errno;
    const char *dir = access("/tmp", W_OK | X_OK) == 0 ? "/tmp" : "";
    pid_t pid = getpid();

    errno = saved_errno;
    for (unsigned int attempt = 0; attempt < 256U; ++attempt) {
        char cand[L_tmpnam];
        struct stat st;
        uint32_t seq = __atomic_add_fetch(&sio_tmp_seq, 1U, __ATOMIC_RELAXED);

        (void)micros_posix_snprintf(
            cand, sizeof(cand), "%s/.tmpn_%lld_%u",
            dir, (long long)pid, (unsigned int)seq
        );
        if (lstat(cand, &st) != 0 && errno == ENOENT) {
            size_t len = strlen(cand);

            memcpy(dst, cand, len + 1U);
            errno = saved_errno;
            return dst;
        }
    }
    errno = EEXIST;
    return NULL;
}

char *ctermid(char *s)
{
    static char static_buf[L_ctermid];
    char *dst = s != NULL ? s : static_buf;

    memcpy(dst, "/dev/tty", 9U);
    return dst;
}

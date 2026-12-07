#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

struct __micros_file {
    int fd;
    int buf_mode;
    uint32_t flags;
    int unget_char; /* -1 when empty */
    uint8_t *buf;
    size_t buf_cap;
    size_t rpos;
    size_t rlen;
    size_t wlen;
};

static struct __micros_file sio_streams[FOPEN_MAX];
static uint8_t sio_stdin_buf[256];
static uint8_t sio_stdout_buf[256];

FILE *stdin = &sio_streams[0];
FILE *stdout = &sio_streams[1];
FILE *stderr = &sio_streams[2];

void micros_posix_stdio_init(void)
{
    (void)micros_runtime_memset(sio_streams, 0, sizeof(sio_streams));
    sio_streams[0] = (struct __micros_file){
        .fd = STDIN_FILENO,
        .buf_mode = _IOLBF,
        .flags = SIO_FLAG_OPEN | SIO_FLAG_READ | SIO_FLAG_STATIC_STREAM,
        .unget_char = -1,
        .buf = sio_stdin_buf,
        .buf_cap = sizeof(sio_stdin_buf),
    };
    sio_streams[1] = (struct __micros_file){
        .fd = STDOUT_FILENO,
        .buf_mode = _IOLBF,
        .flags = SIO_FLAG_OPEN | SIO_FLAG_WRITE | SIO_FLAG_STATIC_STREAM,
        .unget_char = -1,
        .buf = sio_stdout_buf,
        .buf_cap = sizeof(sio_stdout_buf),
    };
    sio_streams[2] = (struct __micros_file){
        .fd = STDERR_FILENO,
        .buf_mode = _IONBF,
        .flags = SIO_FLAG_OPEN | SIO_FLAG_WRITE | SIO_FLAG_STATIC_STREAM,
        .unget_char = -1,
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

static int sio_flush_one(FILE *stream)
{
    if (stream == NULL || (stream->flags & SIO_FLAG_OPEN) == 0) {
        return 0;
    }
    if (stream->wlen > 0) {
        size_t done = 0;

        if (sio_write_all_fd(stream->fd, stream->buf, stream->wlen, &done) != 0) {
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
    return 0;
}

void micros_posix_stdio_flush_all(void)
{
    for (size_t i = 0; i < FOPEN_MAX; ++i) {
        if ((sio_streams[i].flags & SIO_FLAG_OPEN) != 0) {
            (void)sio_flush_one(&sio_streams[i]);
        }
    }
}

int fflush(FILE *stream)
{
    if (stream == NULL) {
        int rc = 0;

        for (size_t i = 0; i < FOPEN_MAX; ++i) {
            if ((sio_streams[i].flags & SIO_FLAG_OPEN) != 0) {
                if (sio_flush_one(&sio_streams[i]) != 0) {
                    rc = EOF;
                }
            }
        }
        return rc;
    }
    return sio_flush_one(stream);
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
    for (size_t i = 3; i < FOPEN_MAX; ++i) {
        if ((sio_streams[i].flags & SIO_FLAG_OPEN) == 0) {
            slot = &sio_streams[i];
            break;
        }
    }
    if (slot == NULL) {
        errno = EMFILE;
        return NULL;
    }
    buf = (uint8_t *)malloc(BUFSIZ);
    if (buf == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    *slot = (struct __micros_file){
        .fd = fd,
        .buf_mode = _IOFBF,
        .flags = SIO_FLAG_OPEN | SIO_FLAG_OWN_BUF | sflags,
        .unget_char = -1,
        .buf = buf,
        .buf_cap = BUFSIZ,
    };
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
    int rc = 0;
    int fd;

    if (stream == NULL || (stream->flags & SIO_FLAG_OPEN) == 0) {
        errno = EBADF;
        return EOF;
    }
    if (sio_flush_one(stream) != 0) {
        rc = EOF;
    }
    fd = stream->fd;
    if ((stream->flags & SIO_FLAG_OWN_BUF) != 0 && stream->buf != NULL) {
        free(stream->buf);
    }
    (void)micros_runtime_memset(stream, 0, sizeof(*stream));
    stream->unget_char = -1;
    if (close(fd) != 0) {
        rc = EOF;
    }
    return rc;
}

size_t fread(void *restrict ptr, size_t size, size_t nmemb, FILE *restrict stream)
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
    total = size * nmemb;
    if (stream->wlen > 0 && sio_flush_one(stream) != 0) {
        return 0;
    }
    if (stream->unget_char >= 0 && got < total) {
        dst[got++] = (uint8_t)stream->unget_char;
        stream->unget_char = -1;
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
            ssize_t n = read(stream->fd, stream->buf, stream->buf_cap);

            if (n < 0) {
                if (errno == EINTR) {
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
            ssize_t n = read(stream->fd, dst + got, total - got);

            if (n < 0) {
                if (errno == EINTR) {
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

size_t fwrite(const void *restrict ptr, size_t size, size_t nmemb, FILE *restrict stream)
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
    total = size * nmemb;
    stream->rpos = 0;
    stream->rlen = 0;
    stream->unget_char = -1;

    if (stream->buf == NULL || stream->buf_mode == _IONBF) {
        size_t done = 0;

        if (sio_write_all_fd(stream->fd, src, total, &done) != 0) {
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
            if (sio_flush_one(stream) != 0) {
                size_t committed = written > stream->wlen ? written - stream->wlen : 0;

                return committed / size;
            }
        }
    }
    return nmemb;
}

int fgetc(FILE *stream)
{
    uint8_t ch = 0;

    return fread(&ch, 1, 1, stream) == 1 ? (int)ch : EOF;
}

int getc(FILE *stream) { return fgetc(stream); }
int getchar(void) { return fgetc(stdin); }

int ungetc(int c, FILE *stream)
{
    if (stream == NULL || c == EOF || stream->unget_char >= 0) {
        return EOF;
    }
    stream->unget_char = (unsigned char)c;
    stream->flags &= ~SIO_FLAG_EOF;
    return (unsigned char)c;
}

char *fgets(char *restrict s, int size, FILE *restrict stream)
{
    int pos = 0;

    if (s == NULL || size <= 0 || stream == NULL) {
        return NULL;
    }
    while (pos + 1 < size) {
        int ch = fgetc(stream);

        if (ch == EOF) {
            if (pos == 0 || (stream->flags & SIO_FLAG_ERR) != 0) {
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
    return s;
}

int fputc(int c, FILE *stream)
{
    uint8_t ch = (uint8_t)c;

    return fwrite(&ch, 1, 1, stream) == 1 ? (int)ch : EOF;
}

int putc(int c, FILE *stream) { return fputc(c, stream); }
int putchar(int c) { return fputc(c, stdout); }

int fputs(const char *restrict s, FILE *restrict stream)
{
    size_t len;

    if (s == NULL || stream == NULL) {
        return EOF;
    }
    len = strlen(s);
    if (len == 0) {
        return 0;
    }
    return fwrite(s, 1, len, stream) == len ? 0 : EOF;
}

int puts(const char *s)
{
    if (fputs(s, stdout) == EOF || fputc('\n', stdout) == EOF) {
        return EOF;
    }
    return 0;
}

int fseeko(FILE *stream, off_t offset, int whence)
{
    if (stream == NULL || (stream->flags & SIO_FLAG_OPEN) == 0) {
        return micros_posix_set_errno(EBADF);
    }
    if (sio_flush_one(stream) != 0) {
        return -1;
    }
    if (whence == SEEK_CUR) {
        size_t buffered = stream->rlen - stream->rpos + (stream->unget_char >= 0 ? 1U : 0U);

        if (buffered > 0) {
            off_t cur = lseek(stream->fd, 0, SEEK_CUR);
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
            if (lseek(stream->fd, logical + offset, SEEK_SET) == (off_t)-1) {
                return -1;
            }
        } else if (lseek(stream->fd, offset, SEEK_CUR) == (off_t)-1) {
            return -1;
        }
    } else if (lseek(stream->fd, offset, whence) == (off_t)-1) {
        return -1;
    }
    stream->rpos = 0;
    stream->rlen = 0;
    stream->unget_char = -1;
    stream->flags &= ~SIO_FLAG_EOF;
    return 0;
}

int fseek(FILE *stream, long offset, int whence)
{
    return fseeko(stream, (off_t)offset, whence);
}

off_t ftello(FILE *stream)
{
    off_t pos;

    if (stream == NULL || (stream->flags & SIO_FLAG_OPEN) == 0) {
        return (off_t)micros_posix_set_errno(EBADF);
    }
    if ((stream->flags & SIO_FLAG_APPEND) != 0 && stream->wlen > 0) {
        if (sio_flush_one(stream) != 0) {
            return (off_t)-1;
        }
    }
    pos = lseek(stream->fd, 0, SEEK_CUR);
    if (pos == (off_t)-1) {
        return (off_t)-1;
    }
    if (stream->wlen > 0) {
        pos += (off_t)stream->wlen;
    } else {
        size_t buffered = stream->rlen - stream->rpos + (stream->unget_char >= 0 ? 1U : 0U);

        pos = pos > (off_t)buffered ? pos - (off_t)buffered : 0;
    }
    return pos;
}

long ftell(FILE *stream)
{
    return (long)ftello(stream);
}

void rewind(FILE *stream)
{
    if (stream == NULL) {
        return;
    }
    (void)fseeko(stream, 0, SEEK_SET);
    stream->flags &= ~(SIO_FLAG_EOF | SIO_FLAG_ERR);
}

int feof(FILE *stream) { return stream != NULL && (stream->flags & SIO_FLAG_EOF) != 0; }
int ferror(FILE *stream) { return stream != NULL && (stream->flags & SIO_FLAG_ERR) != 0; }
void clearerr(FILE *stream)
{
    if (stream != NULL) {
        stream->flags &= ~(SIO_FLAG_EOF | SIO_FLAG_ERR);
    }
}

int fileno(FILE *stream)
{
    if (stream == NULL || (stream->flags & SIO_FLAG_OPEN) == 0) {
        return micros_posix_set_errno(EBADF);
    }
    return stream->fd;
}

int setvbuf(FILE *restrict stream, char *restrict buf, int mode, size_t size)
{
    if (
        stream == NULL
        || (stream->flags & SIO_FLAG_OPEN) == 0
        || (mode != _IOFBF && mode != _IOLBF && mode != _IONBF)
    ) {
        return -1;
    }
    (void)sio_flush_one(stream);
    stream->rpos = 0;
    stream->rlen = 0;
    stream->buf_mode = mode;
    if (mode == _IONBF) {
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
            errno = ENOMEM;
            return -1;
        }
        stream->buf = nbuf;
        stream->buf_cap = alloc_size;
        stream->flags |= SIO_FLAG_OWN_BUF;
    }
    return 0;
}

void setbuf(FILE *restrict stream, char *restrict buf)
{
    (void)setvbuf(stream, buf, buf != NULL ? _IOFBF : _IONBF, BUFSIZ);
}

int vfprintf(FILE *restrict stream, const char *restrict fmt, va_list ap)
{
    char small[256];
    va_list ap_copy;
    int needed;

    if (
        stream == NULL
        || (stream->flags & SIO_FLAG_OPEN) == 0
        || (stream->flags & SIO_FLAG_WRITE) == 0
    ) {
        if (stream != NULL) {
            stream->flags |= SIO_FLAG_ERR;
        }
        return micros_posix_set_errno(EBADF);
    }
    va_copy(ap_copy, ap);
    needed = micros_posix_vsnprintf(small, sizeof(small), fmt, ap);
    if (needed < 0) {
        va_end(ap_copy);
        return -1;
    }
    if ((size_t)needed < sizeof(small)) {
        va_end(ap_copy);
        if (needed > 0 && fwrite(small, 1, (size_t)needed, stream) != (size_t)needed) {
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
        (void)micros_posix_vsnprintf(heap, (size_t)needed + 1U, fmt, ap_copy);
        va_end(ap_copy);
        rc = fwrite(heap, 1, (size_t)needed, stream) == (size_t)needed ? needed : -1;
        free(heap);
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
    needed = micros_posix_vsnprintf(small, sizeof(small), fmt, ap);
    if (needed < 0) {
        va_end(ap_copy);
        return -1;
    }
    if ((size_t)needed < sizeof(small)) {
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
        (void)micros_posix_vsnprintf(heap, (size_t)needed + 1U, fmt, ap_copy);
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
    int saved = errno;

    if (s != NULL && s[0] != '\0') {
        (void)fprintf(stderr, "%s: %s\n", s, strerror(saved));
    } else {
        (void)fprintf(stderr, "%s\n", strerror(saved));
    }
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

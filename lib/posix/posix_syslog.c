#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

enum {
    SLOG_IDENT_MAX = 64,
    SLOG_LINE_MAX = 1024,
};

static uint32_t slog_lock;
static char slog_ident[SLOG_IDENT_MAX];
static bool slog_has_ident;
static int slog_opt;
static int slog_facility = LOG_USER;
static int slog_mask = LOG_UPTO(LOG_DEBUG);
static int slog_fd = -1;
static int slog_sock_fd = -1;

static void slog_atfork_prepare(void);
static void slog_atfork_parent(void);
static void slog_atfork_child(void);

static void slog_acquire(void)
{
    if (__atomic_load_n(&plibc_syslog_atfork_prepare_hook, __ATOMIC_ACQUIRE) == NULL) {
        __atomic_store_n(
            &plibc_syslog_atfork_child_hook, slog_atfork_child, __ATOMIC_RELEASE
        );
        __atomic_store_n(
            &plibc_syslog_atfork_parent_hook, slog_atfork_parent, __ATOMIC_RELEASE
        );
        __atomic_store_n(
            &plibc_syslog_atfork_prepare_hook, slog_atfork_prepare, __ATOMIC_RELEASE
        );
    }
    for (uint32_t spins = 0U;;) {
        uint32_t expected = 0U;

        if (__atomic_compare_exchange_n(
                &slog_lock, &expected, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
            )) {
            return;
        }
        if (++spins >= 64U) {
            spins = 0U;
            (void)micros_runtime_thread_yield();
        }
    }
}

static void slog_release(void)
{
    __atomic_store_n(&slog_lock, 0U, __ATOMIC_RELEASE);
}

static void slog_atfork_prepare(void)
{
    slog_acquire();
}

static void slog_atfork_parent(void)
{
    slog_release();
}

static void slog_atfork_child(void)
{
    __atomic_store_n(&slog_lock, 0U, __ATOMIC_RELAXED);
}

static bool slog_is_setugid(void)
{
    return getuid() != geteuid() || getgid() != getegid();
}

static int slog_open_sock_locked(void)
{
    if (slog_sock_fd >= 0) {
        return slog_sock_fd;
    }
    int s = socket(AF_UNIX, SOCK_DGRAM, 0);

    if (s < 0) {
        return -1;
    }
    (void)fcntl(s, F_SETFD, FD_CLOEXEC);
    int fl = fcntl(s, F_GETFL, 0);

    if (fl >= 0) {
        (void)fcntl(s, F_SETFL, fl | O_NONBLOCK);
    }
    slog_sock_fd = s;
    return slog_sock_fd;
}

static bool slog_try_dgram_locked(const char *line, size_t total)
{
    bool setugid = slog_is_setugid();
    const char *env_path = setugid ? NULL : getenv("MICROS_SYSLOG_PATH");

    if (env_path != NULL && env_path[0] != '\0') {
        return false;
    }
    const char *sock_path = setugid ? NULL : getenv("MICROS_SYSLOG_SOCK");

    if (sock_path == NULL || sock_path[0] == '\0') {
        sock_path = "/var/run/log";
    }
    size_t plen = strlen(sock_path);
    struct sockaddr_un sa;

    if (plen == 0U || plen >= sizeof(sa.sun_path)) {
        return false;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path, sock_path, plen + 1U);

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (slog_open_sock_locked() < 0) {
            return false;
        }
        ssize_t sent = sendto(
            slog_sock_fd, line, total, MSG_NOSIGNAL,
            (const struct sockaddr *)&sa, (socklen_t)sizeof(sa)
        );

        if (sent == (ssize_t)total) {
            return true;
        }
        if (attempt == 0 && (errno == EBADF || errno == ENOTSOCK)) {
            slog_sock_fd = -1;
            continue;
        }
        return false;
    }
    return false;
}

static int slog_open_regular_nofollow(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0644);
    struct stat sb;

    if (fd < 0) {
        return -1;
    }
    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static int slog_open_backing_locked(void)
{
    const char *env_path;

    if (slog_fd >= 0) {
        return slog_fd;
    }
    env_path = slog_is_setugid() ? NULL : getenv("MICROS_SYSLOG_PATH");
    if (env_path != NULL && env_path[0] != '\0') {
        slog_fd = open(env_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    } else {
        slog_fd = slog_open_regular_nofollow("/tmp/syslog");
        if (slog_fd < 0) {
            slog_fd = slog_open_regular_nofollow("/etc/syslog");
        }
    }
    return slog_fd;
}

void openlog(const char *ident, int logopt, int facility)
{
    slog_acquire();
    if (slog_fd >= 0) {
        (void)close(slog_fd);
        slog_fd = -1;
    }
    if (slog_sock_fd >= 0) {
        (void)close(slog_sock_fd);
        slog_sock_fd = -1;
    }
    if (ident != NULL && ident[0] != '\0') {
        size_t len = strlen(ident);

        if (len >= sizeof(slog_ident)) {
            len = sizeof(slog_ident) - 1U;
        }
        memcpy(slog_ident, ident, len);
        slog_ident[len] = '\0';
        slog_has_ident = true;
    } else {
        slog_ident[0] = '\0';
        slog_has_ident = false;
    }
    slog_opt = logopt;
    if ((facility & LOG_FACMASK) != 0) {
        slog_facility = facility & LOG_FACMASK;
    } else if (facility == 0) {
        slog_facility = LOG_USER;
    }
    if ((logopt & LOG_NDELAY) != 0) {
        const char *env_path = slog_is_setugid() ? NULL : getenv("MICROS_SYSLOG_PATH");

        if (env_path != NULL && env_path[0] != '\0') {
            (void)slog_open_backing_locked();
        } else if (slog_open_sock_locked() < 0) {
            (void)slog_open_backing_locked();
        }
    }
    slog_release();
}

void closelog(void)
{
    slog_acquire();
    if (slog_fd >= 0) {
        (void)close(slog_fd);
        slog_fd = -1;
    }
    if (slog_sock_fd >= 0) {
        (void)close(slog_sock_fd);
        slog_sock_fd = -1;
    }
    slog_has_ident = false;
    slog_ident[0] = '\0';
    slog_opt = 0;
    slog_facility = LOG_USER;
    slog_release();
}

int setlogmask(int maskpri)
{
    int prev;

    slog_acquire();
    prev = slog_mask;
    if (maskpri != 0) {
        slog_mask = maskpri & LOG_UPTO(LOG_DEBUG);
    }
    slog_release();
    return prev;
}

static char *slog_expand_percent_m(const char *fmt, int saved_errno)
{
    const char *err_str = strerror(saved_errno);
    size_t err_len = err_str != NULL ? strlen(err_str) : 0U;
    size_t out_cap = strlen(fmt) + 64U;
    char *out = (char *)malloc(out_cap);
    size_t pos = 0U;

    if (out == NULL) {
        return NULL;
    }
    for (const char *p = fmt; *p != '\0'; ++p) {
        if (*p == '%' && p[1] == '%') {
            if (pos + 3U > out_cap) {
                size_t nc = out_cap * 2U + 16U;
                char *g = (char *)realloc(out, nc);

                if (g == NULL) {
                    free(out);
                    return NULL;
                }
                out = g;
                out_cap = nc;
            }
            out[pos++] = '%';
            out[pos++] = '%';
            ++p;
            continue;
        }
        if (*p == '%' && p[1] == 'm') {
            for (size_t k = 0; k < err_len; ++k) {
                size_t need = err_str[k] == '%' ? 2U : 1U;

                if (pos + need + 1U > out_cap) {
                    size_t nc = out_cap * 2U + err_len + 16U;
                    char *g = (char *)realloc(out, nc);

                    if (g == NULL) {
                        free(out);
                        return NULL;
                    }
                    out = g;
                    out_cap = nc;
                }
                if (err_str[k] == '%') {
                    out[pos++] = '%';
                }
                out[pos++] = err_str[k];
            }
            ++p;
            continue;
        }
        if (pos + 2U > out_cap) {
            size_t nc = out_cap * 2U + 16U;
            char *g = (char *)realloc(out, nc);

            if (g == NULL) {
                free(out);
                return NULL;
            }
            out = g;
            out_cap = nc;
        }
        out[pos++] = *p;
    }
    out[pos] = '\0';
    return out;
}

static void slog_write_all(int fd, const char *buf, size_t len)
{
    size_t off = 0U;

    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        off += (size_t)n;
    }
}

void vsyslog(int priority, const char *message, va_list ap)
{
    int saved_errno = errno;
    int pri = LOG_PRI(priority);
    int fac;
    int opt;
    char ident_copy[SLOG_IDENT_MAX];
    bool has_ident;
    char *expanded;
    char *line;
    int hdr_len;
    int msg_len;
    size_t total;
    va_list ap_copy;

    if (message == NULL) {
        return;
    }
    slog_acquire();
    if ((slog_mask & LOG_MASK(pri)) == 0) {
        slog_release();
        return;
    }
    fac = (priority & LOG_FACMASK) != 0 ? (priority & LOG_FACMASK) : slog_facility;
    opt = slog_opt;
    has_ident = slog_has_ident;
    memcpy(ident_copy, slog_ident, sizeof(ident_copy));
    slog_release();

    expanded = slog_expand_percent_m(message, saved_errno);
    if (expanded == NULL) {
        errno = saved_errno;
        return;
    }
    line = (char *)malloc(SLOG_LINE_MAX);
    if (line == NULL) {
        free(expanded);
        errno = saved_errno;
        return;
    }
    if (has_ident) {
        if ((opt & LOG_PID) != 0) {
            hdr_len = snprintf(
                line, SLOG_LINE_MAX, "<%d>%s[%ld]: ",
                fac | pri, ident_copy, (long)getpid()
            );
        } else {
            hdr_len = snprintf(line, SLOG_LINE_MAX, "<%d>%s: ", fac | pri, ident_copy);
        }
    } else if ((opt & LOG_PID) != 0) {
        hdr_len = snprintf(line, SLOG_LINE_MAX, "<%d>[%ld]: ", fac | pri, (long)getpid());
    } else {
        hdr_len = snprintf(line, SLOG_LINE_MAX, "<%d>", fac | pri);
    }
    if (hdr_len < 0) {
        hdr_len = 0;
    }
    if ((size_t)hdr_len >= SLOG_LINE_MAX - 2U) {
        hdr_len = SLOG_LINE_MAX - 2;
    }
    va_copy(ap_copy, ap);
    msg_len = vsnprintf(
        line + hdr_len, (size_t)(SLOG_LINE_MAX - 1 - hdr_len), expanded, ap_copy
    );
    va_end(ap_copy);
    free(expanded);
    if (msg_len < 0) {
        msg_len = 0;
    }
    total = (size_t)hdr_len + (size_t)msg_len;
    if (total >= SLOG_LINE_MAX - 1U) {
        total = SLOG_LINE_MAX - 2U;
    }
    if (total == 0U || line[total - 1U] != '\n') {
        line[total++] = '\n';
    }
    line[total] = '\0';

    if ((opt & LOG_PERROR) != 0) {
        slog_write_all(STDERR_FILENO, line, total);
    }
    slog_acquire();
    if (!slog_try_dgram_locked(line, total)) {
        int fd = slog_open_backing_locked();

        if (fd >= 0) {
            slog_write_all(fd, line, total);
        } else if ((opt & LOG_CONS) != 0) {
            int cfd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC);

            if (cfd >= 0) {
                slog_write_all(cfd, line, total);
                (void)close(cfd);
            }
        }
    }
    slog_release();
    free(line);
    errno = saved_errno;
}

void syslog(int priority, const char *message, ...)
{
    va_list ap;

    va_start(ap, message);
    vsyslog(priority, message, ap);
    va_end(ap);
}

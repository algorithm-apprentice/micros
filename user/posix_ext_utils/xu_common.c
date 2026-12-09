#include "user/posix_ext_utils/xu_core.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

void xu_buf_init(struct xu_buf *b)
{
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void xu_buf_clear(struct xu_buf *b)
{
    b->len = 0;
    if (b->data != NULL) {
        b->data[0] = '\0';
    }
}

void xu_buf_free(struct xu_buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

bool xu_buf_reserve(struct xu_buf *b, size_t extra)
{
    size_t need;
    size_t ncap;
    char *nd;

    if (extra > SIZE_MAX - b->len - 1U) {
        return false;
    }
    need = b->len + extra + 1U;
    if (need <= b->cap) {
        return true;
    }
    ncap = b->cap == 0 ? 64U : b->cap;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2U) {
            ncap = need;
            break;
        }
        ncap *= 2U;
    }
    nd = (char *)realloc(b->data, ncap);
    if (nd == NULL) {
        return false;
    }
    b->data = nd;
    b->cap = ncap;
    return true;
}

bool xu_buf_push(struct xu_buf *b, char c)
{
    if (!xu_buf_reserve(b, 1U)) {
        return false;
    }
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
    return true;
}

bool xu_buf_append(struct xu_buf *b, const char *s, size_t n)
{
    if (n == 0) {
        return xu_buf_reserve(b, 0U) && (b->data[b->len] = '\0', true);
    }
    if (!xu_buf_reserve(b, n)) {
        return false;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

bool xu_buf_append_str(struct xu_buf *b, const char *s)
{
    return s != NULL ? xu_buf_append(b, s, strlen(s)) : true;
}

bool xu_read_line(FILE *fp, struct xu_buf *out, bool *had_nl)
{
    int ch;

    xu_buf_clear(out);
    if (had_nl != NULL) {
        *had_nl = false;
    }
    ch = fgetc(fp);
    if (ch == EOF) {
        return false;
    }
    while (ch != EOF) {
        if (ch == '\n') {
            if (had_nl != NULL) {
                *had_nl = true;
            }
            if (!xu_buf_reserve(out, 0U)) {
                return false;
            }
            out->data[out->len] = '\0';
            return true;
        }
        if (!xu_buf_push(out, (char)ch)) {
            return false;
        }
        ch = fgetc(fp);
    }
    if (!xu_buf_reserve(out, 0U)) {
        return false;
    }
    out->data[out->len] = '\0';
    return true;
}

char *xu_join_path(const char *dir, const char *name)
{
    size_t dlen;
    size_t nlen;
    bool need_slash;
    char *out;

    if (dir == NULL || name == NULL) {
        return NULL;
    }
    dlen = strlen(dir);
    nlen = strlen(name);
    if (dlen == 0) {
        return strdup(name);
    }
    need_slash = (dir[dlen - 1U] != '/');
    out = (char *)malloc(dlen + (need_slash ? 1U : 0U) + nlen + 1U);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, dir, dlen);
    if (need_slash) {
        out[dlen++] = '/';
    }
    memcpy(out + dlen, name, nlen + 1U);
    return out;
}

const char *xu_basename_ptr(const char *path)
{
    const char *slash;

    if (path == NULL) {
        return "";
    }
    slash = strrchr(path, '/');
    return slash != NULL ? (slash + 1) : path;
}

int xu_mkdir_p(const char *path, mode_t mode)
{
    char *copy;
    char *p;
    size_t len;
    struct stat st;

    if (path == NULL || path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    if (stat(path, &st) == 0) {
        if (S_ISDIR(st.st_mode)) {
            return 0;
        }
        errno = ENOTDIR;
        return -1;
    }
    copy = strdup(path);
    if (copy == NULL) {
        errno = ENOMEM;
        return -1;
    }
    len = strlen(copy);
    while (len > 1U && copy[len - 1U] == '/') {
        copy[--len] = '\0';
    }
    for (p = copy + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(copy, 0777) != 0 && errno != EEXIST) {
                int saved = errno;

                if (stat(copy, &st) != 0 || !S_ISDIR(st.st_mode)) {
                    free(copy);
                    errno = saved;
                    return -1;
                }
            }
            *p = '/';
        }
    }
    if (mkdir(copy, mode) != 0 && errno != EEXIST) {
        int saved = errno;

        if (stat(copy, &st) != 0 || !S_ISDIR(st.st_mode)) {
            free(copy);
            errno = saved;
            return -1;
        }
    }
    free(copy);
    return 0;
}

bool xu_parse_i64(const char *s, int64_t *out)
{
    char *end = NULL;
    long long v;

    if (s == NULL || *s == '\0') {
        return false;
    }
    errno = 0;
    v = strtoll(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = (int64_t)v;
    return true;
}

bool xu_parse_u64_base(const char *s, int base, uint64_t *out)
{
    char *end = NULL;
    unsigned long long v;

    if (s == NULL) {
        return false;
    }
    while (*s == ' ' || *s == '\t') {
        ++s;
    }
    if (*s == '\0' || *s == '-' || *s == '+') {
        return false;
    }
    errno = 0;
    v = strtoull(s, &end, base);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = (uint64_t)v;
    return true;
}

void xu_reset_getopt(void)
{
#if defined(__APPLE__) || defined(__FreeBSD__)
    extern int optreset;

    optind = 1;
    optreset = 1;
#else
    optind = 0;
#endif
    opterr = 0;
}

int xu_spawn_and_wait(char *const *argv, int *wstatus_out, int *exec_errno_out)
{
    int epipe[2] = {-1, -1};
    pid_t pid;
    int st = 0;
    int child_err = 0;
    ssize_t r;

    if (exec_errno_out != NULL) {
        *exec_errno_out = 0;
    }
    if (wstatus_out != NULL) {
        *wstatus_out = 0;
    }
    if (pipe(epipe) != 0) {
        return -1;
    }
    if (fcntl(epipe[1], F_SETFD, FD_CLOEXEC) != 0) {
        (void)close(epipe[0]);
        (void)close(epipe[1]);
        return -1;
    }
    (void)fflush(stdout);
    (void)fflush(stderr);
    pid = fork();
    if (pid < 0) {
        (void)close(epipe[0]);
        (void)close(epipe[1]);
        return -1;
    }
    if (pid == 0) {
        int err;

        (void)close(epipe[0]);
        (void)execvp(argv[0], argv);
        err = errno;
        if (write(epipe[1], &err, sizeof(err)) < 0) {
            /* Best-effort status report */
        }
        (void)close(epipe[1]);
        _exit(err == ENOENT ? 127 : 126);
    }
    (void)close(epipe[1]);
    do {
        r = read(epipe[0], &child_err, sizeof(child_err));
    } while (r < 0 && errno == EINTR);
    (void)close(epipe[0]);
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    if (r == (ssize_t)sizeof(child_err) && exec_errno_out != NULL) {
        *exec_errno_out = child_err;
    }
    if (wstatus_out != NULL) {
        *wstatus_out = st;
    }
    return 0;
}

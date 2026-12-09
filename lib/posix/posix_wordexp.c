#include "lib/posix/posix_wordexp_core.h"

#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <glob.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wordexp.h>

static const char *pwe_get_env(void *ctx, const char *name)
{
    (void)ctx;
    return getenv(name);
}

static int pwe_set_env(void *ctx, const char *name, const char *val)
{
    (void)ctx;
    return setenv(name, val, 1);
}

static int pwe_get_user_home(void *ctx, const char *user, char **out_home)
{
    struct passwd *pw;
    size_t len;
    char *copy;

    (void)ctx;
    *out_home = NULL;
    pw = getpwnam(user);
    if (pw == NULL || pw->pw_dir == NULL || pw->pw_dir[0] == '\0') {
        return 1;
    }
    len = strlen(pw->pw_dir);
    copy = (char *)malloc(len + 1U);
    if (copy == NULL) {
        return WRDE_NOSPACE;
    }
    memcpy(copy, pw->pw_dir, len + 1U);
    *out_home = copy;
    return 0;
}

static int pwe_run_cmd(
    void *ctx, const char *cmd, bool show_err, char **out_buf, size_t *out_len
)
{
    int pfd[2] = {-1, -1};
    pid_t pid;
    char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;
    int status = 0;

    (void)ctx;
    *out_buf = NULL;
    *out_len = 0;
    if (pipe2(pfd, O_CLOEXEC) != 0) {
        return WRDE_NOSPACE;
    }
    (void)fflush(NULL);
    pid = fork();
    if (pid < 0) {
        (void)close(pfd[0]);
        (void)close(pfd[1]);
        return WRDE_NOSPACE;
    }
    if (pid == 0) {
        (void)close(pfd[0]);
        if (pfd[1] != STDOUT_FILENO) {
            if (dup2(pfd[1], STDOUT_FILENO) < 0) {
                _exit(127);
            }
            (void)close(pfd[1]);
        } else if (fcntl(STDOUT_FILENO, F_SETFD, 0) < 0) {
            /* Clear O_CLOEXEC if pipe2() returned STDOUT_FILENO directly. */
            _exit(127);
        }
        if (!show_err) {
            int null_fd = open("/dev/null", O_WRONLY);

            if (null_fd >= 0) {
                if (null_fd != STDERR_FILENO) {
                    (void)dup2(null_fd, STDERR_FILENO);
                    (void)close(null_fd);
                }
            } else {
                /*
                 * Without /dev/null, bind STDERR_FILENO to the read end of a
                 * pipe so stderr writes fail immediately with EBADF (neither
                 * blocking nor raising SIGPIPE) while keeping fd 2 occupied.
                 */
                int sink[2];

                if (pipe(sink) == 0) {
                    (void)close(sink[1]);
                    if (sink[0] != STDERR_FILENO) {
                        (void)dup2(sink[0], STDERR_FILENO);
                        (void)close(sink[0]);
                    }
                } else {
                    (void)close(STDERR_FILENO);
                }
            }
        }
        (void)execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    (void)close(pfd[1]);
    for (;;) {
        char chunk[128];
        ssize_t n = read(pfd[0], chunk, sizeof(chunk));

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            (void)close(pfd[0]);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            return WRDE_NOSPACE;
        }
        if (n == 0) {
            break;
        }
        if ((size_t)n > SIZE_MAX - len - 1U) {
            free(buf);
            (void)close(pfd[0]);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            return WRDE_NOSPACE;
        }
        if (len + (size_t)n + 1U > cap) {
            size_t ncap = cap == 0 ? 128U : cap;
            char *grown;

            while (ncap < len + (size_t)n + 1U) {
                if (ncap > SIZE_MAX / 2U) {
                    ncap = len + (size_t)n + 1U;
                    break;
                }
                ncap *= 2U;
            }
            grown = (char *)realloc(buf, ncap);
            if (grown == NULL) {
                free(buf);
                (void)close(pfd[0]);
                while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
                }
                return WRDE_NOSPACE;
            }
            buf = grown;
            cap = ncap;
        }
        memcpy(buf + len, chunk, (size_t)n);
        len += (size_t)n;
        buf[len] = '\0';
    }
    (void)close(pfd[0]);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    *out_buf = buf;
    *out_len = len;
    return 0;
}

static int pwe_glob_match(
    void *ctx, const char *pattern, char ***out_matches, size_t *out_count
)
{
    glob_t g;
    int rc;
    char **list;

    (void)ctx;
    *out_matches = NULL;
    *out_count = 0;
    memset(&g, 0, sizeof(g));
    rc = glob(pattern, 0, NULL, &g);
    if (rc == GLOB_NOSPACE) {
        globfree(&g);
        return WRDE_NOSPACE;
    }
    if (rc != 0 || g.gl_pathc == 0) {
        globfree(&g);
        return 1;
    }
    list = (char **)calloc(g.gl_pathc, sizeof(*list));
    if (list == NULL) {
        globfree(&g);
        return WRDE_NOSPACE;
    }
    for (size_t i = 0; i < g.gl_pathc; ++i) {
        size_t len = strlen(g.gl_pathv[i]);

        list[i] = (char *)malloc(len + 1U);
        if (list[i] == NULL) {
            for (size_t j = 0; j < i; ++j) {
                free(list[j]);
            }
            free(list);
            globfree(&g);
            return WRDE_NOSPACE;
        }
        memcpy(list[i], g.gl_pathv[i], len + 1U);
    }
    *out_matches = list;
    *out_count = g.gl_pathc;
    globfree(&g);
    return 0;
}

static int pwe_fnmatch(const char *pattern, const char *str)
{
    return fnmatch(pattern, str, 0);
}

int wordexp(const char *restrict words, wordexp_t *restrict pwordexp, int flags)
{
    static const struct micros_wordexp_ops ops = {
        .ctx = NULL,
        .get_env = pwe_get_env,
        .set_env = pwe_set_env,
        .get_user_home = pwe_get_user_home,
        .run_cmd = pwe_run_cmd,
        .glob_match = pwe_glob_match,
        .fnmatch_fn = pwe_fnmatch,
    };

    return micros_wordexp_run(words, pwordexp, flags, &ops);
}

void wordfree(wordexp_t *pwordexp)
{
    micros_wordfree_run(pwordexp);
}

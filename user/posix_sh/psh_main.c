#include "user/posix_sh/psh_runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

char *psh_read_fd_all(int fd)
{
    char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;
    char *chunk = (char *)malloc(256);

    if (chunk == NULL) {
        return NULL;
    }
    for (;;) {
        ssize_t n = read(fd, chunk, 256);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(chunk);
            free(buf);
            return NULL;
        }
        if (n == 0) {
            break;
        }
        if (len + (size_t)n + 1U > cap) {
            size_t ncap = cap == 0 ? 512U : cap * 2U;

            while (ncap < len + (size_t)n + 1U) {
                ncap *= 2U;
            }
            {
                char *grown = (char *)realloc(buf, ncap);

                if (grown == NULL) {
                    free(chunk);
                    free(buf);
                    return NULL;
                }
                buf = grown;
                cap = ncap;
            }
        }
        memcpy(buf + len, chunk, (size_t)n);
        len += (size_t)n;
    }
    free(chunk);
    if (buf == NULL) {
        buf = (char *)calloc(1, 1);
    } else {
        buf[len] = '\0';
    }
    return buf;
}

#ifndef MICROS_HOST_TEST
static int psh_read_interactive_line(char *buf, size_t cap)
{
    size_t len = 0;

    for (;;) {
        ssize_t n = read(STDIN_FILENO, buf + len, cap - 1U - len);

        if (n < 0) {
            if (errno == EINTR) {
                return -2;
            }
            return -1;
        }
        if (n == 0) {
            if (len == 0) {
                return 0;
            }
            break;
        }
        len += (size_t)n;
        if (buf[len - 1U] == '\n' || len + 1U >= cap) {
            break;
        }
    }
    buf[len] = '\0';
    return (int)len;
}

static int psh_finish(struct psh_shell *sh, int exit_rc)
{
    if (sh->exit_requested) {
        exit_rc = sh->exit_code;
    }
    psh_trap_run_exit(sh);
    if (sh->exit_requested) {
        exit_rc = sh->exit_code;
    }
    psh_jobs_free(sh);
    psh_vars_free(sh);
    free(sh);
    return exit_rc;
}

int main(int argc, char *argv[])
{
    struct psh_shell *sh = (struct psh_shell *)calloc(1, sizeof(*sh));
    int exit_rc = 0;

    if (sh == NULL) {
        return 1;
    }
    sh->root_pid = getpid();
    sh->arg0 = strdup((argc > 0 && argv[0] != NULL) ? argv[0] : "sh");
    psh_vars_init(sh);

    /* Mode 1: sh -c command_string [command_name [args...]] */
    if (argc >= 2 && strcmp(argv[1], "-c") == 0) {
        if (argc < 3) {
            (void)fprintf(stderr, "sh: -c: option requires an argument\n");
            psh_vars_free(sh);
            free(sh);
            return 2;
        }
        sh->interactive = false;
        psh_jobs_init(sh);
        if (argc >= 4) {
            free(sh->arg0);
            sh->arg0 = strdup(argv[3]);
            psh_set_positional(sh, argv + 4, argc - 4);
        }
        exit_rc = psh_eval_string(sh, argv[2]);
        return psh_finish(sh, exit_rc);
    }

    /* Mode 2: sh script_file [args...] */
    if (argc >= 2 && strcmp(argv[1], "-") != 0) {
        int fd = open(argv[1], O_RDONLY);
        char *script;

        if (fd < 0) {
            (void)fprintf(stderr, "sh: %s: %s\n", argv[1], strerror(errno));
            psh_vars_free(sh);
            free(sh);
            return 127;
        }
        sh->interactive = false;
        psh_jobs_init(sh);
        free(sh->arg0);
        sh->arg0 = strdup(argv[1]);
        psh_set_positional(sh, argv + 2, argc - 2);
        script = psh_read_fd_all(fd);
        (void)close(fd);
        if (script != NULL) {
            exit_rc = psh_eval_string(sh, script);
            free(script);
        } else {
            exit_rc = 1;
        }
        return psh_finish(sh, exit_rc);
    }

    /* Mode 3: Interactive TTY shell or non-interactive stdin */
    sh->interactive = isatty(STDIN_FILENO) != 0;
    psh_jobs_init(sh);
    if (!sh->interactive) {
        char *script = psh_read_fd_all(STDIN_FILENO);

        if (script != NULL) {
            exit_rc = psh_eval_string(sh, script);
            free(script);
        } else {
            exit_rc = 1;
        }
    } else {
        char *line = (char *)malloc(512);

        (void)printf("micros posix shell 0.1.0\n");
        (void)fflush(stdout);
        while (!sh->exit_requested && line != NULL) {
            const char *ps1 = psh_var_get(sh, "PS1");
            int n;

            psh_jobs_reap_nonblocking(sh, true);
            psh_trap_run_pending(sh);
            if (sh->exit_requested) {
                break;
            }
            (void)fputs(ps1 != NULL ? ps1 : "micros$ ", stdout);
            (void)fflush(stdout);
            n = psh_read_interactive_line(line, 512);
            if (n == -2) {
                psh_trap_run_pending(sh);
                continue;
            }
            if (n <= 0) {
                break;
            }
            (void)psh_eval_string(sh, line);
        }
        free(line);
        exit_rc = sh->exit_requested ? sh->exit_code : sh->last_status;
    }
    return psh_finish(sh, exit_rc);
}
#endif

#include "user/posix_sh/psh_runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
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
static int psh_tty_read_chunk(void *ctx, uint8_t *buf, size_t cap)
{
    (void)ctx;
    ssize_t n = read(STDIN_FILENO, buf, cap);

    if (n < 0) {
        if (errno == EINTR) {
            return -2;
        }
        return -1;
    }
    return (int)n;
}

static int psh_tty_write_bytes(void *ctx, const void *buf, size_t len)
{
    (void)ctx;
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0U;

    while (off < len) {
        ssize_t w = write(STDOUT_FILENO, p + off, len - off);

        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (w == 0) {
            break;
        }
        off += (size_t)w;
    }
    return 0;
}

static int psh_read_interactive_line(struct psh_shell *sh, const char *prompt, char *buf, size_t cap)
{
    struct termios orig;
    const char *term = psh_var_get(sh, "TERM");
    bool use_editor = (term == NULL || strcmp(term, "dumb") != 0)
        && tcgetattr(STDIN_FILENO, &orig) == 0
        && (orig.c_lflag & ICANON) != 0
        && (orig.c_lflag & ECHO) != 0;

    if (use_editor) {
        struct termios raw = orig;
        struct psh_edit_io io = {
            .ctx = NULL,
            .read_byte = NULL,
            .read_chunk = psh_tty_read_chunk,
            .write_bytes = psh_tty_write_bytes,
        };

        raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ECHOE | ECHOK | ECHONL);
        if (sh->traps[SIGINT] == NULL) {
            raw.c_lflag &= ~(tcflag_t)ISIG;
        }
        raw.c_iflag &= ~(tcflag_t)(ICRNL | INLCR | IXON);
        raw.c_cc[VMIN] = 1U;
        raw.c_cc[VTIME] = 0U;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
            (void)fflush(stdout);
            (void)psh_tty_write_bytes(NULL, prompt, strlen(prompt));
            int n = psh_edit_line(sh, prompt, buf, cap, &io);

            (void)tcsetattr(STDIN_FILENO, TCSANOW, &orig);
            return n;
        }
    }

    (void)fputs(prompt, stdout);
    (void)fflush(stdout);
    size_t len = 0;

    while (sh->tty_rx_pos < sh->tty_rx_len && len + 1U < cap) {
        uint8_t b = sh->tty_rx_buf[sh->tty_rx_pos++];

        if (b == '\r') {
            b = '\n';
        }
        buf[len++] = (char)b;
        if (b == '\n') {
            buf[len] = '\0';
            return (int)len;
        }
    }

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

    int arg_idx = 1;
    bool mode_c = false;
    bool mode_s = false;

    while (arg_idx < argc && argv[arg_idx][0] == '-') {
        const char *opt = argv[arg_idx];

        if (strcmp(opt, "--") == 0 || strcmp(opt, "-") == 0) {
            ++arg_idx;
            break;
        }
        for (size_t k = 1U; opt[k] != '\0'; ++k) {
            if (opt[k] == 'i') {
                /* Accepted; interactive mode determined below for Mode 3. */
            } else if (opt[k] == 'c') {
                mode_c = true;
            } else if (opt[k] == 's') {
                mode_s = true;
            } else if (opt[k] == 'e') {
                sh->opt_errexit = true;
            } else if (opt[k] == 'u') {
                sh->opt_nounset = true;
            } else if (opt[k] == 'x') {
                sh->opt_xtrace = true;
            } else {
                (void)fprintf(stderr, "sh: unknown option -%c\n", opt[k]);
                psh_vars_free(sh);
                free(sh);
                return 2;
            }
        }
        ++arg_idx;
    }
    if (mode_c && mode_s) {
        (void)fprintf(stderr, "sh: cannot combine -c and -s\n");
        psh_vars_free(sh);
        free(sh);
        return 2;
    }

    /* Mode 1: sh [-euxi] -c command_string [command_name [args...]] */
    if (mode_c) {
        if (arg_idx >= argc) {
            (void)fprintf(stderr, "sh: -c: option requires an argument\n");
            psh_vars_free(sh);
            free(sh);
            return 2;
        }
        sh->interactive = false;
        psh_jobs_init(sh);
        if (arg_idx + 1 < argc) {
            free(sh->arg0);
            sh->arg0 = strdup(argv[arg_idx + 1]);
            psh_set_positional(sh, argv + arg_idx + 2, argc - (arg_idx + 2));
        }
        exit_rc = psh_eval_string(sh, argv[arg_idx]);
        return psh_finish(sh, exit_rc);
    }

    /* Mode 2: sh [-euxi] [--] script_file [args...] */
    if (!mode_s && arg_idx < argc) {
        int fd = open(argv[arg_idx], O_RDONLY);
        char *script;

        if (fd < 0) {
            (void)fprintf(stderr, "sh: %s: %s\n", argv[arg_idx], strerror(errno));
            psh_vars_free(sh);
            free(sh);
            return 127;
        }
        sh->interactive = false;
        psh_jobs_init(sh);
        free(sh->arg0);
        sh->arg0 = strdup(argv[arg_idx]);
        psh_set_positional(sh, argv + arg_idx + 1, argc - (arg_idx + 1));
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
    if (mode_s && arg_idx < argc) {
        psh_set_positional(sh, argv + arg_idx, argc - arg_idx);
    }
    sh->interactive = isatty(STDIN_FILENO) != 0;
    psh_jobs_init(sh);
    psh_hist_init(sh);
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
            const char *prompt = ps1 != NULL ? ps1 : "micros$ ";
            int n;

            psh_jobs_reap_nonblocking(sh, true);
            psh_trap_run_pending(sh);
            if (sh->exit_requested) {
                break;
            }
            n = psh_read_interactive_line(sh, prompt, line, 512);
            if (n == -2) {
                psh_trap_run_pending(sh);
                continue;
            }
            if (n == -3) {
                sh->last_status = 130;
                continue;
            }
            if (n <= 0) {
                break;
            }
            psh_hist_add(sh, line, true);
            (void)psh_eval_string(sh, line);
        }
        free(line);
        exit_rc = sh->exit_requested ? sh->exit_code : sh->last_status;
    }
    return psh_finish(sh, exit_rc);
}
#endif

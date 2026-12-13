#include "user/posix_sh/psh_runtime.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <unistd.h>

static bool blt_parse_long(const char *s, long *out)
{
    char *end = NULL;
    long v;

    if (s == NULL || s[0] == '\0') {
        return false;
    }
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = v;
    return true;
}

static bool blt_is_binary_test_op(const char *op)
{
    return strcmp(op, "=") == 0 || strcmp(op, "!=") == 0
        || strcmp(op, "-eq") == 0 || strcmp(op, "-ne") == 0
        || strcmp(op, "-lt") == 0 || strcmp(op, "-le") == 0
        || strcmp(op, "-gt") == 0 || strcmp(op, "-ge") == 0;
}

static int blt_test_primary(int argc, char **argv, int *pos)
{
    const char *tok;
    struct stat st;

    if (*pos >= argc) {
        return 2;
    }
    tok = argv[*pos];
    /* Check 3-argument binary operator first so '[ ! = ! ]' evaluates '=' cleanly. */
    if (*pos + 2 < argc && blt_is_binary_test_op(argv[*pos + 1])) {
        const char *op = argv[*pos + 1];
        const char *rhs = argv[*pos + 2];

        *pos += 3;
        if (strcmp(op, "=") == 0) return strcmp(tok, rhs) == 0 ? 0 : 1;
        if (strcmp(op, "!=") == 0) return strcmp(tok, rhs) != 0 ? 0 : 1;
        {
            long a = 0;
            long b = 0;

            if (!blt_parse_long(tok, &a) || !blt_parse_long(rhs, &b)) {
                return 2;
            }
            if (strcmp(op, "-eq") == 0) return a == b ? 0 : 1;
            if (strcmp(op, "-ne") == 0) return a != b ? 0 : 1;
            if (strcmp(op, "-lt") == 0) return a < b ? 0 : 1;
            if (strcmp(op, "-le") == 0) return a <= b ? 0 : 1;
            if (strcmp(op, "-gt") == 0) return a > b ? 0 : 1;
            return a >= b ? 0 : 1;
        }
    }
    if (strcmp(tok, "!") == 0 && *pos + 1 < argc) {
        int inner;

        ++(*pos);
        inner = blt_test_primary(argc, argv, pos);
        if (inner > 1) {
            return inner;
        }
        return inner == 0 ? 1 : 0;
    }
    if (*pos + 1 < argc && tok[0] == '-' && tok[1] != '\0' && tok[2] == '\0') {
        const char *arg = argv[*pos + 1];
        char f = tok[1];

        if (f == 'z' || f == 'n' || f == 'e' || f == 'f' || f == 'd' || f == 's'
            || f == 'r' || f == 'w' || f == 'x' || f == 'c' || f == 'b' || f == 'p'
            || f == 'S' || f == 'L' || f == 'h' || f == 'u' || f == 'g' || f == 't') {
            *pos += 2;
            if (f == 'z') return arg[0] == '\0' ? 0 : 1;
            if (f == 'n') return arg[0] != '\0' ? 0 : 1;
            if (f == 't') {
                long fd_num = 0;

                if (!blt_parse_long(arg, &fd_num) || fd_num < 0 || fd_num > 1024) return 1;
                return isatty((int)fd_num) ? 0 : 1;
            }
            if (f == 'r') return access(arg, R_OK) == 0 ? 0 : 1;
            if (f == 'w') return access(arg, W_OK) == 0 ? 0 : 1;
            if (f == 'x') return access(arg, X_OK) == 0 ? 0 : 1;
            if (f == 'L' || f == 'h') {
                return (lstat(arg, &st) == 0 && S_ISLNK(st.st_mode)) ? 0 : 1;
            }
            if (stat(arg, &st) != 0) return 1;
            if (f == 'e') return 0;
            if (f == 'f') return S_ISREG(st.st_mode) ? 0 : 1;
            if (f == 'd') return S_ISDIR(st.st_mode) ? 0 : 1;
            if (f == 'c') return S_ISCHR(st.st_mode) ? 0 : 1;
            if (f == 'b') return S_ISBLK(st.st_mode) ? 0 : 1;
            if (f == 'p') return S_ISFIFO(st.st_mode) ? 0 : 1;
            if (f == 'S') return S_ISSOCK(st.st_mode) ? 0 : 1;
            if (f == 'u') return (st.st_mode & S_ISUID) != 0 ? 0 : 1;
            if (f == 'g') return (st.st_mode & S_ISGID) != 0 ? 0 : 1;
            if (f == 's') return st.st_size > 0 ? 0 : 1;
        }
    }
    ++(*pos);
    return tok[0] != '\0' ? 0 : 1;
}

static int blt_test_and(int argc, char **argv, int *pos)
{
    int res = blt_test_primary(argc, argv, pos);

    if (res > 1) {
        return res;
    }
    while (*pos < argc && strcmp(argv[*pos], "-a") == 0) {
        int rhs;

        ++(*pos);
        rhs = blt_test_primary(argc, argv, pos);
        if (rhs > 1) {
            return rhs;
        }
        res = (res == 0 && rhs == 0) ? 0 : 1;
    }
    return res;
}

static __attribute__((noinline)) int blt_test(int argc, char **argv)
{
    int end = argc;
    int pos = 1;
    int res;

    if (strcmp(argv[0], "[") == 0) {
        if (argc < 2 || strcmp(argv[argc - 1], "]") != 0) {
            (void)fprintf(stderr, "sh: [: missing ']'\n");
            return 2;
        }
        --end;
    }
    if (pos >= end) {
        return 1;
    }
    res = blt_test_and(end, argv, &pos);
    if (res > 1) {
        return res;
    }
    while (pos < end && strcmp(argv[pos], "-o") == 0) {
        int rhs;

        ++pos;
        rhs = blt_test_and(end, argv, &pos);
        if (rhs > 1) {
            return rhs;
        }
        res = (res == 0 || rhs == 0) ? 0 : 1;
    }
    if (pos != end) {
        (void)fprintf(stderr, "sh: %s: unexpected operand '%s'\n", argv[0], argv[pos]);
        return 2;
    }
    return res;
}

static __attribute__((noinline)) int blt_cd(struct psh_shell *sh, int argc, char **argv)
{
    const char *target = NULL;
    bool print_dir = false;
    char *old_cwd;
    char *new_cwd;

    if (argc < 2) {
        target = psh_var_get(sh, "HOME");
        if (target == NULL || target[0] == '\0') {
            target = "/";
        }
    } else if (strcmp(argv[1], "-") == 0) {
        target = psh_var_get(sh, "OLDPWD");
        if (target == NULL || target[0] == '\0') {
            (void)fprintf(stderr, "sh: cd: OLDPWD not set\n");
            return 1;
        }
        print_dir = true;
    } else {
        target = argv[1];
    }
    old_cwd = (char *)malloc(PATH_MAX);
    new_cwd = (char *)malloc(PATH_MAX);
    if (old_cwd != NULL && getcwd(old_cwd, PATH_MAX) == NULL) {
        old_cwd[0] = '\0';
    }
    if (chdir(target) != 0) {
        (void)fprintf(stderr, "sh: cd: %s: %s\n", target, strerror(errno));
        free(old_cwd);
        free(new_cwd);
        return 1;
    }
    if (old_cwd != NULL && old_cwd[0] != '\0') {
        (void)psh_var_set(sh, "OLDPWD", old_cwd, false);
    }
    if (new_cwd != NULL && getcwd(new_cwd, PATH_MAX) != NULL) {
        (void)psh_var_set(sh, "PWD", new_cwd, false);
        if (print_dir) {
            (void)printf("%s\n", new_cwd);
        }
    }
    free(old_cwd);
    free(new_cwd);
    return 0;
}

static __attribute__((noinline)) int blt_pwd(void)
{
    char *cwd = (char *)malloc(PATH_MAX);

    if (cwd == NULL || getcwd(cwd, PATH_MAX) == NULL) {
        free(cwd);
        return 1;
    }
    (void)printf("%s\n", cwd);
    free(cwd);
    return fflush(stdout) == 0 ? 0 : 1;
}

static __attribute__((noinline)) int blt_echo(int argc, char **argv)
{
    int i = 1;
    bool nl = true;

    if (argc > 1 && strcmp(argv[1], "-n") == 0) {
        nl = false;
        i = 2;
    }
    for (; i < argc; ++i) {
        if (i > (nl ? 1 : 2)) {
            if (putchar(' ') == EOF) {
                return 1;
            }
        }
        if (fputs(argv[i], stdout) == EOF) {
            return 1;
        }
    }
    if (nl && putchar('\n') == EOF) {
        return 1;
    }
    return fflush(stdout) == 0 ? 0 : 1;
}

static __attribute__((noinline)) int blt_export(struct psh_shell *sh, int argc, char **argv)
{
    int rc = 0;

    if (argc == 1) {
        for (size_t i = 0; i < sh->var_count; ++i) {
            if (sh->vars[i].exported && sh->vars[i].value != NULL) {
                (void)printf("export %s=%s\n", sh->vars[i].name, sh->vars[i].value);
            }
        }
        return 0;
    }
    for (int i = 1; i < argc; ++i) {
        const char *eq = strchr(argv[i], '=');

        if (eq != NULL) {
            size_t nlen = (size_t)(eq - argv[i]);
            char *name = (char *)malloc(nlen + 1U);

            if (name == NULL) {
                return 1;
            }
            memcpy(name, argv[i], nlen);
            name[nlen] = '\0';
            if (!psh_var_set(sh, name, eq + 1, true)) {
                if (!psh_var_is_readonly(sh, name)) {
                    (void)fprintf(stderr, "sh: export: %s: bad variable name\n", name);
                }
                rc = 1;
            }
            free(name);
        } else if (!psh_var_export(sh, argv[i])) {
            (void)fprintf(stderr, "sh: export: %s: bad variable name\n", argv[i]);
            rc = 1;
        }
    }
    return rc;
}

static __attribute__((noinline)) int blt_set(struct psh_shell *sh, int argc, char **argv)
{
    int i = 1;
    bool set_pos = false;

    if (argc == 1) {
        for (size_t k = 0; k < sh->var_count; ++k) {
            if (sh->vars[k].value != NULL) {
                (void)printf("%s=%s\n", sh->vars[k].name, sh->vars[k].value);
            }
        }
        return 0;
    }
    while (i < argc) {
        const char *a = argv[i];

        if (strcmp(a, "--") == 0) {
            ++i;
            set_pos = true;
            break;
        }
        if ((a[0] == '-' || a[0] == '+') && a[1] != '\0') {
            bool on = (a[0] == '-');

            for (size_t k = 1; a[k] != '\0'; ++k) {
                if (a[k] == 'e') sh->opt_errexit = on;
                else if (a[k] == 'u') sh->opt_nounset = on;
                else if (a[k] == 'x') sh->opt_xtrace = on;
                else {
                    (void)fprintf(stderr, "sh: set: unknown option -%c\n", a[k]);
                    return 2;
                }
            }
            ++i;
            continue;
        }
        set_pos = true;
        break;
    }
    if (set_pos) {
        psh_set_positional(sh, argv + i, argc - i);
    }
    return 0;
}

static ssize_t blt_read_char_eintr(struct psh_shell *sh, char *ch_out)
{
    if (sh != NULL && sh->interactive && sh->tty_rx_pos < sh->tty_rx_len && isatty(STDIN_FILENO)) {
        uint8_t b = sh->tty_rx_buf[sh->tty_rx_pos++];

        *ch_out = (char)(b == '\r' ? '\n' : b);
        return 1;
    }
    for (;;) {
        ssize_t n = read(STDIN_FILENO, ch_out, 1);

        if (n < 0 && errno == EINTR) {
            continue;
        }
        return n;
    }
}

static bool blt_is_ifs_ws(char c, const char *ifs)
{
    return (c == ' ' || c == '\t' || c == '\n') && strchr(ifs, (unsigned char)c) != NULL;
}

static __attribute__((noinline)) int blt_read(struct psh_shell *sh, int argc, char **argv)
{
    int argi = 1;
    bool raw_mode = false;
    char *line = NULL;
    size_t len = 0;
    size_t cap = 0;
    bool eof_hit = false;

    if (argi < argc && strcmp(argv[argi], "-r") == 0) {
        raw_mode = true;
        ++argi;
    }
    for (;;) {
        char ch = 0;
        ssize_t n = blt_read_char_eintr(sh, &ch);

        if (n <= 0) {
            eof_hit = true;
            break;
        }
        if (ch == '\n') {
            break;
        }
        if (!raw_mode && ch == '\\') {
            char next = 0;
            ssize_t n2 = blt_read_char_eintr(sh, &next);

            if (n2 <= 0) {
                eof_hit = true;
                break;
            }
            if (next == '\n') {
                continue;
            }
            ch = next;
        }
        if (len + 1U >= cap) {
            size_t ncap = cap == 0 ? 64U : cap * 2U;
            char *grown = (char *)realloc(line, ncap);

            if (grown == NULL) {
                free(line);
                return 1;
            }
            line = grown;
            cap = ncap;
        }
        line[len++] = ch;
    }
    if (line == NULL) {
        line = (char *)calloc(1, 1);
        if (line == NULL) {
            return 1;
        }
    } else {
        line[len] = '\0';
    }
    if (argi >= argc) {
        (void)psh_var_set(sh, "REPLY", line, false);
    } else {
        const char *ifs = psh_var_get(sh, "IFS");
        const char *p = line;

        if (ifs == NULL) {
            ifs = " \t\n";
        }
        for (int k = argi; k < argc; ++k) {
            while (*p != '\0' && blt_is_ifs_ws(*p, ifs)) {
                ++p;
            }
            if (k + 1 == argc) {
                size_t rlen = strlen(p);

                while (rlen > 0 && blt_is_ifs_ws(p[rlen - 1], ifs)) {
                    --rlen;
                }
                {
                    char *val = strndup(p, rlen);

                    if (val != NULL) {
                        (void)psh_var_set(sh, argv[k], val, false);
                        free(val);
                    }
                }
            } else {
                const char *start = p;

                while (*p != '\0' && strchr(ifs, (unsigned char)*p) == NULL) {
                    ++p;
                }
                {
                    char *val = strndup(start, (size_t)(p - start));

                    if (val != NULL) {
                        (void)psh_var_set(sh, argv[k], val, false);
                        free(val);
                    }
                }
                while (*p != '\0' && blt_is_ifs_ws(*p, ifs)) {
                    ++p;
                }
                if (*p != '\0' && strchr(ifs, (unsigned char)*p) != NULL && !blt_is_ifs_ws(*p, ifs)) {
                    ++p;
                }
            }
        }
    }
    free(line);
    return eof_hit ? 1 : 0;
}

static __attribute__((noinline)) int blt_dot(struct psh_shell *sh, int argc, char **argv)
{
    int fd;
    struct stat st;
    char *buf;
    int rc;

    if (argc < 2) {
        return 1;
    }
    fd = open(argv[1], O_RDONLY);
    if (fd < 0) {
        (void)fprintf(stderr, "sh: .: %s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
        (void)close(fd);
        (void)fprintf(stderr, "sh: .: %s: Is a directory\n", argv[1]);
        return 1;
    }
    buf = psh_read_fd_all(fd);
    (void)close(fd);
    if (buf == NULL) {
        return 1;
    }
    ++sh->dot_depth;
    rc = psh_eval_string(sh, buf);
    --sh->dot_depth;
    if (sh->return_requested) {
        rc = sh->return_code;
        sh->return_requested = false;
    }
    free(buf);
    return rc;
}

static __attribute__((noinline)) int blt_kill(struct psh_shell *sh, int argc, char **argv)
{
    int sig = SIGTERM;
    int i = 1;
    int rc = 0;

    if (argc < 2) {
        return 1;
    }
    if (strcmp(argv[i], "--") == 0) {
        ++i;
    } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
        sig = psh_parse_signal_spec(argv[i + 1]);
        i += 2;
        if (i < argc && strcmp(argv[i], "--") == 0) {
            ++i;
        }
    } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
        sig = psh_parse_signal_spec(argv[i] + 1);
        ++i;
    }
    if (sig < 0) {
        (void)fprintf(stderr, "sh: kill: invalid signal\n");
        return 1;
    }
    if (i >= argc) {
        (void)fprintf(stderr, "sh: kill: missing pid\n");
        return 1;
    }
    for (; i < argc; ++i) {
        pid_t target;

        if (argv[i][0] == '%') {
            struct psh_job *j = psh_job_find(sh, argv[i]);

            if (j == NULL) {
                rc = 1;
                continue;
            }
            target = -j->pgid;
        } else {
            long v = 0;

            if (!blt_parse_long(argv[i], &v)) {
                rc = 1;
                continue;
            }
            target = (pid_t)v;
        }
        if (kill(target, sig) != 0) {
            (void)fprintf(stderr, "sh: kill: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

static __attribute__((noinline)) int blt_fg_bg(struct psh_shell *sh, int argc, char **argv, bool foreground)
{
    struct psh_job *j = psh_job_find(sh, argc > 1 ? argv[1] : NULL);

    if (j == NULL) {
        (void)fprintf(stderr, "sh: %s: no such job\n", argv[0]);
        return 1;
    }
    if (j->done) {
        int st = j->status;

        free(j->command);
        memset(j, 0, sizeof(*j));
        return st;
    }
    j->stopped = false;
    if (foreground) {
        pid_t pgid = j->pgid;
        pid_t pid = j->pid;
        char *cmd = j->command != NULL ? strdup(j->command) : NULL;
        int rc;

        free(j->command);
        memset(j, 0, sizeof(*j));
        if (sh->interactive && isatty(STDIN_FILENO) && pgid > 0) {
            (void)tcsetpgrp(STDIN_FILENO, pgid);
        }
        (void)killpg(pgid, SIGCONT);
        rc = psh_job_wait_foreground(sh, pgid, pid, cmd);
        free(cmd);
        return rc;
    }
    (void)killpg(j->pgid, SIGCONT);
    return 0;
}

static __attribute__((noinline)) int blt_wait(struct psh_shell *sh, int argc, char **argv)
{
    int rc = 0;

    if (argc == 1) {
        for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
            if (sh->jobs[i].active && !sh->jobs[i].stopped) {
                (void)psh_job_wait_pid(sh, sh->jobs[i].pid);
            }
        }
        return 0;
    }
    for (int i = 1; i < argc; ++i) {
        pid_t target;

        if (argv[i][0] == '%') {
            struct psh_job *j = psh_job_find(sh, argv[i]);

            if (j == NULL) {
                rc = 127;
                continue;
            }
            target = j->pid;
        } else {
            long v = 0;

            if (!blt_parse_long(argv[i], &v) || v <= 0) {
                rc = 127;
                continue;
            }
            target = (pid_t)v;
        }
        rc = psh_job_wait_pid(sh, target);
    }
    return rc;
}

static __attribute__((noinline)) int blt_trap(struct psh_shell *sh, int argc, char **argv)
{
    int i = 1;

    if (i < argc && strcmp(argv[i], "--") == 0) {
        ++i;
    }
    if (i >= argc) {
        for (int s = 0; s < NSIG; ++s) {
            if (sh->traps[s] != NULL) {
                (void)printf("trap -- '%s' %d\n", sh->traps[s], s);
            }
        }
        return 0;
    }
    if (i + 1 == argc) {
        return psh_trap_set(sh, argv[i], "-");
    }
    {
        const char *action = argv[i++];
        int rc = 0;

        for (; i < argc; ++i) {
            if (psh_trap_set(sh, argv[i], action) != 0) {
                rc = 1;
            }
        }
        return rc;
    }
}

static __attribute__((noinline)) int blt_readonly(struct psh_shell *sh, int argc, char **argv)
{
    int rc = 0;
    int i = 1;

    if (i < argc && strcmp(argv[i], "-p") == 0) {
        ++i;
    }
    if (i >= argc) {
        for (size_t k = 0; k < sh->var_count; ++k) {
            if (sh->vars[k].readonly) {
                if (sh->vars[k].value != NULL) {
                    (void)printf("readonly %s=%s\n", sh->vars[k].name, sh->vars[k].value);
                } else {
                    (void)printf("readonly %s\n", sh->vars[k].name);
                }
            }
        }
        return fflush(stdout) == 0 ? 0 : 1;
    }
    for (; i < argc; ++i) {
        const char *eq = strchr(argv[i], '=');

        if (eq != NULL) {
            size_t nlen = (size_t)(eq - argv[i]);
            char *name = (char *)malloc(nlen + 1U);

            if (name == NULL) {
                return 1;
            }
            memcpy(name, argv[i], nlen);
            name[nlen] = '\0';
            if (!psh_var_set(sh, name, eq + 1, false) || !psh_var_readonly(sh, name)) {
                rc = 1;
            }
            free(name);
        } else if (!psh_var_readonly(sh, argv[i])) {
            (void)fprintf(stderr, "sh: readonly: %s: bad variable name\n", argv[i]);
            rc = 1;
        }
    }
    return rc;
}

static bool blt_is_reserved_word(const char *name)
{
    static const char *const kws[] = {
        "if", "then", "elif", "else", "fi", "while", "until", "do", "done",
        "for", "case", "esac", "in", "{", "}", "!",
    };

    for (size_t i = 0; i < sizeof(kws) / sizeof(kws[0]); ++i) {
        if (strcmp(name, kws[i]) == 0) {
            return true;
        }
    }
    return false;
}

static __attribute__((noinline)) int blt_command(struct psh_shell *sh, int argc, char **argv)
{
    bool describe = false;
    bool default_path = false;
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "-V") == 0) {
            describe = true;
            ++i;
        } else if (strcmp(argv[i], "-p") == 0) {
            default_path = true;
            ++i;
        } else {
            (void)fprintf(stderr, "sh: command: unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (i >= argc) {
        return 0;
    }
    if (describe) {
        const char *name = argv[i];
        const char *aval = psh_alias_get(sh, name);
        char *resolved;

        if (aval != NULL) {
            (void)printf("alias %s='", name);
            for (const char *s = aval; *s != '\0'; ++s) {
                if (*s == '\'') (void)fputs("'\\''", stdout);
                else (void)putchar(*s);
            }
            (void)puts("'");
            return fflush(stdout) == 0 ? 0 : 1;
        }
        if (blt_is_reserved_word(name) || psh_is_builtin(name) || psh_func_get(sh, name) != NULL) {
            (void)printf("%s\n", name);
            return fflush(stdout) == 0 ? 0 : 1;
        }
        resolved = psh_find_in_path(sh, name, default_path);
        if (resolved != NULL) {
            (void)printf("%s\n", resolved);
            free(resolved);
            return fflush(stdout) == 0 ? 0 : 1;
        }
        return 127;
    }
    if (psh_is_builtin(argv[i])) {
        return psh_run_builtin(sh, argc - i, argv + i);
    }
    return psh_exec_external_cmd(sh, argc - i, argv + i, default_path);
}

static void blt_print_clock(clock_t ticks, long clk_tck)
{
    int64_t total_ms;
    int64_t mins;
    int64_t secs;
    int64_t ms;

    if (clk_tck <= 0) {
        clk_tck = 100;
    }
    total_ms = ((int64_t)ticks * 1000) / (int64_t)clk_tck;
    if (total_ms < 0) {
        total_ms = 0;
    }
    mins = total_ms / 60000;
    secs = (total_ms % 60000) / 1000;
    ms = total_ms % 1000;
    (void)printf("%ldm%ld.%03lds", (long)mins, (long)secs, (long)ms);
}

static int blt_times(void)
{
    struct tms t;
    long clk = sysconf(_SC_CLK_TCK);

    memset(&t, 0, sizeof(t));
    (void)times(&t);
    blt_print_clock(t.tms_utime, clk);
    (void)putchar(' ');
    blt_print_clock(t.tms_stime, clk);
    (void)putchar('\n');
    blt_print_clock(t.tms_cutime, clk);
    (void)putchar(' ');
    blt_print_clock(t.tms_cstime, clk);
    (void)putchar('\n');
    return fflush(stdout) == 0 ? 0 : 1;
}

static int blt_type(struct psh_shell *sh, int argc, char **argv)
{
    int i = 1;
    int rc = 0;

    if (i < argc && strcmp(argv[i], "--") == 0) {
        ++i;
    }
    for (; i < argc; ++i) {
        const char *name = argv[i];
        char *resolved;

        if (psh_alias_get(sh, name) != NULL) {
            (void)printf("%s is an alias for %s\n", name, psh_alias_get(sh, name));
        } else if (blt_is_reserved_word(name)) {
            (void)printf("%s is a shell keyword\n", name);
        } else if (psh_is_special_builtin(name)) {
            (void)printf("%s is a special shell builtin\n", name);
        } else if (psh_func_get(sh, name) != NULL) {
            (void)printf("%s is a function\n", name);
        } else if (psh_is_builtin(name)) {
            (void)printf("%s is a shell builtin\n", name);
        } else if ((resolved = psh_find_in_path(sh, name, false)) != NULL) {
            (void)printf("%s is %s\n", name, resolved);
            free(resolved);
        } else {
            (void)fprintf(stderr, "sh: type: %s: not found\n", name);
            rc = 1;
        }
    }
    return fflush(stdout) == 0 ? rc : 1;
}

static int blt_hash(struct psh_shell *sh, int argc, char **argv)
{
    int i = 1;
    int rc = 0;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "-r") == 0) {
            ++i;
        } else {
            (void)fprintf(stderr, "sh: hash: unknown option %s\n", argv[i]);
            return 2;
        }
    }
    for (; i < argc; ++i) {
        if (!psh_is_builtin(argv[i]) && psh_func_get(sh, argv[i]) == NULL) {
            char *resolved = psh_find_in_path(sh, argv[i], false);

            if (resolved == NULL) {
                (void)fprintf(stderr, "sh: hash: %s: not found\n", argv[i]);
                rc = 1;
            } else {
                free(resolved);
            }
        }
    }
    return rc;
}

static int blt_getopts(struct psh_shell *sh, int argc, char **argv)
{
    const char *optstr;
    const char *varname;
    char *const *args;
    int n_args;
    const char *optind_s;
    long optind_val = 1;
    bool silent;
    char ch_buf[2] = {0, 0};
    char num_buf[32];

    if (argc < 3) {
        (void)fprintf(stderr, "sh: getopts: usage: getopts optstring name [arg...]\n");
        return 2;
    }
    optstr = argv[1];
    varname = argv[2];
    if (!psh_is_valid_name(varname, strlen(varname)) || psh_var_is_readonly(sh, varname)) {
        (void)fprintf(stderr, "sh: getopts: invalid or readonly variable %s\n", varname);
        return 2;
    }
    if (argc > 3) {
        args = argv + 3;
        n_args = argc - 3;
    } else {
        args = sh->pos_argv;
        n_args = sh->pos_argc;
    }
    optind_s = psh_var_get(sh, "OPTIND");
    if (optind_s == NULL || !blt_parse_long(optind_s, &optind_val) || optind_val < 1) {
        optind_val = 1;
        sh->getopts_char_off = 0;
    } else if (optind_val != sh->getopts_last_ind) {
        sh->getopts_char_off = 0;
    }
    if (optind_val - 1 >= n_args) {
        (void)psh_var_set(sh, varname, "?", false);
        (void)psh_var_unset(sh, "OPTARG");
        sh->getopts_char_off = 0;
        sh->getopts_last_ind = optind_val;
        return 1;
    }
    {
        const char *cur = args[optind_val - 1];
        size_t cur_len = strlen(cur);
        const char *scan;
        const char *found = NULL;
        char c;

        if (sh->getopts_char_off >= cur_len) {
            sh->getopts_char_off = 0;
        }
        if (sh->getopts_char_off == 0) {
            if (cur[0] != '-' || cur[1] == '\0') {
                (void)psh_var_set(sh, varname, "?", false);
                (void)psh_var_unset(sh, "OPTARG");
                sh->getopts_last_ind = optind_val;
                return 1;
            }
            if (strcmp(cur, "--") == 0) {
                ++optind_val;
                (void)snprintf(num_buf, sizeof(num_buf), "%ld", optind_val);
                sh->in_getopts = true;
                (void)psh_var_set(sh, "OPTIND", num_buf, false);
                sh->in_getopts = false;
                (void)psh_var_set(sh, varname, "?", false);
                (void)psh_var_unset(sh, "OPTARG");
                sh->getopts_char_off = 0;
                sh->getopts_last_ind = optind_val;
                return 1;
            }
            sh->getopts_char_off = 1U;
        }
        c = cur[sh->getopts_char_off];
        silent = (optstr[0] == ':');
        scan = silent ? optstr + 1 : optstr;
        for (const char *p = scan; *p != '\0'; ++p) {
            if (*p != ':' && *p == c) {
                found = p;
                break;
            }
        }
        if (found == NULL) {
            ++sh->getopts_char_off;
            if (sh->getopts_char_off >= cur_len || cur[sh->getopts_char_off] == '\0') {
                ++optind_val;
                sh->getopts_char_off = 0;
            }
            (void)snprintf(num_buf, sizeof(num_buf), "%ld", optind_val);
            sh->in_getopts = true;
            (void)psh_var_set(sh, "OPTIND", num_buf, false);
            sh->in_getopts = false;
            sh->getopts_last_ind = optind_val;
            if (!psh_var_set(sh, varname, "?", false)) return 2;
            if (silent) {
                ch_buf[0] = c;
                (void)psh_var_set(sh, "OPTARG", ch_buf, false);
            } else {
                (void)psh_var_unset(sh, "OPTARG");
                (void)fprintf(stderr, "sh: illegal option -- %c\n", c);
            }
            return 0;
        }
        if (found[1] == ':') {
            if (cur[sh->getopts_char_off + 1U] != '\0') {
                const char *optarg_val = cur + sh->getopts_char_off + 1U;

                ++optind_val;
                sh->getopts_char_off = 0;
                (void)snprintf(num_buf, sizeof(num_buf), "%ld", optind_val);
                sh->in_getopts = true;
                (void)psh_var_set(sh, "OPTIND", num_buf, false);
                sh->in_getopts = false;
                sh->getopts_last_ind = optind_val;
                ch_buf[0] = c;
                if (!psh_var_set(sh, varname, ch_buf, false)) return 2;
                (void)psh_var_set(sh, "OPTARG", optarg_val, false);
                return 0;
            }
            if (optind_val < n_args) {
                const char *optarg_val = args[optind_val];

                optind_val += 2;
                sh->getopts_char_off = 0;
                (void)snprintf(num_buf, sizeof(num_buf), "%ld", optind_val);
                sh->in_getopts = true;
                (void)psh_var_set(sh, "OPTIND", num_buf, false);
                sh->in_getopts = false;
                sh->getopts_last_ind = optind_val;
                ch_buf[0] = c;
                if (!psh_var_set(sh, varname, ch_buf, false)) return 2;
                (void)psh_var_set(sh, "OPTARG", optarg_val, false);
                return 0;
            }
            ++optind_val;
            sh->getopts_char_off = 0;
            (void)snprintf(num_buf, sizeof(num_buf), "%ld", optind_val);
            sh->in_getopts = true;
            (void)psh_var_set(sh, "OPTIND", num_buf, false);
            sh->in_getopts = false;
            sh->getopts_last_ind = optind_val;
            if (silent) {
                ch_buf[0] = c;
                if (!psh_var_set(sh, varname, ":", false)) return 2;
                (void)psh_var_set(sh, "OPTARG", ch_buf, false);
            } else {
                if (!psh_var_set(sh, varname, "?", false)) return 2;
                (void)psh_var_unset(sh, "OPTARG");
                (void)fprintf(stderr, "sh: option requires an argument -- %c\n", c);
            }
            return 0;
        }
        ++sh->getopts_char_off;
        if (sh->getopts_char_off >= cur_len || cur[sh->getopts_char_off] == '\0') {
            ++optind_val;
            sh->getopts_char_off = 0;
        }
        (void)snprintf(num_buf, sizeof(num_buf), "%ld", optind_val);
        sh->in_getopts = true;
        (void)psh_var_set(sh, "OPTIND", num_buf, false);
        sh->in_getopts = false;
        sh->getopts_last_ind = optind_val;
        ch_buf[0] = c;
        if (!psh_var_set(sh, varname, ch_buf, false)) return 2;
        (void)psh_var_unset(sh, "OPTARG");
        return 0;
    }
}

static void blt_print_alias(const char *name, const char *val)
{
    (void)printf("%s='", name);
    for (const char *s = val; *s != '\0'; ++s) {
        if (*s == '\'') (void)fputs("'\\''", stdout);
        else (void)putchar(*s);
    }
    (void)puts("'");
}

static int blt_alias(struct psh_shell *sh, int argc, char **argv)
{
    int i = 1;
    int rc = 0;

    if (i < argc && strcmp(argv[i], "--") == 0) {
        ++i;
    }
    if (i >= argc) {
        for (size_t k = 0; k < sh->alias_count; ++k) {
            blt_print_alias(sh->aliases[k].name, sh->aliases[k].value);
        }
        return fflush(stdout) == 0 ? 0 : 1;
    }
    for (; i < argc; ++i) {
        const char *eq = strchr(argv[i], '=');

        if (eq != NULL) {
            size_t nlen = (size_t)(eq - argv[i]);
            char *nm = (char *)malloc(nlen + 1U);

            if (nm == NULL) {
                return 1;
            }
            memcpy(nm, argv[i], nlen);
            nm[nlen] = '\0';
            if (!psh_alias_set(sh, nm, eq + 1)) {
                rc = 1;
            }
            free(nm);
        } else {
            const char *val = psh_alias_get(sh, argv[i]);

            if (val == NULL) {
                (void)fprintf(stderr, "sh: alias: %s: not found\n", argv[i]);
                rc = 1;
            } else {
                blt_print_alias(argv[i], val);
            }
        }
    }
    return fflush(stdout) == 0 ? rc : 1;
}

static int blt_unalias(struct psh_shell *sh, int argc, char **argv)
{
    int i = 1;
    int rc = 0;

    if (argc < 2) {
        (void)fprintf(stderr, "sh: unalias: usage: unalias [-a] name...\n");
        return 2;
    }
    if (strcmp(argv[1], "-a") == 0) {
        psh_alias_clear(sh);
        return 0;
    }
    if (strcmp(argv[1], "--") == 0) {
        i = 2;
    }
    for (; i < argc; ++i) {
        if (!psh_alias_unset(sh, argv[i])) {
            (void)fprintf(stderr, "sh: unalias: %s: not found\n", argv[i]);
            rc = 1;
        }
    }
    return rc;
}

struct blt_ulimit_spec {
    char flag;
    int resource;
    uint64_t scale;
    const char *desc;
    const char *units;
};

static const struct blt_ulimit_spec blt_ulimit_specs[] = {
    {'t', RLIMIT_CPU,    1U,    "cpu time",       "seconds"},
    {'f', RLIMIT_FSIZE,  512U,  "file size",      "blocks"},
    {'d', RLIMIT_DATA,   1024U, "data seg size",  "kbytes"},
    {'s', RLIMIT_STACK,  1024U, "stack size",     "kbytes"},
    {'c', RLIMIT_CORE,   512U,  "core file size", "blocks"},
    {'v', RLIMIT_AS,     1024U, "virtual memory", "kbytes"},
    {'n', RLIMIT_NOFILE, 1U,    "open files",     "descriptors"},
};

static const struct blt_ulimit_spec *blt_find_ulimit_spec(char flag)
{
    for (size_t i = 0; i < sizeof(blt_ulimit_specs) / sizeof(blt_ulimit_specs[0]); ++i) {
        if (blt_ulimit_specs[i].flag == flag) {
            return &blt_ulimit_specs[i];
        }
    }
    return NULL;
}

static void blt_print_ulimit_val(rlim_t val, uint64_t scale)
{
    if (val == RLIM_INFINITY) {
        (void)fputs("unlimited", stdout);
    } else {
        (void)printf("%llu", (unsigned long long)((uint64_t)val / scale));
    }
}

static __attribute__((noinline)) int blt_ulimit(int argc, char **argv)
{
    bool want_hard = false;
    bool want_soft = false;
    bool show_all = false;
    char res_flag = 'f';
    int i = 1;

    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'H') {
                want_hard = true;
            } else if (*p == 'S') {
                want_soft = true;
            } else if (*p == 'a') {
                show_all = true;
            } else if (blt_find_ulimit_spec(*p) != NULL) {
                res_flag = *p;
                show_all = false;
            } else {
                (void)fprintf(stderr, "sh: ulimit: invalid option -%c\n", *p);
                return 2;
            }
        }
        ++i;
    }
    if (show_all) {
        if (i < argc) {
            (void)fprintf(stderr, "sh: ulimit: -a does not accept a limit operand\n");
            return 2;
        }
        for (size_t k = 0; k < sizeof(blt_ulimit_specs) / sizeof(blt_ulimit_specs[0]); ++k) {
            const struct blt_ulimit_spec *sp = &blt_ulimit_specs[k];
            struct rlimit rl;

            if (getrlimit(sp->resource, &rl) != 0) {
                (void)fprintf(stderr, "sh: ulimit: %s: %s\n", sp->desc, strerror(errno));
                return 1;
            }
            (void)printf("%-16s (%s, -%c) ", sp->desc, sp->units, sp->flag);
            blt_print_ulimit_val((want_hard && !want_soft) ? rl.rlim_max : rl.rlim_cur, sp->scale);
            (void)putchar('\n');
        }
        return fflush(stdout) == 0 ? 0 : 1;
    }
    if (i + 1 < argc) {
        (void)fprintf(stderr, "sh: ulimit: too many arguments\n");
        return 2;
    }
    {
        const struct blt_ulimit_spec *sp = blt_find_ulimit_spec(res_flag);
        struct rlimit rl;

        if (sp == NULL || getrlimit(sp->resource, &rl) != 0) {
            (void)fprintf(stderr, "sh: ulimit: %s\n", strerror(errno));
            return 1;
        }
        if (i >= argc) {
            blt_print_ulimit_val((want_hard && !want_soft) ? rl.rlim_max : rl.rlim_cur, sp->scale);
            (void)putchar('\n');
            return fflush(stdout) == 0 ? 0 : 1;
        }
        {
            const char *arg = argv[i];
            rlim_t val = 0;

            if (strcmp(arg, "unlimited") == 0) {
                val = RLIM_INFINITY;
            } else if (strcmp(arg, "soft") == 0) {
                val = rl.rlim_cur;
            } else if (strcmp(arg, "hard") == 0) {
                val = rl.rlim_max;
            } else {
                char *end = NULL;
                unsigned long long raw;

                if (!isdigit((unsigned char)arg[0])) {
                    (void)fprintf(stderr, "sh: ulimit: invalid limit: %s\n", arg);
                    return 2;
                }
                errno = 0;
                raw = strtoull(arg, &end, 10);
                if (end == arg || *end != '\0') {
                    (void)fprintf(stderr, "sh: ulimit: invalid limit: %s\n", arg);
                    return 2;
                }
                if (errno != 0
                    || (uint64_t)raw > ((uint64_t)RLIM_INFINITY - 1U) / sp->scale) {
                    (void)fprintf(stderr, "sh: ulimit: limit out of range: %s\n", arg);
                    return 1;
                }
                val = (rlim_t)((uint64_t)raw * sp->scale);
            }
            if (!want_hard && !want_soft) {
                rl.rlim_cur = val;
                rl.rlim_max = val;
            } else {
                if (want_hard) {
                    rl.rlim_max = val;
                    if (!want_soft && rl.rlim_cur > rl.rlim_max) {
                        rl.rlim_cur = rl.rlim_max;
                    }
                }
                if (want_soft) {
                    rl.rlim_cur = val;
                }
            }
            if (setrlimit(sp->resource, &rl) != 0) {
                (void)fprintf(stderr, "sh: ulimit: cannot modify limit: %s\n", strerror(errno));
                return 1;
            }
            return 0;
        }
    }
}

bool psh_is_special_builtin(const char *name)
{
    static const char *const names[] = {
        ":", ".", "break", "continue", "eval", "exec", "exit",
        "export", "readonly", "return", "set", "shift", "times", "trap", "unset",
    };

    if (name == NULL) {
        return false;
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (strcmp(name, names[i]) == 0) {
            return true;
        }
    }
    return false;
}

bool psh_is_builtin(const char *name)
{
    static const char *const names[] = {
        ":", "true", "false", "exit", "return", "cd", "pwd", "echo", "export",
        "readonly", "unset", "set", "shift", "break", "continue", "umask",
        "eval", ".", "exec", "command", "test", "[", "read", "kill", "jobs",
        "fg", "bg", "wait", "trap", "getopts", "times", "type", "hash",
        "alias", "unalias", "history", "fc", "ulimit",
    };

    if (name == NULL) {
        return false;
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (strcmp(name, names[i]) == 0) {
            return true;
        }
    }
    return false;
}

int psh_run_builtin(struct psh_shell *sh, int argc, char **argv)
{
    const char *cmd = argv[0];

    if (strcmp(cmd, ":") == 0 || strcmp(cmd, "true") == 0) return 0;
    if (strcmp(cmd, "false") == 0) return 1;
    if (strcmp(cmd, "exit") == 0) {
        long code = sh->last_status;

        if (argc > 1 && !blt_parse_long(argv[1], &code)) {
            code = 2;
        }
        sh->exit_requested = true;
        sh->exit_code = (int)(code & 0xff);
        return sh->exit_code;
    }
    if (strcmp(cmd, "return") == 0) {
        long code = sh->last_status;

        if (argc > 1 && !blt_parse_long(argv[1], &code)) {
            code = 2;
        }
        if (sh->func_depth > 0 || sh->dot_depth > 0) {
            sh->return_requested = true;
            sh->return_code = (int)(code & 0xff);
        } else {
            sh->exit_requested = true;
            sh->exit_code = (int)(code & 0xff);
        }
        return (int)(code & 0xff);
    }
    if (strcmp(cmd, "cd") == 0) return blt_cd(sh, argc, argv);
    if (strcmp(cmd, "pwd") == 0) return blt_pwd();
    if (strcmp(cmd, "echo") == 0) return blt_echo(argc, argv);
    if (strcmp(cmd, "export") == 0) return blt_export(sh, argc, argv);
    if (strcmp(cmd, "readonly") == 0) return blt_readonly(sh, argc, argv);
    if (strcmp(cmd, "unset") == 0) {
        bool unset_func = false;
        int i = 1;
        int rc = 0;

        while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
            if (strcmp(argv[i], "--") == 0) {
                ++i;
                break;
            }
            if (strcmp(argv[i], "-f") == 0) {
                unset_func = true;
                ++i;
            } else if (strcmp(argv[i], "-v") == 0) {
                unset_func = false;
                ++i;
            } else {
                (void)fprintf(stderr, "sh: unset: unknown option %s\n", argv[i]);
                return 2;
            }
        }
        for (; i < argc; ++i) {
            if (unset_func) {
                if (!psh_func_unset(sh, argv[i])) rc = 1;
            } else {
                if (!psh_var_unset(sh, argv[i])) rc = 1;
            }
        }
        return rc;
    }
    if (strcmp(cmd, "command") == 0) return blt_command(sh, argc, argv);
    if (strcmp(cmd, "getopts") == 0) return blt_getopts(sh, argc, argv);
    if (strcmp(cmd, "times") == 0) return blt_times();
    if (strcmp(cmd, "ulimit") == 0) return blt_ulimit(argc, argv);
    if (strcmp(cmd, "type") == 0) return blt_type(sh, argc, argv);
    if (strcmp(cmd, "hash") == 0) return blt_hash(sh, argc, argv);
    if (strcmp(cmd, "set") == 0) return blt_set(sh, argc, argv);
    if (strcmp(cmd, "shift") == 0) {
        long n = 1;

        if (argc > 1 && (!blt_parse_long(argv[1], &n) || n < 0)) {
            return 1;
        }
        if (n > sh->pos_argc) {
            return 1;
        }
        if (n == 0) {
            return 0;
        }
        psh_set_positional(sh, sh->pos_argv + n, sh->pos_argc - (int)n);
        return 0;
    }
    if (strcmp(cmd, "break") == 0 || strcmp(cmd, "continue") == 0) {
        long n = 1;

        if (argc > 1 && (!blt_parse_long(argv[1], &n) || n < 1)) {
            return 1;
        }
        if (sh->loop_depth > 0) {
            if (cmd[0] == 'b') {
                sh->break_count = (int)(n > sh->loop_depth ? sh->loop_depth : n);
            } else {
                sh->continue_count = (int)(n > sh->loop_depth ? sh->loop_depth : n);
            }
        }
        return 0;
    }
    if (strcmp(cmd, "umask") == 0) {
        if (argc < 2) {
            mode_t cur = umask(0);

            (void)umask(cur);
            (void)printf("%04o\n", (unsigned int)cur);
            return 0;
        }
        {
            char *end = NULL;
            unsigned long m = strtoul(argv[1], &end, 8);

            if (end == argv[1] || *end != '\0' || m > 0777UL) {
                return 1;
            }
            (void)umask((mode_t)m);
            return 0;
        }
    }
    if (strcmp(cmd, "eval") == 0) {
        size_t total = 1U;
        char *joined;
        size_t pos = 0;
        bool has_non_ws = false;
        int rc;

        if (argc < 2) {
            return 0;
        }
        for (int i = 1; i < argc; ++i) {
            total += strlen(argv[i]) + 1U;
        }
        joined = (char *)malloc(total);
        if (joined == NULL) {
            return 1;
        }
        for (int i = 1; i < argc; ++i) {
            size_t len = strlen(argv[i]);

            if (i > 1) {
                joined[pos++] = ' ';
            }
            for (size_t k = 0; k < len; ++k) {
                if (argv[i][k] != ' ' && argv[i][k] != '\t' && argv[i][k] != '\n') {
                    has_non_ws = true;
                }
            }
            memcpy(joined + pos, argv[i], len);
            pos += len;
        }
        joined[pos] = '\0';
        rc = has_non_ws ? psh_eval_string(sh, joined) : 0;
        free(joined);
        return rc;
    }
    if (strcmp(cmd, ".") == 0) return blt_dot(sh, argc, argv);
    if (strcmp(cmd, "exec") == 0) {
        if (argc < 2) {
            return 0;
        }
        {
            char **envp = psh_vars_build_envp(sh, NULL, NULL, 0, 8);
            int rc = psh_exec_file_direct(sh, argc - 1, argv + 1, envp);

            psh_vars_free_envp(envp);
            if (!sh->interactive) {
                sh->exit_requested = true;
                sh->exit_code = rc;
            }
            return rc;
        }
    }
    if (strcmp(cmd, "test") == 0 || strcmp(cmd, "[") == 0) return blt_test(argc, argv);
    if (strcmp(cmd, "read") == 0) return blt_read(sh, argc, argv);
    if (strcmp(cmd, "kill") == 0) return blt_kill(sh, argc, argv);
    if (strcmp(cmd, "jobs") == 0) {
        psh_jobs_reap_nonblocking(sh, false);
        for (size_t i = 0; i < PSH_JOB_CAP; ++i) {
            if (sh->jobs[i].active) {
                const char *st = sh->jobs[i].done ? "Done" : (sh->jobs[i].stopped ? "Stopped" : "Running");

                (void)printf("[%d] %s %s\n", sh->jobs[i].id, st, sh->jobs[i].command != NULL ? sh->jobs[i].command : "");
                if (sh->jobs[i].done) {
                    free(sh->jobs[i].command);
                    memset(&sh->jobs[i], 0, sizeof(sh->jobs[i]));
                }
            }
        }
        return fflush(stdout) == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "fg") == 0) return blt_fg_bg(sh, argc, argv, true);
    if (strcmp(cmd, "bg") == 0) return blt_fg_bg(sh, argc, argv, false);
    if (strcmp(cmd, "history") == 0) return psh_blt_history(sh, argc, argv);
    if (strcmp(cmd, "fc") == 0) return psh_blt_fc(sh, argc, argv);
    if (strcmp(cmd, "wait") == 0) return blt_wait(sh, argc, argv);
    if (strcmp(cmd, "trap") == 0) return blt_trap(sh, argc, argv);
    if (strcmp(cmd, "alias") == 0) return blt_alias(sh, argc, argv);
    if (strcmp(cmd, "unalias") == 0) return blt_unalias(sh, argc, argv);
    return 127;
}

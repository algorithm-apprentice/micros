#define _XOPEN_SOURCE 700

#include "user/posix_dev_utils/du_core.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1; \
        } \
    } while (0)

static bool write_text_file(const char *path, const char *content)
{
    FILE *fp = fopen(path, "w");

    if (fp == NULL) {
        return false;
    }
    size_t len = strlen(content);
    bool ok = (len == 0U || fwrite(content, 1U, len, fp) == len);

    if (fclose(fp) != 0) {
        ok = false;
    }
    return ok;
}

static char *read_text_file(const char *path)
{
    FILE *fp = fopen(path, "r");
    size_t cap = 256U;
    size_t len = 0U;
    char *buf;

    if (fp == NULL) {
        return NULL;
    }
    buf = (char *)malloc(cap);
    if (buf == NULL) {
        (void)fclose(fp);
        return NULL;
    }
    for (;;) {
        if (len + 128U > cap) {
            cap *= 2U;
            char *nb = (char *)realloc(buf, cap);

            if (nb == NULL) {
                free(buf);
                (void)fclose(fp);
                return NULL;
            }
            buf = nb;
        }
        size_t n = fread(buf + len, 1U, cap - len - 1U, fp);

        len += n;
        if (n == 0U) {
            break;
        }
    }
    (void)fclose(fp);
    buf[len] = '\0';
    return buf;
}

static int run_applet_capture(
    int (*fn)(int, char **),
    char **argv,
    int argc,
    const char *stdin_data,
    char *stdout_buf,
    size_t stdout_cap
)
{
    int in_p[2] = {-1, -1};
    int out_p[2] = {-1, -1};
    pid_t pid;
    int st = 0;

    if (stdout_buf != NULL && stdout_cap > 0U) {
        stdout_buf[0] = '\0';
    }
    if (pipe(out_p) != 0) {
        return -1;
    }
    if (stdin_data != NULL && pipe(in_p) != 0) {
        (void)close(out_p[0]);
        (void)close(out_p[1]);
        return -1;
    }
    pid = fork();
    if (pid < 0) {
        (void)close(out_p[0]);
        (void)close(out_p[1]);
        if (in_p[0] >= 0) {
            (void)close(in_p[0]);
            (void)close(in_p[1]);
        }
        return -1;
    }
    if (pid == 0) {
        (void)close(out_p[0]);
        (void)dup2(out_p[1], STDOUT_FILENO);
        (void)close(out_p[1]);
        if (in_p[0] >= 0) {
            (void)close(in_p[1]);
            (void)dup2(in_p[0], STDIN_FILENO);
            (void)close(in_p[0]);
        }
        int rc = fn(argc, argv);
        (void)fflush(stdout);
        (void)fflush(stderr);
        _exit(rc);
    }
    (void)close(out_p[1]);
    if (in_p[0] >= 0) {
        (void)close(in_p[0]);
        size_t slen = strlen(stdin_data);
        size_t off = 0U;

        while (off < slen) {
            ssize_t n = write(in_p[1], stdin_data + off, slen - off);

            if (n <= 0) break;
            off += (size_t)n;
        }
        (void)close(in_p[1]);
    }
    size_t got = 0U;

    for (;;) {
        char tmp[128];
        ssize_t n = read(out_p[0], tmp, sizeof(tmp));

        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        if (stdout_buf != NULL && stdout_cap > 1U && got < stdout_cap - 1U) {
            size_t take = (size_t)n;

            if (got + take > stdout_cap - 1U) {
                take = stdout_cap - 1U - got;
            }
            memcpy(stdout_buf + got, tmp, take);
            got += take;
            stdout_buf[got] = '\0';
        }
    }
    (void)close(out_p[0]);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int test_make_macros_and_rules(const char *dir)
{
    char mf[256];
    char inc[256];
    char out[2048];

    snprintf(mf, sizeof(mf), "%s/Makefile", dir);
    snprintf(inc, sizeof(inc), "%s/extra.mk", dir);
    CHECK(write_text_file(inc, "INC_VAL := from_inc\n"));
    CHECK(write_text_file(
        mf,
        ".PHONY: all check_macros\n"
        "include extra.mk\n"
        "-include does_not_exist.mk\n"
        "A = deferred\n"
        "B := $(A)\n"
        "C ::= $(A)\n"
        "A = updated\n"
        "D ?= default_d\n"
        "A ?= ignored_a\n"
        "LIST = a.c b.c\n"
        "LIST += c.c\n"
        "OBJS = $(LIST:.c=.o)\n"
        "SHVAL != echo shell_ok\n"
        "OVR = from_file\n"
        "all: check_macros\n"
        "check_macros:\n"
        "\t@echo A=$(A) B=$(B) C=$(C) D=$(D) OBJS=$(OBJS) SH=$(SHVAL) INC=$(INC_VAL) OVR=$(OVR) LIT='$$X'\n"
    ));

    char *argv1[] = {"make", "-C", (char *)dir, "OVR=from_cli", NULL};
    int rc = run_applet_capture(du_cmd_make, argv1, 4, NULL, out, sizeof(out));

    CHECK(rc == 0);
    CHECK(strstr(out, "A=updated B=deferred C=deferred D=default_d OBJS=a.o b.o c.o SH=shell_ok INC=from_inc OVR=from_cli LIT=$X") != NULL);

    /* Test -e environment override. */
    CHECK(setenv("OVR", "from_env", 1) == 0);
    char *argv2[] = {"make", "-C", (char *)dir, "-e", NULL};
    rc = run_applet_capture(du_cmd_make, argv2, 4, NULL, out, sizeof(out));
    (void)unsetenv("OVR");
    CHECK(rc == 0);
    CHECK(strstr(out, "OVR=from_env") != NULL);
    return 0;
}

static int test_make_incremental_suffix_and_flags(const char *dir)
{
    char mf[256];
    char src_a[256];
    char src_b[256];
    char out_a[256];
    char out_b[256];
    char app[256];
    char out[2048];
    struct timespec old_ts[2] = {{1000, 0}, {1000, 0}};
    struct timespec mid_ts[2] = {{2000, 0}, {2000, 0}};
    struct timespec new_ts[2] = {{3000, 0}, {3000, 0}};

    snprintf(mf, sizeof(mf), "%s/inc.mk", dir);
    snprintf(src_a, sizeof(src_a), "%s/a.in", dir);
    snprintf(src_b, sizeof(src_b), "%s/b.in", dir);
    snprintf(out_a, sizeof(out_a), "%s/a.out", dir);
    snprintf(out_b, sizeof(out_b), "%s/b.out", dir);
    snprintf(app, sizeof(app), "%s/app", dir);

    CHECK(write_text_file(src_a, "alpha\n"));
    CHECK(write_text_file(src_b, "beta\n"));
    CHECK(utimensat(AT_FDCWD, src_a, old_ts, 0) == 0);
    CHECK(utimensat(AT_FDCWD, src_b, old_ts, 0) == 0);

    CHECK(write_text_file(
        mf,
        ".SUFFIXES:\n"
        ".SUFFIXES: .in .out\n"
        ".in.out:\n"
        "\t@echo BUILD_$*\n"
        "\t@cp $< $@\n"
        "app: a.out b.out\n"
        "\t@echo LINK_$(@F)_FROM_$?\n"
        "\t@cat a.out b.out > $@\n"
    ));

    /* -q before build -> exit 1 (out-of-date) and creates nothing. */
    char *argv_q1[] = {"make", "-C", (char *)dir, "-f", "inc.mk", "-q", "app", NULL};
    CHECK(run_applet_capture(du_cmd_make, argv_q1, 7, NULL, out, sizeof(out)) == 1);
    CHECK(access(app, F_OK) != 0);

    /* -n dry-run prints commands without creating files. */
    char *argv_n[] = {"make", "-C", (char *)dir, "-f", "inc.mk", "-n", "app", NULL};
    CHECK(run_applet_capture(du_cmd_make, argv_n, 7, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "cp a.in a.out") != NULL && access(app, F_OK) != 0);

    /* Real build builds a.out, b.out, and app. */
    char *argv_b1[] = {"make", "-C", (char *)dir, "-f", "inc.mk", "app", NULL};
    CHECK(run_applet_capture(du_cmd_make, argv_b1, 6, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "BUILD_a") != NULL && strstr(out, "BUILD_b") != NULL);
    CHECK(strstr(out, "LINK_app_FROM_a.out b.out") != NULL);
    CHECK(utimensat(AT_FDCWD, out_a, mid_ts, 0) == 0);
    CHECK(utimensat(AT_FDCWD, out_b, mid_ts, 0) == 0);
    CHECK(utimensat(AT_FDCWD, app, mid_ts, 0) == 0);

    /* -q when up-to-date -> exit 0! */
    CHECK(run_applet_capture(du_cmd_make, argv_q1, 7, NULL, out, sizeof(out)) == 0);

    /* Update only a.in -> rebuild must rebuild ONLY a.out and app (NOT b.out!). */
    CHECK(write_text_file(src_a, "ALPHA2\n"));
    CHECK(utimensat(AT_FDCWD, src_a, new_ts, 0) == 0);
    CHECK(run_applet_capture(du_cmd_make, argv_b1, 6, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "BUILD_a") != NULL);
    CHECK(strstr(out, "BUILD_b") == NULL);
    CHECK(strstr(out, "LINK_app_FROM_a.out") != NULL);
    char *app_txt = read_text_file(app);

    CHECK(app_txt != NULL && strcmp(app_txt, "ALPHA2\nbeta\n") == 0);
    free(app_txt);

    /* -k keep-going + circular dependency detection + -f - stdin. */
    char *argv_k[] = {"make", "-C", (char *)dir, "-f", "-", "-k", "all", NULL};
    int rc = run_applet_capture(
        du_cmd_make, argv_k, 7,
        "all: bad good\n"
        "bad:\n"
        "\t@false\n"
        "good:\n"
        "\t@echo GOOD_RAN\n",
        out, sizeof(out)
    );
    CHECK(rc != 0 && strstr(out, "GOOD_RAN") != NULL);

    char *argv_cyc[] = {"make", "-C", (char *)dir, "-f", "-", "a", NULL};
    rc = run_applet_capture(
        du_cmd_make, argv_cyc, 6,
        "a: b\n"
        "\t@echo A\n"
        "b: a\n"
        "\t@echo B\n",
        out, sizeof(out)
    );
    CHECK(rc != 0);

    /* Double-colon rules (::), .DEFAULT, and -t touch mode. */
    char *argv_dc[] = {"make", "-C", (char *)dir, "-f", "-", "dc", "missing_def", NULL};
    rc = run_applet_capture(
        du_cmd_make, argv_dc, 7,
        ".PHONY: dc\n"
        "dc::\n"
        "\t@echo DC1\n"
        "dc::\n"
        "\t@echo DC2\n"
        ".DEFAULT:\n"
        "\t@echo DEF_$@\n",
        out, sizeof(out)
    );
    CHECK(rc == 0 && strstr(out, "DC1") != NULL && strstr(out, "DC2") != NULL
        && strstr(out, "DEF_missing_def") != NULL);

    char touched[256];
    snprintf(touched, sizeof(touched), "%s/touched.stamp", dir);
    (void)unlink(touched);
    char *argv_t[] = {"make", "-C", (char *)dir, "-f", "-", "-t", "touched.stamp", NULL};
    rc = run_applet_capture(
        du_cmd_make, argv_t, 7,
        "touched.stamp:\n"
        "\t@echo SHOULD_NOT_RUN\n",
        out, sizeof(out)
    );
    CHECK(rc == 0 && strstr(out, "SHOULD_NOT_RUN") == NULL && access(touched, F_OK) == 0);

    /* Built-in POSIX .y.c / .l.c inference rules and YACC/LEX default macros (-n dry-run). */
    char gy[256], sl[256];
    snprintf(gy, sizeof(gy), "%s/g.y", dir);
    snprintf(sl, sizeof(sl), "%s/s.l", dir);
    CHECK(write_text_file(gy, "%%\ns: 'a';\n%%\n"));
    CHECK(write_text_file(sl, "%%\na ;\n%%\n"));
    char *argv_ly[] = {"make", "-C", (char *)dir, "-f", "-", "-n", "g.c", "s.c", NULL};
    rc = run_applet_capture(du_cmd_make, argv_ly, 8, "", out, sizeof(out));
    CHECK(rc == 0
        && strstr(out, "yacc") != NULL && strstr(out, "mv -f y.tab.c g.c") != NULL
        && strstr(out, "lex") != NULL && strstr(out, "mv -f lex.yy.c s.c") != NULL);
    (void)unlink(gy);
    (void)unlink(sl);
    return 0;
}

static int test_ex_batch_and_vi_c_flag(const char *dir)
{
    char path[256];
    char out[1024];

    snprintf(path, sizeof(path), "%s/ex_test.txt", dir);

    /* Create & edit file via ex -s stdin script. */
    char *argv_ex[] = {"ex", "-s", path, NULL};
    int rc = run_applet_capture(
        du_cmd_ex, argv_ex, 3,
        "a\n"
        "first foo line\n"
        "drop me\n"
        "second foo line\n"
        "third line\n"
        ".\n"
        "g/drop/d\n"
        "%s/foo/bar/g\n"
        "2,3j\n"
        "wq\n",
        out, sizeof(out)
    );
    CHECK(rc == 0);
    char *txt = read_text_file(path);

    CHECK(txt != NULL && strcmp(txt, "first bar line\nsecond bar line third line\n") == 0);
    free(txt);

    /* Test vi -c commands + -R readonly guard. */
    char *argv_ro[] = {"vi", "-R", "-c", "%s/bar/RO/g", "-c", "w", "-c", "q!", path, NULL};
    rc = run_applet_capture(du_cmd_vi, argv_ro, 9, NULL, out, sizeof(out));
    CHECK(rc == 0);
    txt = read_text_file(path);
    CHECK(txt != NULL && strcmp(txt, "first bar line\nsecond bar line third line\n") == 0);
    free(txt);

    char *argv_vc[] = {"vi", "-c", "%s/bar/BAZ/g", "-c", "wq", path, NULL};
    rc = run_applet_capture(du_cmd_vi, argv_vc, 6, NULL, out, sizeof(out));
    CHECK(rc == 0);
    txt = read_text_file(path);
    CHECK(txt != NULL && strcmp(txt, "first BAZ line\nsecond BAZ line third line\n") == 0);
    free(txt);
    return 0;
}

static int test_vi_interactive_pty(const char *dir)
{
    char path[256];
    int master_fd;
    char *slave_name;
    pid_t pid;
    int st = 0;

    snprintf(path, sizeof(path), "%s/vi_pty.txt", dir);
    (void)unlink(path);

    master_fd = posix_openpt(O_RDWR | O_NOCTTY);
    CHECK(master_fd >= 0);
    CHECK(grantpt(master_fd) == 0 && unlockpt(master_fd) == 0);
    slave_name = ptsname(master_fd);
    CHECK(slave_name != NULL);

    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        (void)close(master_fd);
        (void)setsid();
        int sfd = open(slave_name, O_RDWR);

        if (sfd < 0) _exit(90);
        (void)dup2(sfd, STDIN_FILENO);
        (void)dup2(sfd, STDOUT_FILENO);
        (void)dup2(sfd, STDERR_FILENO);
        if (sfd > STDERR_FILENO) (void)close(sfd);
        char *argv_vi[] = {"vi", path, NULL};
        int rc = du_cmd_vi(2, argv_vi);
        _exit(rc);
    }

    /* Send real interactive vi keystrokes over PTY:
     * iHello world<CR>Second line<CR>Third line<ESC>
     * gg0w~  -> Hello World
     * jdd    -> delete Second line
     * p      -> put Second line after Third line
     * uu     -> undo then redo
     * G$a!<ESC> -> append '!' to Second line
     * /Third<CR>cw3rd<ESC> -> search & change word Third -> 3rd
     * ZZ     -> save and exit
     */
    const char *keys =
        "iHello world\rSecond line\rThird (ok) line\033"
        "gg0w~"
        "jdd"
        "p"
        "uu"
        "G$a!\033"
        "/Third\r"
        "cw3rd\033"
        "0%a*\033"
        ":set nu\r"
        ":wq\r";
    size_t klen = strlen(keys);
    size_t off = 0U;
    bool saw_vt100 = false;
    char rbuf[512];

    /* Wait for vi's initial VT100 screen render so raw mode is active before typing. */
    for (int iter = 0; iter < 200 && !saw_vt100; ++iter) {
        struct pollfd pfd = {.fd = master_fd, .events = POLLIN, .revents = 0};

        if (poll(&pfd, 1U, 20) > 0 && (pfd.revents & POLLIN) != 0) {
            ssize_t nr = read(master_fd, rbuf, sizeof(rbuf) - 1U);

            if (nr > 0) {
                rbuf[nr] = '\0';
                if (strstr(rbuf, "\033[H") != NULL) {
                    saw_vt100 = true;
                }
            }
        }
    }
    CHECK(saw_vt100);

    while (off < klen) {
        ssize_t nw = write(master_fd, keys + off, 1U);

        CHECK(nw == 1);
        off += 1U;
        struct pollfd pfd = {.fd = master_fd, .events = POLLIN, .revents = 0};

        while (poll(&pfd, 1U, 10) > 0 && (pfd.revents & POLLIN) != 0) {
            ssize_t nr = read(master_fd, rbuf, sizeof(rbuf) - 1U);

            if (nr <= 0) break;
            rbuf[nr] = '\0';
            if (strstr(rbuf, "\033[H") != NULL) {
                saw_vt100 = true;
            }
        }
    }

    /* Drain remaining PTY output until child exits. */
    for (int iter = 0; iter < 200; ++iter) {
        pid_t w = waitpid(pid, &st, WNOHANG);

        if (w == pid) {
            break;
        }
        struct pollfd pfd = {.fd = master_fd, .events = POLLIN, .revents = 0};

        if (poll(&pfd, 1U, 20) > 0 && (pfd.revents & POLLIN) != 0) {
            ssize_t nr = read(master_fd, rbuf, sizeof(rbuf) - 1U);

            if (nr > 0) {
                rbuf[nr] = '\0';
                if (strstr(rbuf, "\033[H") != NULL) {
                    saw_vt100 = true;
                }
            }
        }
    }
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    (void)close(master_fd);

    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK(saw_vt100);
    char *saved = read_text_file(path);

    CHECK(saved != NULL);
    if (strcmp(saved, "Hello World\n3rd (ok)* line\nSecond line!\n") != 0) {
        fprintf(stderr, "vi PTY mismatch: got:\n%s---\n", saved);
        free(saved);
        return 1;
    }
    free(saved);
    return 0;
}

static int run_vi_pty_session(const char *path, const char *keys, size_t klen)
{
    int master_fd;
    char *slave_name;
    pid_t pid;
    int st = 0;

    master_fd = posix_openpt(O_RDWR | O_NOCTTY);
    CHECK(master_fd >= 0);
    CHECK(grantpt(master_fd) == 0 && unlockpt(master_fd) == 0);
    slave_name = ptsname(master_fd);
    CHECK(slave_name != NULL);

    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        (void)close(master_fd);
        (void)setsid();
        int sfd = open(slave_name, O_RDWR);

        if (sfd < 0) _exit(90);
        (void)dup2(sfd, STDIN_FILENO);
        (void)dup2(sfd, STDOUT_FILENO);
        (void)dup2(sfd, STDERR_FILENO);
        if (sfd > STDERR_FILENO) (void)close(sfd);
        char *argv_vi[] = {"vi", (char *)path, NULL};
        int rc = du_cmd_vi(2, argv_vi);
        _exit(rc);
    }

    bool saw_vt100 = false;
    char rbuf[512];

    for (int iter = 0; iter < 200 && !saw_vt100; ++iter) {
        struct pollfd pfd = {.fd = master_fd, .events = POLLIN, .revents = 0};

        if (poll(&pfd, 1U, 20) > 0 && (pfd.revents & POLLIN) != 0) {
            ssize_t nr = read(master_fd, rbuf, sizeof(rbuf) - 1U);

            if (nr > 0) {
                rbuf[nr] = '\0';
                if (strstr(rbuf, "\033[H") != NULL) {
                    saw_vt100 = true;
                }
            }
        }
    }
    CHECK(saw_vt100);

    size_t off = 0U;

    while (off < klen) {
        size_t chunk = 1U;

        /* Write CSI sequences (\033[...) atomically so host jitter cannot split ESC timeout. */
        if (keys[off] == '\033' && off + 1U < klen && keys[off + 1U] == '[') {
            chunk = 2U;
            while (off + chunk < klen && (unsigned char)keys[off + chunk] >= 0x20U
                   && (unsigned char)keys[off + chunk] <= 0x3FU) {
                ++chunk;
            }
            if (off + chunk < klen) {
                ++chunk;
            }
        }
        ssize_t nw = write(master_fd, keys + off, chunk);

        CHECK(nw == (ssize_t)chunk);
        off += chunk;
        struct pollfd pfd = {.fd = master_fd, .events = POLLIN, .revents = 0};

        while (poll(&pfd, 1U, 10) > 0 && (pfd.revents & POLLIN) != 0) {
            ssize_t nr = read(master_fd, rbuf, sizeof(rbuf) - 1U);

            if (nr <= 0) break;
        }
    }

    for (int iter = 0; iter < 200; ++iter) {
        if (waitpid(pid, &st, WNOHANG) == pid) {
            break;
        }
        struct pollfd pfd = {.fd = master_fd, .events = POLLIN, .revents = 0};

        if (poll(&pfd, 1U, 20) > 0 && (pfd.revents & POLLIN) != 0) {
            if (read(master_fd, rbuf, sizeof(rbuf) - 1U) <= 0) {
                break;
            }
        }
    }
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    (void)close(master_fd);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    return 0;
}

static int test_make_edge_cases(const char *dir)
{
    char mf[256];
    char src[256];
    char out_f[256];
    char out[2048];
    struct stat st;

    /* 1. Overriding built-in .c.o: without -r + target recipe replacement + dedup $?/$^ */
    snprintf(src, sizeof(src), "%s/mod.c", dir);
    snprintf(out_f, sizeof(out_f), "%s/mod.o", dir);
    snprintf(mf, sizeof(mf), "%s/override.mk", dir);
    (void)unlink(out_f);
    CHECK(write_text_file(src, "int x;\n"));
    CHECK(write_text_file(
        mf,
        ".c.o:\n"
        "\t@echo OVERRIDE:$<:$*:$^:$?\n"
        "\t@cp $< $@\n"
        "mod.o: mod.c\n"
        "redef:\n"
        "\t@echo OLD_RECIPE\n"
        "redef:\n"
        "\t@echo NEW_RECIPE\n"
        "inline_hash: ; @echo \"a#b\"\n"
        "include = /usr/include\n"
        "show_inc:\n"
        "\t@echo INC=$(include)\n"
        "MYSH = /bin/sh\n"
        "SHELL = $(MYSH)\n"
        "check_shell:\n"
        "\t@echo SHELL_OK\n"
    ));
    char *argv_ov[] = {
        "make", "-C", (char *)dir, "-f", "override.mk",
        "mod.o", "redef", "inline_hash", "show_inc", "check_shell", NULL
    };
    int rc = run_applet_capture(du_cmd_make, argv_ov, 10, NULL, out, sizeof(out));
    CHECK(rc == 0);
    CHECK(strstr(out, "OVERRIDE:mod.c:mod:mod.c:mod.c") != NULL);
    CHECK(strstr(out, "OLD_RECIPE") == NULL);
    CHECK(strstr(out, "NEW_RECIPE") != NULL);
    CHECK(strstr(out, "a#b") != NULL);
    CHECK(strstr(out, "INC=/usr/include") != NULL);
    CHECK(strstr(out, "SHELL_OK") != NULL);

    /* 2. make -e must NEVER override SHELL from environment. */
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        (void)setenv("SHELL", "/nonexistent/bogus-shell", 1);
        char *argv_e[] = {"make", "-e", "-C", (char *)dir, "-f", "override.mk", "check_shell", NULL};
        int r = du_cmd_make(7, argv_e);
        _exit(r);
    }
    int wstatus = 0;
    while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {}
    CHECK(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);

    /* 3. Recursive $(MAKE) under -n exports MAKEFLAGS=n, and MAKEFLAGS=n prevents child execution. */
    snprintf(mf, sizeof(mf), "%s/rec.mk", dir);
    snprintf(out_f, sizeof(out_f), "%s/dry_should_not_exist", dir);
    (void)unlink(out_f);
    CHECK(write_text_file(
        mf,
        "MAKE = /bin/sh -c 'printf \"CHILD_MF=%s\\n\" \"$$MAKEFLAGS\"'\n"
        "all:\n"
        "\t@$(MAKE)\n"
        "real:\n"
        "\t@echo hi > dry_should_not_exist\n"
    ));
    char *argv_rn[] = {"make", "-n", "-C", (char *)dir, "-f", "rec.mk", "all", NULL};
    rc = run_applet_capture(du_cmd_make, argv_rn, 7, NULL, out, sizeof(out));
    CHECK(rc == 0);
    CHECK(strstr(out, "CHILD_MF=n") != NULL);

    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        (void)setenv("MAKEFLAGS", "n", 1);
        char *argv_child[] = {"make", "-C", (char *)dir, "-f", "rec.mk", "real", NULL};
        int r = du_cmd_make(6, argv_child);
        _exit(r);
    }
    while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {}
    CHECK(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
    CHECK(stat(out_f, &st) != 0);

    /* 3b. MAKEFLAGS long options (--no-print-directory) & '--' + spaces must NOT set -n/-e/-r. */
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        (void)setenv("MAKEFLAGS", "--no-print-directory", 1);
        char *argv_child[] = {"make", "-C", (char *)dir, "-f", "rec.mk", "real", NULL};
        int r = du_cmd_make(6, argv_child);
        _exit(r);
    }
    while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {}
    CHECK(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
    CHECK(stat(out_f, &st) == 0);
    (void)unlink(out_f);

    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        (void)setenv("MAKEFLAGS", "-s -- CFLAGS=-O2 -Werror -no-exec", 1);
        char *argv_child[] = {"make", "-C", (char *)dir, "-f", "rec.mk", "real", NULL};
        int r = du_cmd_make(6, argv_child);
        _exit(r);
    }
    while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {}
    CHECK(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
    CHECK(stat(out_f, &st) == 0);
    (void)unlink(out_f);

    /* 4. Non-.PRECIOUS target deleted on failed recipe vs bare .PRECIOUS: preserving it. */
    snprintf(mf, sizeof(mf), "%s/prec.mk", dir);
    snprintf(out_f, sizeof(out_f), "%s/partial.out", dir);
    (void)unlink(out_f);
    CHECK(write_text_file(
        mf,
        "partial.out:\n"
        "\t@echo part > $@\n"
        "\t@false\n"
    ));
    char *argv_np[] = {"make", "-C", (char *)dir, "-f", "prec.mk", "partial.out", NULL};
    rc = run_applet_capture(du_cmd_make, argv_np, 6, NULL, out, sizeof(out));
    CHECK(rc != 0);
    CHECK(stat(out_f, &st) != 0);

    CHECK(write_text_file(
        mf,
        ".PRECIOUS:\n"
        "partial.out:\n"
        "\t@echo part > $@\n"
        "\t@false\n"
    ));
    rc = run_applet_capture(du_cmd_make, argv_np, 6, NULL, out, sizeof(out));
    CHECK(rc != 0);
    CHECK(stat(out_f, &st) == 0);
    (void)unlink(out_f);

    /* 5. Reject mixing ':' and '::' on same target, and bounded recursive macro limit. */
    snprintf(mf, sizeof(mf), "%s/bad.mk", dir);
    CHECK(write_text_file(
        mf,
        "mix:\n"
        "\t@echo a\n"
        "mix::\n"
        "\t@echo b\n"
    ));
    char *argv_mix[] = {"make", "-C", (char *)dir, "-f", "bad.mk", "mix", NULL};
    rc = run_applet_capture(du_cmd_make, argv_mix, 6, NULL, out, sizeof(out));
    CHECK(rc != 0);

    CHECK(write_text_file(
        mf,
        "A = $(A)\n"
        "loop:\n"
        "\t@echo $(A)\n"
    ));
    char *argv_loop[] = {"make", "-C", (char *)dir, "-f", "bad.mk", "loop", NULL};
    rc = run_applet_capture(du_cmd_make, argv_loop, 6, NULL, out, sizeof(out));
    CHECK(rc != 0);
    return 0;
}

static int test_ex_edge_cases(const char *dir)
{
    char path[256];
    char ins_file[256];
    char script[512];
    char out[1024];

    snprintf(path, sizeof(path), "%s/ex_edge.txt", dir);
    snprintf(ins_file, sizeof(ins_file), "%s/ex_ins.txt", dir);
    CHECK(write_text_file(ins_file, "from_read\n"));
    CHECK(write_text_file(path, "alpha\nbeta\ngamma\n"));

    /* 1. g/^/m0 reversal + single undo restores original; then g/^/m0 + 0a + 0pu + 0r. */
    char *argv_g[] = {"ex", "-s", path, NULL};
    snprintf(
        script, sizeof(script),
        "g/^/m0\n"
        "u\n"
        "g/^/m0\n"
        "0a\n"
        "head_a\n"
        ".\n"
        "$y\n"
        "0pu\n"
        "0r %s\n"
        "wq\n",
        ins_file
    );
    int rc = run_applet_capture(du_cmd_ex, argv_g, 3, script, out, sizeof(out));
    CHECK(rc == 0);
    char *txt = read_text_file(path);
    CHECK(txt != NULL);
    /* After g/^/m0: gamma, beta, alpha.
     * 0a head_a: head_a, gamma, beta, alpha.
     * $y (alpha), 0pu: alpha, head_a, gamma, beta, alpha.
     * 0r ins_file: from_read, alpha, head_a, gamma, beta, alpha. */
    CHECK(strcmp(txt, "from_read\nalpha\nhead_a\ngamma\nbeta\nalpha\n") == 0);
    free(txt);

    /* 2. g/foo/.,+1d deleting marked lines ahead (must not UAF under ASan). */
    CHECK(write_text_file(path, "foo1\nfoo2\nkeep\nfoo3\ndrop\nend\n"));
    rc = run_applet_capture(
        du_cmd_ex, argv_g, 3,
        "g/foo/.,+1d\n"
        "wq\n",
        out, sizeof(out)
    );
    CHECK(rc == 0);
    txt = read_text_file(path);
    CHECK(txt != NULL && strcmp(txt, "keep\nend\n") == 0);
    free(txt);

    /* 3. Out-of-range addresses, address overflow, nested g, failed s/// undo, and ex non-zero rc. */
    CHECK(write_text_file(path, "one\ntwo\n"));
    rc = run_applet_capture(
        du_cmd_ex, argv_g, 3,
        "999d\n"
        "-5d\n"
        "0d\n"
        "999999999999999999999999999d\n"
        "g/one/g/two/d\n"
        "1s/one/ONE/\n"
        "s/nomatch/NOPE/\n"
        "u\n"
        "wq\n",
        out, sizeof(out)
    );
    CHECK(rc == 1);
    txt = read_text_file(path);
    CHECK(txt != NULL && strcmp(txt, "one\ntwo\n") == 0);
    free(txt);

    /* 4. Standalone nested g/v and failing g subcommand must propagate non-zero exit code. */
    CHECK(write_text_file(path, "one\ntwo\n"));
    rc = run_applet_capture(du_cmd_ex, argv_g, 3, "g/one/g/two/d\nq!\n", out, sizeof(out));
    CHECK(rc == 1);
    rc = run_applet_capture(du_cmd_ex, argv_g, 3, "g/one/nosuchcmd\nq!\n", out, sizeof(out));
    CHECK(rc == 1);

    /* 5. ex -s write failure returns non-zero exit code. */
    char *argv_badw[] = {
        "ex", "-s", "-c", "w /nonexistent_micros_dir/out.txt", "-c", "q!", path, NULL
    };
    rc = run_applet_capture(du_cmd_ex, argv_badw, 7, NULL, out, sizeof(out));
    CHECK(rc == 1);
    return 0;
}

static int test_vi_pty_edge_cases(const char *dir)
{
    char path[256];

    /* 1. dk on line 0 (no-op), s at EOL, CSI ESC[5~ & ESC[1;5C non-corruption,
     *    s/C undo on empty line, 5dk on line 1, huge count under UBSan. */
    snprintf(path, sizeof(path), "%s/vi_edge1.txt", dir);
    CHECK(write_text_file(path, "abc\n\nline2\nline3\n"));
    const char keys1[] =
        "dk"                      /* line 0: dk must be a no-op */
        "$sZ\033"                 /* "abc" -> "abZ" */
        "\033[5~"                 /* PgUp CSI ~ must NOT toggle case */
        "\033[1;5C"               /* Modified CSI must NOT leak '5C' */
        "j"                       /* line 1 (empty) */
        "sTMP\033u"               /* s on empty line + u restores empty line */
        "CTMP\033u"               /* C on empty line + u restores empty line */
        "5dk"                     /* on line 1: deletes only lines 0..1, keeps line2 & line3 */
        "9999999999999w"          /* huge count saturated safely under UBSan */
        ":wq\r";
    CHECK(run_vi_pty_session(path, keys1, sizeof(keys1) - 1U) == 0);
    char *txt = read_text_file(path);
    CHECK(txt != NULL);
    if (strcmp(txt, "line2\nline3\n") != 0) {
        fprintf(stderr, "vi edge1 mismatch: got:\n%s---\n", txt);
        free(txt);
        return 1;
    }
    free(txt);

    /* 2. s at EOL result directly + dd emptying 1-line buffer + p without phantom blank line. */
    CHECK(write_text_file(path, "abc\n"));
    const char keys2[] =
        "$sZ\033"                 /* "abc" -> "abZ" */
        "dd"                      /* buffer becomes empty */
        "p"                       /* linewise p on empty buffer -> ["abZ"], no phantom blank line */
        ":wq\r";
    CHECK(run_vi_pty_session(path, keys2, sizeof(keys2) - 1U) == 0);
    txt = read_text_file(path);
    CHECK(txt != NULL);
    if (strcmp(txt, "abZ\n") != 0) {
        fprintf(stderr, "vi edge2 mismatch: got:\n%s---\n", txt);
        free(txt);
        return 1;
    }
    free(txt);

    /* 3. Visual '~' past EOL must NOT double-toggle last char, and must exit cleanly. */
    CHECK(write_text_file(path, "abc\n"));
    const char keys3[] =
        "l"                       /* col 1 ('b') */
        "3~"                      /* toggles 'b','c' once each -> "aBC" */
        ":wq\r";
    CHECK(run_vi_pty_session(path, keys3, sizeof(keys3) - 1U) == 0);
    txt = read_text_file(path);
    CHECK(txt != NULL);
    if (strcmp(txt, "aBC\n") != 0) {
        fprintf(stderr, "vi edge3 mismatch: got:\n%s---\n", txt);
        free(txt);
        return 1;
    }
    free(txt);

    /* 4. Visual yw and dw on the last word of the last line (plus 3dw on 1-line "a b c"). */
    CHECK(write_text_file(path, "hello world\n"));
    const char keys4a[] = "wyw$p:wq\r";
    CHECK(run_vi_pty_session(path, keys4a, sizeof(keys4a) - 1U) == 0);
    txt = read_text_file(path);
    CHECK(txt != NULL);
    if (strcmp(txt, "hello worldworld\n") != 0) {
        fprintf(stderr, "vi edge4a mismatch: got:\n%s---\n", txt);
        free(txt);
        return 1;
    }
    free(txt);

    CHECK(write_text_file(path, "hello world\n"));
    const char keys4b[] = "wdw:wq\r";
    CHECK(run_vi_pty_session(path, keys4b, sizeof(keys4b) - 1U) == 0);
    txt = read_text_file(path);
    CHECK(txt != NULL);
    if (strcmp(txt, "hello \n") != 0) {
        fprintf(stderr, "vi edge4b mismatch: got:\n%s---\n", txt);
        free(txt);
        return 1;
    }
    free(txt);

    CHECK(write_text_file(path, "a b c\n"));
    const char keys5[] = "3dw:wq\r";
    CHECK(run_vi_pty_session(path, keys5, sizeof(keys5) - 1U) == 0);
    txt = read_text_file(path);
    CHECK(txt != NULL);
    if (strcmp(txt, "\n") != 0) {
        fprintf(stderr, "vi edge5 mismatch: got:\n%s---\n", txt);
        free(txt);
        return 1;
    }
    free(txt);
    return 0;
}

static void cleanup_dir(const char *dir)
{
    const char *names[] = {
        "Makefile", "extra.mk", "inc.mk", "a.in", "b.in", "a.out", "b.out",
        "app", "touched.stamp", "ex_test.txt", "vi_pty.txt",
        "override.mk", "mod.c", "mod.o", "rec.mk", "dry_should_not_exist",
        "prec.mk", "partial.out", "bad.mk", "ex_edge.txt", "ex_ins.txt",
        "vi_edge1.txt"
    };
    char p[256];

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        snprintf(p, sizeof(p), "%s/%s", dir, names[i]);
        (void)unlink(p);
    }
    (void)rmdir(dir);
}

int main(void)
{
    char tmpl[] = "/tmp/micros_dutils_XXXXXX";
    char *dir = mkdtemp(tmpl);
    int rc = 0;

    CHECK(dir != NULL);
    if (test_make_macros_and_rules(dir) != 0) {
        rc = 1;
    } else if (test_make_incremental_suffix_and_flags(dir) != 0) {
        rc = 1;
    } else if (test_make_edge_cases(dir) != 0) {
        rc = 1;
    } else if (test_ex_batch_and_vi_c_flag(dir) != 0) {
        rc = 1;
    } else if (test_ex_edge_cases(dir) != 0) {
        rc = 1;
    } else if (test_vi_interactive_pty(dir) != 0) {
        rc = 1;
    } else if (test_vi_pty_edge_cases(dir) != 0) {
        rc = 1;
    }
    cleanup_dir(dir);
    if (rc != 0) {
        return 1;
    }
    printf("posix_dev_utils_test: PASS\n");
    return 0;
}

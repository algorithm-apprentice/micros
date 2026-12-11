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

static void cleanup_dir(const char *dir)
{
    const char *names[] = {
        "Makefile", "extra.mk", "inc.mk", "a.in", "b.in", "a.out", "b.out",
        "app", "touched.stamp", "ex_test.txt", "vi_pty.txt"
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
    } else if (test_ex_batch_and_vi_c_flag(dir) != 0) {
        rc = 1;
    } else if (test_vi_interactive_pty(dir) != 0) {
        rc = 1;
    }
    cleanup_dir(dir);
    if (rc != 0) {
        return 1;
    }
    printf("posix_dev_utils_test: PASS\n");
    return 0;
}

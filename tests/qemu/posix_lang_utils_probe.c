#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static __attribute__((noinline)) int run_cmd(
    char *const *argv,
    const char *in_data,
    size_t in_len,
    char *out_buf,
    size_t out_cap,
    int *exit_code_out
)
{
    int in_p[2] = {-1, -1};
    int out_p[2] = {-1, -1};
    pid_t pid;
    int st = 0;
    size_t off = 0;

    if (in_data != NULL && pipe(in_p) != 0) return -1;
    if (pipe(out_p) != 0) {
        if (in_p[0] >= 0) { (void)close(in_p[0]); (void)close(in_p[1]); }
        return -1;
    }
    if (in_data != NULL && in_len > 0) {
        if (write(in_p[1], in_data, in_len) != (ssize_t)in_len) {
            (void)close(in_p[0]); (void)close(in_p[1]);
            (void)close(out_p[0]); (void)close(out_p[1]);
            return -1;
        }
        (void)close(in_p[1]);
        in_p[1] = -1;
    } else if (in_p[1] >= 0) {
        (void)close(in_p[1]);
        in_p[1] = -1;
    }
    (void)fflush(stdout);
    (void)fflush(stderr);
    pid = fork();
    if (pid < 0) {
        if (in_p[0] >= 0) (void)close(in_p[0]);
        (void)close(out_p[0]); (void)close(out_p[1]);
        return -1;
    }
    if (pid == 0) {
        if (in_p[0] >= 0) {
            (void)dup2(in_p[0], STDIN_FILENO);
            (void)close(in_p[0]);
        }
        (void)close(out_p[0]);
        (void)dup2(out_p[1], STDOUT_FILENO);
        (void)close(out_p[1]);
        (void)execv(argv[0], argv);
        _exit(127);
    }
    if (in_p[0] >= 0) (void)close(in_p[0]);
    (void)close(out_p[1]);
    while (out_buf != NULL && out_cap > 1U && off + 1U < out_cap) {
        ssize_t r = read(out_p[0], out_buf + off, out_cap - 1U - off);
        if (r <= 0) break;
        off += (size_t)r;
    }
    if (out_buf != NULL && out_cap > 0) out_buf[off] = '\0';
    (void)close(out_p[0]);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(st)) return -1;
    *exit_code_out = WEXITSTATUS(st);
    return 0;
}

static int fail(const char *step)
{
    (void)printf("MICROS_POSIX_LANG_UTILS_PROBE_FAIL step=%s\n", step);
    (void)fflush(stdout);
    return 1;
}

int main(void)
{
    char *out = (char *)malloc(1024U);
    int rc = -1;

    if (out == NULL) return fail("oom");

    /* 1. ed: append, substitute backref, move, join, undo, write, reopen, g/v */
    {
        char *av1[] = {"/bin/lutils", "ed", "-s", "/etc/ed_tmp", NULL};
        const char *sc1 =
            "a\nalpha one\nbeta two\ngamma three\n.\n"
            "2s/\\([a-z]*\\) two/TWO-\\1/\n"
            "3m1\n2,3j\nu\n1,$p\nw\nq\n";
        if (run_cmd(av1, sc1, strlen(sc1), out, 1024U, &rc) != 0 || rc != 0) {
            (void)unlink("/etc/ed_tmp");
            free(out);
            return fail("ed_write");
        }
        if (strcmp(out, "alpha one\ngamma three\nTWO-beta\n") != 0) {
            (void)unlink("/etc/ed_tmp");
            free(out);
            return fail("ed_out1");
        }
        const char *sc2 = "=\ng/gamma/d\nv/alpha/s/TWO/2/\n1,$n\nQ\n";
        if (run_cmd(av1, sc2, strlen(sc2), out, 1024U, &rc) != 0 || rc != 0) {
            (void)unlink("/etc/ed_tmp");
            free(out);
            return fail("ed_reopen");
        }
        (void)unlink("/etc/ed_tmp");
        if (strcmp(out, "3\n1\talpha one\n2\t2-beta\n") != 0) {
            free(out);
            return fail("ed_out2");
        }
    }

    /* 2. bc: arbitrary precision, functions, recursion, arrays, -l math lib */
    {
        char *av1[] = {"/bin/lutils", "bc", NULL};
        const char *sc1 =
            "2^100\n"
            "scale=6; sqrt(2)\n"
            "define f(n){auto r; if(n<=1) return(1); r=n*f(n-1); return(r);}\n"
            "scale=0; f(20)\n"
            "ibase=16; FF+1\n";
        if (run_cmd(av1, sc1, strlen(sc1), out, 1024U, &rc) != 0 || rc != 0) {
            free(out);
            return fail("bc_exec");
        }
        if (strcmp(out, "1267650600228229401496703205376\n1.414213\n2432902008176640000\n256\n") != 0) {
            free(out);
            return fail("bc_out");
        }
        char *av2[] = {"/bin/lutils", "bc", "-l", NULL};
        const char *sc2 = "scale=8; 4*a(1)\nscale=6; e(1)\nscale=6; j(0,1)\n";
        if (run_cmd(av2, sc2, strlen(sc2), out, 1024U, &rc) != 0 || rc != 0) {
            free(out);
            return fail("bc_math");
        }
        if (strncmp(out, "3.1415926", 9) != 0 || strstr(out, "2.71828") == NULL || strstr(out, ".765197") == NULL) {
            free(out);
            return fail("bc_math_out");
        }
    }

    /* 3. m4: macros, shift recursion, eval, divert, m4wrap, -D */
    {
        char *av[] = {"/bin/lutils", "m4", "-DCLI=ok", NULL};
        const char *sc =
            "define(`JOIN', `ifelse(`$#', `1', `$1', `$1:JOIN(shift($@))')')dnl\n"
            "JOIN(`a', `b', `c') eval(2+3*4) CLI\n"
            "divert(1)END\n"
            "divert(0)START\n";
        if (run_cmd(av, sc, strlen(sc), out, 1024U, &rc) != 0 || rc != 0) {
            free(out);
            return fail("m4_exec");
        }
        if (strcmp(out, "a:b:c 14 ok\nSTART\nEND\n") != 0) {
            free(out);
            return fail("m4_out");
        }
    }

    free(out);
    (void)puts("MICROS_POSIX_LANG_UTILS_PROBE_PASS");
    (void)fflush(stdout);
    return 0;
}

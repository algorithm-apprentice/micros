#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int write_all_file(const char *path, const char *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t off = 0;

    if (fd < 0) return -1;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);

        if (w <= 0) {
            (void)close(fd);
            return -1;
        }
        off += (size_t)w;
    }
    (void)close(fd);
    return 0;
}

static int read_all_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    size_t off = 0;

    if (fd < 0) return -1;
    while (off + 1U < cap) {
        ssize_t r = read(fd, buf + off, cap - 1U - off);

        if (r < 0) {
            (void)close(fd);
            return -1;
        }
        if (r == 0) break;
        off += (size_t)r;
    }
    buf[off] = '\0';
    (void)close(fd);
    return 0;
}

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
            (void)close(in_p[0]);
            (void)close(in_p[1]);
            (void)close(out_p[0]);
            (void)close(out_p[1]);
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
        (void)close(out_p[0]);
        (void)close(out_p[1]);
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
    if (out_buf != NULL && out_cap > 0) {
        out_buf[off] = '\0';
    }
    (void)close(out_p[0]);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(st)) return -1;
    *exit_code_out = WEXITSTATUS(st);
    return 0;
}

static char g_out[1024];
static char g_buf[256];

static __attribute__((noinline)) bool test_sed_and_dispatch(void)
{
    int rc = -1;
    char *av_sed[] = {
        "/bin/xutils", "sed", "-E",
        "s#([a-z]+):([0-9]+)#\\2=\\1#g; 1!G; h; $!d",
        NULL
    };
    const char *in = "a:1\nb:2\nc:3\n";
    char *av_sym[] = {"/etc/xu/sed", "y/abc/ABC/", NULL};

    if (run_cmd(av_sed, in, strlen(in), g_out, sizeof(g_out), &rc) != 0 || rc != 0) {
        return false;
    }
    if (strcmp(g_out, "3=c\n2=b\n1=a\n") != 0) {
        return false;
    }
    /* Verify symlink argv[0] basename dispatch (/etc/xu/sed -> /bin/xutils) */
    if (symlink("/bin/xutils", "/etc/xu/sed") != 0) {
        return false;
    }
    if (run_cmd(av_sym, "cab\n", 4, g_out, sizeof(g_out), &rc) != 0 || rc != 0 || strcmp(g_out, "CAB\n") != 0) {
        (void)unlink("/etc/xu/sed");
        return false;
    }
    (void)unlink("/etc/xu/sed");
    return true;
}

static __attribute__((noinline)) bool test_awk_probe(void)
{
    int rc = -1;
    char *av[] = {
        "/bin/xutils", "awk", "-F:", "-v", "mul=2",
        "function fact(n){if(n<=1)return 1;return n*fact(n-1)} "
        "{s[$1]+=$2*mul} "
        "END{printf \"%g %.2f %d\\n\", s[\"a\"], 10/4, fact(5)}",
        NULL
    };
    const char *in = "a:1.5\nb:3\na:2.5\n";

    if (run_cmd(av, in, strlen(in), g_out, sizeof(g_out), &rc) != 0 || rc != 0) {
        return false;
    }
    return strcmp(g_out, "8 2.50 120\n") == 0;
}

static __attribute__((noinline)) bool test_find_xargs_diff(void)
{
    int rc = -1;

    if (
        mkdir("/etc/xu/t", 0755) != 0
        || mkdir("/etc/xu/t/sub", 0755) != 0
        || write_all_file("/etc/xu/t/a.txt", "one\ntwo\nthree\n", 14) != 0
        || chmod("/etc/xu/t/a.txt", 0750) != 0
        || write_all_file("/etc/xu/t/sub/b.txt", "one\nTWO\nthree\nfour\n", 19) != 0
        || symlink("a.txt", "/etc/xu/t/sym") != 0
        || symlink("/bin/xutils", "/etc/xu/find") != 0
        || symlink("/bin/xutils", "/etc/xu/awk") != 0
        || symlink("/bin/xutils", "/etc/xu/pax") != 0
    ) {
        return false;
    }
    /* find with -type f and -perm -u+x (6 args <= 8) */
    {
        char *av_f1[] = {"/etc/xu/find", "/etc/xu/t", "-type", "f", "-perm", "-u+x", NULL};

        if (run_cmd(av_f1, NULL, 0, g_out, sizeof(g_out), &rc) != 0 || rc != 0) {
            return false;
        }
        if (strcmp(g_out, "/etc/xu/t/a.txt\n") != 0) {
            return false;
        }
    }
    /* find with batched -exec {} + (7 args <= 8) */
    {
        char *av_f2[] = {
            "/etc/xu/find", "/etc/xu/t/sub",
            "-exec", "/etc/xu/awk", "BEGIN{print ARGC-1, ARGV[2]}", "{}", "+",
            NULL
        };

        if (run_cmd(av_f2, NULL, 0, g_out, sizeof(g_out), &rc) != 0 || rc != 0) {
            return false;
        }
        if (strcmp(g_out, "2 /etc/xu/t/sub/b.txt\n") != 0) {
            return false;
        }
    }
    /* xargs -n 2 (7 args <= 8) */
    {
        char *av_xa[] = {
            "/bin/xutils", "xargs", "-n2",
            "/etc/xu/awk", "BEGIN{print ARGV[1] \"|\" ARGV[2]}",
            NULL
        };
        const char *in = "alpha 'beta gamma' delta\n";

        if (run_cmd(av_xa, in, strlen(in), g_out, sizeof(g_out), &rc) != 0 || rc != 0) {
            return false;
        }
        if (strcmp(g_out, "alpha|beta gamma\ndelta|\n") != 0) {
            return false;
        }
    }
    /* diff -u (differences -> rc == 1) and identical (rc == 0) */
    {
        char *av_du[] = {"/bin/xutils", "diff", "-u", "/etc/xu/t/a.txt", "/etc/xu/t/sub/b.txt", NULL};
        char *av_eq[] = {"/bin/xutils", "diff", "-q", "/etc/xu/t/a.txt", "/etc/xu/t/a.txt", NULL};

        if (run_cmd(av_du, NULL, 0, g_out, sizeof(g_out), &rc) != 0 || rc != 1) {
            return false;
        }
        if (strstr(g_out, "-two\n+TWO\n") == NULL || strstr(g_out, "+four\n") == NULL) {
            return false;
        }
        if (run_cmd(av_eq, NULL, 0, g_out, sizeof(g_out), &rc) != 0 || rc != 0 || g_out[0] != '\0') {
            return false;
        }
    }
    (void)unlink("/etc/xu/find");
    (void)unlink("/etc/xu/awk");
    return true;
}

static __attribute__((noinline)) bool test_pax_probe(void)
{
    int rc = -1;
    struct stat st;
    ssize_t rlen;

    /* ustar create -> list -> remove source tree -> extract with -s and -p p */
    if (chdir("/etc/xu") != 0) return false;
    {
        char *av_w[] = {"/etc/xu/pax", "-w", "-f/etc/xu/a.tar", "t", NULL};
        char *av_l[] = {"/etc/xu/pax", "-f/etc/xu/a.tar", NULL};
        char *av_r[] = {"/etc/xu/pax", "-r", "-pp", "-s/^t/ex/", "-f/etc/xu/a.tar", NULL};

        if (run_cmd(av_w, NULL, 0, g_out, sizeof(g_out), &rc) != 0 || rc != 0) return false;
        if (run_cmd(av_l, NULL, 0, g_out, sizeof(g_out), &rc) != 0 || rc != 0) return false;
        if (strstr(g_out, "t/a.txt\n") == NULL || strstr(g_out, "t/sym\n") == NULL) return false;
        (void)unlink("/etc/xu/t/sub/b.txt");
        (void)rmdir("/etc/xu/t/sub");
        (void)unlink("/etc/xu/t/a.txt");
        (void)unlink("/etc/xu/t/sym");
        (void)rmdir("/etc/xu/t");
        if (run_cmd(av_r, NULL, 0, g_out, sizeof(g_out), &rc) != 0 || rc != 0) return false;
    }
    if (
        read_all_file("/etc/xu/ex/a.txt", g_buf, sizeof(g_buf)) != 0
        || strcmp(g_buf, "one\ntwo\nthree\n") != 0
        || stat("/etc/xu/ex/a.txt", &st) != 0
        || (st.st_mode & 0777) != 0750
        || read_all_file("/etc/xu/ex/sub/b.txt", g_buf, sizeof(g_buf)) != 0
        || strcmp(g_buf, "one\nTWO\nthree\nfour\n") != 0
    ) {
        return false;
    }
    rlen = readlink("/etc/xu/ex/sym", g_buf, sizeof(g_buf) - 1U);
    if (rlen <= 0) return false;
    g_buf[rlen] = '\0';
    if (strcmp(g_buf, "a.txt") != 0) return false;

    /* cpio create -> remove ex -> auto-detected extract */
    (void)unlink("/etc/xu/a.tar");
    {
        char *av_wc[] = {"/etc/xu/pax", "-w", "-xcpio", "-f/etc/xu/a.cpio", "ex/a.txt", NULL};
        char *av_rc[] = {"/etc/xu/pax", "-r", "-s/^ex/cp/", "-f/etc/xu/a.cpio", NULL};

        if (run_cmd(av_wc, NULL, 0, g_out, sizeof(g_out), &rc) != 0 || rc != 0) return false;
        (void)unlink("/etc/xu/ex/sub/b.txt");
        (void)rmdir("/etc/xu/ex/sub");
        (void)unlink("/etc/xu/ex/a.txt");
        (void)unlink("/etc/xu/ex/sym");
        (void)rmdir("/etc/xu/ex");
        if (run_cmd(av_rc, NULL, 0, g_out, sizeof(g_out), &rc) != 0 || rc != 0) return false;
    }
    if (
        read_all_file("/etc/xu/cp/a.txt", g_buf, sizeof(g_buf)) != 0
        || strcmp(g_buf, "one\ntwo\nthree\n") != 0
    ) {
        return false;
    }
    (void)chdir("/");
    return true;
}

static void cleanup_all(void)
{
    (void)chdir("/");
    (void)unlink("/etc/xu/a.tar");
    (void)unlink("/etc/xu/a.cpio");
    (void)unlink("/etc/xu/sed");
    (void)unlink("/etc/xu/find");
    (void)unlink("/etc/xu/awk");
    (void)unlink("/etc/xu/pax");
    (void)unlink("/etc/xu/cp/a.txt");
    (void)rmdir("/etc/xu/cp");
    (void)unlink("/etc/xu/ex/sub/b.txt");
    (void)rmdir("/etc/xu/ex/sub");
    (void)unlink("/etc/xu/ex/a.txt");
    (void)unlink("/etc/xu/ex/sym");
    (void)rmdir("/etc/xu/ex");
    (void)unlink("/etc/xu/t/sub/b.txt");
    (void)rmdir("/etc/xu/t/sub");
    (void)unlink("/etc/xu/t/a.txt");
    (void)unlink("/etc/xu/t/sym");
    (void)rmdir("/etc/xu/t");
    (void)rmdir("/etc/xu");
}

int main(void)
{
    if (mkdir("/etc/xu", 0755) != 0) {
        return 1;
    }
    if (!test_sed_and_dispatch()) {
        (void)fprintf(stderr, "sed_fail\n");
        cleanup_all();
        return 1;
    }
    if (!test_awk_probe()) {
        (void)fprintf(stderr, "awk_fail\n");
        cleanup_all();
        return 1;
    }
    if (!test_find_xargs_diff()) {
        (void)fprintf(stderr, "find_xargs_diff_fail\n");
        cleanup_all();
        return 1;
    }
    if (!test_pax_probe()) {
        (void)fprintf(stderr, "pax_fail\n");
        cleanup_all();
        return 1;
    }
    cleanup_all();
    (void)printf("MICROS_POSIX_EXT_UTILS_PROBE_PASS\n");
    (void)fflush(stdout);
    return 0;
}

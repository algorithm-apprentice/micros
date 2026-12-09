#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int write_all(const char *path, const char *data)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t len = strlen(data);

    if (fd < 0) return -1;
    if (len > 0 && write(fd, data, len) != (ssize_t)len) {
        (void)close(fd);
        return -1;
    }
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

static void cleanup(void)
{
    (void)unlink("/etc/bu_f1");
    (void)unlink("/etc/bu_f2");
    (void)unlink("/etc/bu_p");
    (void)unlink("/etc/bu_spaa");
    (void)unlink("/etc/bu_spab");
    (void)unlink("/etc/bu_lnk");
    (void)unlink("/etc/bu_fifo");
    (void)unlink("/etc/bu_log");
    (void)unlink("/etc/bu_spool");
    (void)unlink("/etc/bu_mbox");
}

static const char *__attribute__((noinline)) probe_text(char *out)
{
    int rc = -1;

    if (write_all("/etc/bu_f1", "a\nb\nc\n") != 0 || write_all("/etc/bu_f2", "b\nc\nd\n") != 0) return "setup1";
    {
        char *av[] = {"/bin/butils", "comm", "-3", "/etc/bu_f1", "/etc/bu_f2", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "a\n\td\n") != 0) return "comm";
    }
    if (write_all("/etc/bu_f1", "1 alpha\n2 beta\n") != 0 || write_all("/etc/bu_f2", "2 TWO\n") != 0) return "setup2";
    {
        char *av[] = {"/bin/butils", "join", "-a1", "-e-", "-o0,1.2,2.2", "/etc/bu_f1", "/etc/bu_f2", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "1 alpha -\n2 beta TWO\n") != 0) return "join";
    }
    {
        char *av[] = {"/bin/butils", "paste", "-d", ":", "/etc/bu_f1", "/etc/bu_f2", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "1 alpha:2 TWO\n2 beta:\n") != 0) return "paste";
    }
    {
        char *av[] = {"/bin/butils", "fold", "-s", "-w", "7", NULL};
        if (run_cmd(av, "hello world!\n", 13U, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "hello \nworld!\n") != 0) return "fold";
    }
    {
        char *av[] = {"/bin/butils", "split", "-l", "1", "/etc/bu_f1", "/etc/bu_sp", NULL};
        struct stat st;
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || stat("/etc/bu_spab", &st) != 0) return "split";
    }
    {
        char *av1[] = {"/bin/butils", "expand", "-t", "4", NULL};
        if (run_cmd(av1, "a\tb\n", 4U, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "a   b\n") != 0) return "expand";
        char *av2[] = {"/bin/butils", "unexpand", "-t", "4", NULL};
        if (run_cmd(av2, "    x\n", 6U, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "\tx\n") != 0) return "unexpand";
    }
    {
        char *av[] = {"/bin/butils", "pr", "-t", "-n", NULL};
        if (run_cmd(av, "hi\n", 3U, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "    1\thi\n") != 0) return "pr";
    }
    {
        char *av[] = {"/bin/butils", "tsort", NULL};
        if (run_cmd(av, "b c\na b\n", 8U, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "a\nb\nc\n") != 0) return "tsort";
    }
    if (write_all("/etc/bu_f1", "one\ntwo\n") != 0
        || write_all("/etc/bu_p", "--- a/f\n+++ b/f\n@@ -1,2 +1,2 @@\n one\n-two\n+TWO\n") != 0) {
        return "setup_patch";
    }
    {
        char *av[] = {"/bin/butils", "patch", "-i", "/etc/bu_p", "/etc/bu_f1", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0) return "patch";
    }
    (void)unlink("/etc/bu_f2");
    (void)unlink("/etc/bu_p");
    (void)unlink("/etc/bu_spaa");
    (void)unlink("/etc/bu_spab");
    return NULL;
}

static const char *__attribute__((noinline)) probe_fmt(char *out)
{
    int rc = -1;

    {
        char *av[] = {"/bin/butils", "cksum", NULL};
        if (run_cmd(av, "123456789", 9U, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "930766865 9\n") != 0) return "cksum";
    }
    {
        char *av[] = {"/bin/butils", "od", "-A", "n", "-t", "x1", NULL};
        if (run_cmd(av, "AB", 2U, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, " 41 42\n") != 0) return "od";
    }
    {
        char *av[] = {"/bin/butils", "dd", "bs=4", "count=2", "conv=ucase", NULL};
        if (run_cmd(av, "hello world", 11U, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "HELLO WO") != 0) return "dd";
    }
    {
        char *av[] = {"/bin/butils", "iconv", "-f", "UTF-8", "-t", "ISO-8859-1", NULL};
        if (run_cmd(av, "caf\xC3\xA9", 5U, out, 1024U, &rc) != 0 || rc != 0 || (unsigned char)out[3] != 0xE9U) return "iconv";
    }
    {
        char *av[] = {"/bin/butils", "printf", "%s=%04x\\n", "v", "255", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "v=00ff\n") != 0) return "printf";
    }
    {
        char *av[] = {"/bin/butils", "expr", "abc123def", ":", "[a-z]*\\([0-9]*\\)", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "123\n") != 0) return "expr";
    }
    {
        char *av[] = {"/bin/butils", "date", "-u", "+%Y", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strlen(out) != 5U) return "date";
    }
    {
        char *av[] = {"/bin/butils", "[", "5", "-gt", "3", "]", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0) return "test";
    }
    return NULL;
}

static const char *__attribute__((noinline)) probe_sys(char *out)
{
    int rc = -1;

    {
        char *av[] = {"/bin/butils", "uname", "-s", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "micros\n") != 0) return "uname";
    }
    {
        char *av[] = {"/bin/butils", "getconf", "_POSIX_VERSION", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "202405\n") != 0) return "getconf";
    }
    {
        char *av[] = {"/bin/butils", "locale", "-a", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strstr(out, "C.UTF-8") == NULL) return "locale";
    }
    {
        char *av[] = {"/bin/butils", "localedef", "-f", "UTF-8", "C.UTF-8", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0) return "localedef";
    }
    if (symlink("/etc/bu_f1", "/etc/bu_lnk") != 0) return "symlink";
    {
        char *av[] = {"/bin/butils", "readlink", "/etc/bu_lnk", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "/etc/bu_f1\n") != 0) return "readlink";
    }
    {
        char *av[] = {"/bin/butils", "realpath", "/etc/bu_lnk", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "/etc/bu_f1\n") != 0) return "realpath";
    }
    {
        char *av[] = {"/bin/butils", "file", "-b", "/etc/bu_f1", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "ASCII text\n") != 0) return "file";
    }
    {
        char *av[] = {"/bin/butils", "mkfifo", "/etc/bu_fifo", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0) return "mkfifo";
    }
    {
        char *av[] = {"/bin/butils", "pathchk", "-p", "-P", "ok_file.txt", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0) return "pathchk";
    }
    {
        char *av[] = {"/bin/butils", "chown", "0:0", "/etc/bu_f1", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0) return "chown";
    }
    {
        char *av[] = {"/bin/butils", "df", "-k", "/etc", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strstr(out, "1024-blocks") == NULL) return "df";
    }
    {
        char *av[] = {"/bin/butils", "du", "-s", "/etc/bu_f1", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strstr(out, "/etc/bu_f1") == NULL) return "du";
    }
    (void)setenv("MICROS_LOG_FILE", "/etc/bu_log", 1);
    {
        char *av[] = {"/bin/butils", "logger", "hello", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0) return "logger";
    }
    (void)unlink("/etc/bu_log");
    (void)setenv("MICROS_LP_SPOOL", "/etc/bu_spool", 1);
    {
        char *av[] = {"/bin/butils", "lp", "-d", "p0", "/etc/bu_f1", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strstr(out, "request id is p0-") == NULL) return "lp";
    }
    (void)unlink("/etc/bu_spool");
    (void)setenv("MAIL", "/etc/bu_mbox", 1);
    {
        char *av1[] = {"/bin/butils", "mailx", "-s", "Hi", "root", NULL};
        if (run_cmd(av1, "msg\n", 4U, out, 1024U, &rc) != 0 || rc != 0) return "mailx_send";
        char *av2[] = {"/bin/butils", "mailx", "-H", "-f", "/etc/bu_mbox", NULL};
        if (run_cmd(av2, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strstr(out, "Hi") == NULL) return "mailx_read";
    }
    {
        char *av[] = {"/bin/butils", "kill", "-l", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strstr(out, "TERM") == NULL) return "kill_l";
    }
    {
        char *av[] = {"/bin/butils", "timeout", "5", "/bin/butils", "tput", "cols", NULL};
        if (run_cmd(av, NULL, 0, out, 1024U, &rc) != 0 || rc != 0 || strcmp(out, "80\n") != 0) return "timeout_tput";
    }
    return NULL;
}

int main(void)
{
    char *out = (char *)malloc(1024U);
    const char *err;

    if (out == NULL) {
        (void)puts("MICROS_POSIX_BASE_UTILS_PROBE_FAIL step=oom");
        return 1;
    }
    err = probe_text(out);
    if (err == NULL) err = probe_fmt(out);
    if (err == NULL) err = probe_sys(out);
    cleanup();
    free(out);
    if (err != NULL) {
        (void)printf("MICROS_POSIX_BASE_UTILS_PROBE_FAIL step=%s\n", err);
        (void)fflush(stdout);
        return 1;
    }
    (void)puts("MICROS_POSIX_BASE_UTILS_PROBE_PASS");
    (void)fflush(stdout);
    return 0;
}

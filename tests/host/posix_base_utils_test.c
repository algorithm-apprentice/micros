#define _POSIX_C_SOURCE 200809L

#include "user/posix_base_utils/bu_core.h"

#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_failures = 0;

#define EXPECT_TRUE(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                    \
            ++g_failures;                                                                      \
        }                                                                                      \
    } while (0)

#define EXPECT_STR_EQ(got, want)                                                               \
    do {                                                                                       \
        if (strcmp((got), (want)) != 0) {                                                      \
            fprintf(stderr, "FAIL %s:%d: got='%s' want='%s'\n", __FILE__, __LINE__,            \
                    (got), (want));                                                            \
            ++g_failures;                                                                      \
        }                                                                                      \
    } while (0)

static int run_io(
    int (*fn)(int, char **),
    char **argv,
    int argc,
    const char *stdin_data,
    char *stdout_buf,
    size_t stdout_cap
)
{
    char in_path[] = "/tmp/bu_in_XXXXXX";
    char out_path[] = "/tmp/bu_out_XXXXXX";
    int in_fd = mkstemp(in_path);
    int out_fd = mkstemp(out_path);
    int save_in, save_out, rc;

    if (in_fd < 0 || out_fd < 0) return -1;
    if (stdin_data != NULL && stdin_data[0] != '\0') {
        size_t len = strlen(stdin_data);
        if (write(in_fd, stdin_data, len) != (ssize_t)len) {
            close(in_fd); close(out_fd); unlink(in_path); unlink(out_path);
            return -1;
        }
    }
    (void)lseek(in_fd, 0, SEEK_SET);
    (void)fflush(stdout);
    (void)fflush(stderr);
    save_in = dup(STDIN_FILENO);
    save_out = dup(STDOUT_FILENO);
    (void)dup2(in_fd, STDIN_FILENO);
    (void)dup2(out_fd, STDOUT_FILENO);
    clearerr(stdin);
    clearerr(stdout);
    (void)fseek(stdin, 0, SEEK_SET);

    rc = fn(argc, argv);

    (void)fflush(stdout);
    (void)dup2(save_in, STDIN_FILENO);
    (void)dup2(save_out, STDOUT_FILENO);
    (void)close(save_in);
    (void)close(save_out);
    (void)close(in_fd);

    (void)lseek(out_fd, 0, SEEK_SET);
    {
        ssize_t n = read(out_fd, stdout_buf, stdout_cap - 1U);
        stdout_buf[n > 0 ? n : 0] = '\0';
    }
    (void)close(out_fd);
    (void)unlink(in_path);
    (void)unlink(out_path);
    return rc;
}

static void write_file(const char *path, const char *data)
{
    FILE *fp = fopen(path, "wb");
    EXPECT_TRUE(fp != NULL);
    if (fp != NULL) {
        (void)fwrite(data, 1U, strlen(data), fp);
        (void)fclose(fp);
    }
}

static void read_file(const char *path, char *buf, size_t cap)
{
    FILE *fp = fopen(path, "rb");
    EXPECT_TRUE(fp != NULL);
    buf[0] = '\0';
    if (fp != NULL) {
        size_t n = fread(buf, 1U, cap - 1U, fp);
        buf[n] = '\0';
        (void)fclose(fp);
    }
}

static void test_text_utils(void)
{
    char dir[] = "/tmp/bu_txt_XXXXXX";
    char f1[128], f2[128], pfile[128], out[1024];

    EXPECT_TRUE(mkdtemp(dir) != NULL);
    (void)snprintf(f1, sizeof(f1), "%s/f1", dir);
    (void)snprintf(f2, sizeof(f2), "%s/f2", dir);
    (void)snprintf(pfile, sizeof(pfile), "%s/p.diff", dir);

    /* comm */
    write_file(f1, "a\nb\nc\n");
    write_file(f2, "b\nc\nd\n");
    {
        char *av[] = {"comm", "-3", f1, f2, NULL};
        EXPECT_TRUE(run_io(bu_cmd_comm, av, 4, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "a\n\td\n");
    }

    /* join */
    write_file(f1, "1 alpha\n2 beta\n3 gamma\n");
    write_file(f2, "2 TWO\n3 THREE\n4 FOUR\n");
    {
        char *av[] = {"join", "-a", "1", "-e", "NONE", "-o", "0,1.2,2.2", f1, f2, NULL};
        EXPECT_TRUE(run_io(bu_cmd_join, av, 9, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "1 alpha NONE\n2 beta TWO\n3 gamma THREE\n");
    }

    /* paste */
    write_file(f1, "a\nb\n");
    write_file(f2, "1\n2\n");
    {
        char *av[] = {"paste", "-d", ":", f1, f2, NULL};
        EXPECT_TRUE(run_io(bu_cmd_paste, av, 5, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "a:1\nb:2\n");
        char *av2[] = {"paste", "-s", "-d", ",", f1, NULL};
        EXPECT_TRUE(run_io(bu_cmd_paste, av2, 5, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "a,b\n");
    }

    /* fold */
    {
        char *av[] = {"fold", "-s", "-w", "7", NULL};
        EXPECT_TRUE(run_io(bu_cmd_fold, av, 4, "hello world!\n", out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "hello \nworld!\n");
    }

    /* split */
    {
        char pref[128], p1[160], p2[160], buf[64];
        write_file(f1, "l1\nl2\nl3\n");
        (void)snprintf(pref, sizeof(pref), "%s/sp_", dir);
        char *av[] = {"split", "-l", "2", f1, pref, NULL};
        EXPECT_TRUE(run_io(bu_cmd_split, av, 5, NULL, out, sizeof(out)) == 0);
        (void)snprintf(p1, sizeof(p1), "%saa", pref);
        (void)snprintf(p2, sizeof(p2), "%sab", pref);
        read_file(p1, buf, sizeof(buf));
        EXPECT_STR_EQ(buf, "l1\nl2\n");
        read_file(p2, buf, sizeof(buf));
        EXPECT_STR_EQ(buf, "l3\n");
        (void)unlink(p1);
        (void)unlink(p2);
    }

    /* expand / unexpand */
    {
        char *av1[] = {"expand", "-t", "4", NULL};
        EXPECT_TRUE(run_io(bu_cmd_expand, av1, 3, "a\tb\n", out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "a   b\n");
        char *av2[] = {"unexpand", "-t", "4", NULL};
        EXPECT_TRUE(run_io(bu_cmd_unexpand, av2, 3, "    x   y\n", out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "\tx\ty\n");
        char *av3[] = {"unexpand", NULL};
        EXPECT_TRUE(run_io(bu_cmd_unexpand, av3, 1, "        x        y\n", out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "\tx        y\n");
    }

    /* pr */
    {
        char *av[] = {"pr", "-t", "-n", NULL};
        EXPECT_TRUE(run_io(bu_cmd_pr, av, 3, "first\nsecond\n", out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "    1\tfirst\n    2\tsecond\n");
    }

    /* tsort */
    {
        char *av[] = {"tsort", NULL};
        EXPECT_TRUE(run_io(bu_cmd_tsort, av, 1, "b c\na b\n", out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "a\nb\nc\n");
    }

    /* patch */
    {
        char buf[128];
        write_file(f1, "one\ntwo\nthree\n");
        write_file(pfile, "--- a/f1\n+++ b/f1\n@@ -1,3 +1,3 @@\n one\n-two\n+TWO\n three\n");
        char *av[] = {"patch", "-i", pfile, f1, NULL};
        EXPECT_TRUE(run_io(bu_cmd_patch, av, 4, NULL, out, sizeof(out)) == 0);
        read_file(f1, buf, sizeof(buf));
        EXPECT_STR_EQ(buf, "one\nTWO\nthree\n");
        char *av_r[] = {"patch", "-R", "-i", pfile, f1, NULL};
        EXPECT_TRUE(run_io(bu_cmd_patch, av_r, 5, NULL, out, sizeof(out)) == 0);
        read_file(f1, buf, sizeof(buf));
        EXPECT_STR_EQ(buf, "one\ntwo\nthree\n");
    }

    (void)unlink(f1);
    (void)unlink(f2);
    (void)unlink(pfile);
    (void)rmdir(dir);
}

static void test_fmt_utils(void)
{
    char out[1024];

    /* cksum: POSIX empty string CRC is 4294967295 0; "123456789" is 930766865 9 */
    {
        char *av[] = {"cksum", NULL};
        EXPECT_TRUE(run_io(bu_cmd_cksum, av, 1, "", out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "4294967295 0\n");
        EXPECT_TRUE(run_io(bu_cmd_cksum, av, 1, "123456789", out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "930766865 9\n");
    }

    /* od */
    {
        char *av[] = {"od", "-A", "n", "-t", "x1", NULL};
        EXPECT_TRUE(run_io(bu_cmd_od, av, 5, "AB", out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, " 41 42\n");
    }

    /* dd */
    {
        char *av[] = {"dd", "bs=4", "count=2", "conv=ucase", NULL};
        EXPECT_TRUE(run_io(bu_cmd_dd, av, 4, "hello world", out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "HELLO WO");
    }

    /* iconv */
    {
        char *av[] = {"iconv", "-f", "UTF-8", "-t", "ISO-8859-1", NULL};
        EXPECT_TRUE(run_io(bu_cmd_iconv, av, 5, "caf\xC3\xA9", out, sizeof(out)) == 0);
        EXPECT_TRUE((unsigned char)out[3] == 0xE9U && out[4] == '\0');
    }

    /* printf */
    {
        char *av[] = {"printf", "%s=%04x\\n", "v", "255", "w", "16", NULL};
        EXPECT_TRUE(run_io(bu_cmd_printf, av, 6, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "v=00ff\nw=0010\n");
    }

    /* expr */
    {
        char *av1[] = {"expr", "2", "+", "3", "*", "4", NULL};
        EXPECT_TRUE(run_io(bu_cmd_expr, av1, 6, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "14\n");
        char *av2[] = {"expr", "abc123def", ":", "[a-z]*\\([0-9]*\\)", NULL};
        EXPECT_TRUE(run_io(bu_cmd_expr, av2, 4, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "123\n");
    }

    /* date */
    {
        char *av[] = {"date", "-u", "+%Y", NULL};
        EXPECT_TRUE(run_io(bu_cmd_date, av, 3, NULL, out, sizeof(out)) == 0);
        EXPECT_TRUE(strlen(out) == 5 && out[4] == '\n');
    }

    /* test / [ */
    {
        char *av1[] = {"test", "5", "-gt", "3", "-a", "ab", "=", "ab", NULL};
        EXPECT_TRUE(bu_cmd_test(8, av1) == 0);
        char *av2[] = {"[", "!", "-z", "x", "]", NULL};
        EXPECT_TRUE(bu_cmd_test(5, av2) == 0);
        char *av3[] = {"[", "2", "-eq", "3", "]", NULL};
        EXPECT_TRUE(bu_cmd_test(5, av3) == 1);
    }
}

static void test_sys_utils(void)
{
    char dir[] = "/tmp/bu_sys_XXXXXX";
    char fpath[128], lpath[128], fifo[128], mbox[128], spool[128], logf[128], out[1024];

    EXPECT_TRUE(mkdtemp(dir) != NULL);
    (void)snprintf(fpath, sizeof(fpath), "%s/sample.txt", dir);
    (void)snprintf(lpath, sizeof(lpath), "%s/link.txt", dir);
    (void)snprintf(fifo, sizeof(fifo), "%s/pipe0", dir);
    (void)snprintf(mbox, sizeof(mbox), "%s/mbox", dir);
    (void)snprintf(spool, sizeof(spool), "%s/spool", dir);
    (void)snprintf(logf, sizeof(logf), "%s/syslog", dir);

    write_file(fpath, "hello posix\n");
    EXPECT_TRUE(symlink(fpath, lpath) == 0);

    /* uname, getconf, locale, localedef, logname, who, tabs, tput */
    {
        char *av1[] = {"uname", "-s", NULL};
        EXPECT_TRUE(run_io(bu_cmd_uname, av1, 2, NULL, out, sizeof(out)) == 0 && out[0] != '\0');
        char *av2[] = {"getconf", "PATH", NULL};
        EXPECT_TRUE(run_io(bu_cmd_getconf, av2, 2, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "/bin:/usr/bin\n");
        char *av3[] = {"getconf", "_POSIX_VERSION", NULL};
        EXPECT_TRUE(run_io(bu_cmd_getconf, av3, 2, NULL, out, sizeof(out)) == 0 && atoi(out) > 200000);
        char *av4[] = {"locale", "-a", NULL};
        EXPECT_TRUE(run_io(bu_cmd_locale, av4, 2, NULL, out, sizeof(out)) == 0 && strstr(out, "C.UTF-8") != NULL);
        char *av5[] = {"localedef", "-f", "UTF-8", "C.UTF-8", NULL};
        EXPECT_TRUE(bu_cmd_localedef(4, av5) == 0);
        char *av6[] = {"logname", NULL};
        EXPECT_TRUE(run_io(bu_cmd_logname, av6, 1, NULL, out, sizeof(out)) == 0 && out[0] != '\0');
        char *av7[] = {"who", "-q", NULL};
        EXPECT_TRUE(run_io(bu_cmd_who, av7, 2, NULL, out, sizeof(out)) == 0 && strstr(out, "# users=1") != NULL);
        char *av8[] = {"tabs", "-4", NULL};
        EXPECT_TRUE(run_io(bu_cmd_tabs, av8, 2, NULL, out, sizeof(out)) == 0 && strstr(out, "\033[3g") != NULL);
        char *av9[] = {"tput", "cols", NULL};
        EXPECT_TRUE(run_io(bu_cmd_tput, av9, 2, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "80\n");
    }

    /* readlink, realpath, file, df, du, mkfifo, pathchk, chown/chgrp, kill -l, tty */
    {
        char *av1[] = {"readlink", lpath, NULL};
        EXPECT_TRUE(run_io(bu_cmd_readlink, av1, 2, NULL, out, sizeof(out)) == 0);
        EXPECT_TRUE(strncmp(out, fpath, strlen(fpath)) == 0);
        char *av2[] = {"realpath", lpath, NULL};
        EXPECT_TRUE(run_io(bu_cmd_realpath, av2, 2, NULL, out, sizeof(out)) == 0);
        EXPECT_TRUE(strstr(out, "sample.txt") != NULL);
        char *av3[] = {"file", "-b", fpath, NULL};
        EXPECT_TRUE(run_io(bu_cmd_file, av3, 3, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "ASCII text\n");
        char *av4[] = {"df", "-k", dir, NULL};
        EXPECT_TRUE(run_io(bu_cmd_df, av4, 3, NULL, out, sizeof(out)) == 0 && strstr(out, "1024-blocks") != NULL);
        char *av5[] = {"du", "-s", dir, NULL};
        EXPECT_TRUE(run_io(bu_cmd_du, av5, 3, NULL, out, sizeof(out)) == 0 && strstr(out, dir) != NULL);
        char *av6[] = {"mkfifo", fifo, NULL};
        EXPECT_TRUE(bu_cmd_mkfifo(2, av6) == 0);
        struct stat st;
        EXPECT_TRUE(stat(fifo, &st) == 0 && S_ISFIFO(st.st_mode));
        char *av7[] = {"pathchk", "-p", "-P", "ok_file.txt", NULL};
        EXPECT_TRUE(bu_cmd_pathchk(4, av7) == 0);
        char *av8[] = {"pathchk", "-P", "-bad", NULL};
        EXPECT_TRUE(bu_cmd_pathchk(3, av8) == 1);
        char uid_s[32], gid_s[32];
        (void)snprintf(uid_s, sizeof(uid_s), "%lu", (unsigned long)getuid());
        (void)snprintf(gid_s, sizeof(gid_s), "%lu", (unsigned long)getgid());
        char *av9[] = {"chown", uid_s, fpath, NULL};
        EXPECT_TRUE(bu_cmd_chown(3, av9) == 0);
        char *av10[] = {"chgrp", gid_s, fpath, NULL};
        EXPECT_TRUE(bu_cmd_chgrp(3, av10) == 0);
        char *av11[] = {"kill", "-l", NULL};
        EXPECT_TRUE(run_io(bu_cmd_kill, av11, 2, NULL, out, sizeof(out)) == 0 && strstr(out, "TERM") != NULL);
        char *av12[] = {"tty", "-s", NULL};
        (void)run_io(bu_cmd_tty, av12, 2, NULL, out, sizeof(out));
    }

    /* logger, lp, mailx */
    {
        char buf[256];
        (void)setenv("MICROS_LOG_FILE", logf, 1);
        char *av1[] = {"logger", "posix", "log", "entry", NULL};
        EXPECT_TRUE(bu_cmd_logger(4, av1) == 0);
        read_file(logf, buf, sizeof(buf));
        EXPECT_STR_EQ(buf, "posix log entry\n");

        (void)setenv("MICROS_LP_SPOOL", spool, 1);
        char *av2[] = {"lp", "-d", "pr0", fpath, NULL};
        EXPECT_TRUE(run_io(bu_cmd_lp, av2, 4, NULL, out, sizeof(out)) == 0);
        EXPECT_TRUE(strstr(out, "request id is pr0-") != NULL);
        read_file(spool, buf, sizeof(buf));
        EXPECT_STR_EQ(buf, "hello posix\n");

        (void)setenv("MAIL", mbox, 1);
        char *av3[] = {"mailx", "-s", "Greeting", "alice", NULL};
        EXPECT_TRUE(run_io(bu_cmd_mailx, av3, 4, "Body text\n", out, sizeof(out)) == 0);
        char *av4[] = {"mailx", "-H", "-f", mbox, NULL};
        EXPECT_TRUE(run_io(bu_cmd_mailx, av4, 4, NULL, out, sizeof(out)) == 0);
        EXPECT_TRUE(strstr(out, "Greeting") != NULL);
    }

    /* timeout & time & renice */
    {
        char *av1[] = {"timeout", "2", "/bin/true", NULL};
        EXPECT_TRUE(bu_cmd_timeout(3, av1) == 0);
        char *av2[] = {"timeout", "0.05", "/bin/sleep", "2", NULL};
        EXPECT_TRUE(bu_cmd_timeout(4, av2) == 124);
        char *av3[] = {"time", "-p", "/bin/true", NULL};
        EXPECT_TRUE(bu_cmd_time(3, av3) == 0);
        char pid_s[32];
        (void)snprintf(pid_s, sizeof(pid_s), "%ld", (long)getpid());
        char *av4[] = {"renice", "-n", "0", pid_s, NULL};
        EXPECT_TRUE(bu_cmd_renice(4, av4) == 0);
    }

    (void)unlink(fpath);
    (void)unlink(lpath);
    (void)unlink(fifo);
    (void)unlink(mbox);
    (void)unlink(spool);
    (void)unlink(logf);
    (void)rmdir(dir);
}

int main(void)
{
    (void)setvbuf(stdin, NULL, _IONBF, 0);
    test_text_utils();
    test_fmt_utils();
    test_sys_utils();

    if (g_failures != 0) {
        fprintf(stderr, "posix_base_utils_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("posix_base_utils_test: all assertions passed\n");
    return 0;
}

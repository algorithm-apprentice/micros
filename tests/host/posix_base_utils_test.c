#define _XOPEN_SOURCE 700

#include "user/posix_base_utils/bu_core.h"

#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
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

        /* Patch deleting a "-- ..." line and adding a "++ ..." line + normal diff */
        write_file(f1, "a\n-- old\nb\n");
        write_file(pfile, "--- a/f1\n+++ b/f1\n@@ -1,3 +1,3 @@\n a\n--- old\n+++ new\n b\n");
        EXPECT_TRUE(run_io(bu_cmd_patch, av, 4, NULL, out, sizeof(out)) == 0);
        read_file(f1, buf, sizeof(buf));
        EXPECT_STR_EQ(buf, "a\n++ new\nb\n");

        write_file(f1, "alpha\nbeta\n");
        write_file(pfile, "2c2\n< beta\n---\n> BETA\n");
        EXPECT_TRUE(run_io(bu_cmd_patch, av, 4, NULL, out, sizeof(out)) == 0);
        read_file(f1, buf, sizeof(buf));
        EXPECT_STR_EQ(buf, "alpha\nBETA\n");
    }

    /* unexpand single-space rule & \b at col 0 */
    {
        char *av[] = {"unexpand", "-t", "2", NULL};
        EXPECT_TRUE(run_io(bu_cmd_unexpand, av, 3, "a  b\n", out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "a  b\n");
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

    /* test / [ including POSIX 1-arg and 3-arg disambiguation */
    {
        char *av1[] = {"test", "5", "-gt", "3", "-a", "ab", "=", "ab", NULL};
        EXPECT_TRUE(bu_cmd_test(8, av1) == 0);
        char *av2[] = {"[", "!", "-z", "x", "]", NULL};
        EXPECT_TRUE(bu_cmd_test(5, av2) == 0);
        char *av3[] = {"[", "2", "-eq", "3", "]", NULL};
        EXPECT_TRUE(bu_cmd_test(5, av3) == 1);
        char *av4[] = {"test", "(", NULL};
        EXPECT_TRUE(bu_cmd_test(2, av4) == 0);
        char *av5[] = {"test", "!", NULL};
        EXPECT_TRUE(bu_cmd_test(2, av5) == 0);
        char *av6[] = {"[", "!", "=", "!", "]", NULL};
        EXPECT_TRUE(bu_cmd_test(5, av6) == 0);
        char *av7[] = {"[", "(", "=", "(", "]", NULL};
        EXPECT_TRUE(bu_cmd_test(5, av7) == 0);
    }

    /* Regressions: printf stack-bounds & negative .* precision; expr ^-BRE, ""|"", short-circuit; od -t validation */
    {
        char *av1[] = {"printf", "%.*s", "-5", "abc", NULL};
        EXPECT_TRUE(run_io(bu_cmd_printf, av1, 4, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "abc");
        char *av2[] = {"printf", "%*d", "-4", "7", NULL};
        EXPECT_TRUE(run_io(bu_cmd_printf, av2, 4, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "7   ");
        char *av3[] = {"expr", "abc", ":", "^ab", NULL};
        EXPECT_TRUE(run_io(bu_cmd_expr, av3, 4, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "2\n");
        char *av4[] = {"expr", "", "|", "", NULL};
        EXPECT_TRUE(run_io(bu_cmd_expr, av4, 4, NULL, out, sizeof(out)) == 1);
        EXPECT_STR_EQ(out, "0\n");
        char *av5[] = {"expr", "1", "|", "1", "/", "0", NULL};
        EXPECT_TRUE(run_io(bu_cmd_expr, av5, 6, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "1\n");
        char *av6[] = {"od", "-t", "f4", NULL};
        EXPECT_TRUE(run_io(bu_cmd_od, av6, 3, "abcd", out, sizeof(out)) == 1);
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
        char want_path[128];
        EXPECT_TRUE(confstr(_CS_PATH, want_path, sizeof(want_path)) > 0);
        EXPECT_TRUE(run_io(bu_cmd_getconf, av2, 2, NULL, out, sizeof(out)) == 0);
        EXPECT_TRUE(strncmp(out, want_path, strlen(want_path)) == 0 && out[strlen(want_path)] == '\n');
        char *av3[] = {"getconf", "_POSIX_VERSION", NULL};
        EXPECT_TRUE(run_io(bu_cmd_getconf, av3, 2, NULL, out, sizeof(out)) == 0 && atoi(out) > 200000);
        char *av_gc4[] = {"getconf", "_POSIX_SPAWN", NULL};
        EXPECT_TRUE(run_io(bu_cmd_getconf, av_gc4, 2, NULL, out, sizeof(out)) == 0);
        char *av_gc5[] = {"getconf", "_POSIX_FSYNC", NULL};
        EXPECT_TRUE(run_io(bu_cmd_getconf, av_gc5, 2, NULL, out, sizeof(out)) == 0);
        char *av_gc6[] = {"getconf", "_XOPEN_UNIX", NULL};
        EXPECT_TRUE(run_io(bu_cmd_getconf, av_gc6, 2, NULL, out, sizeof(out)) == 0);
        char *av_gc7[] = {"getconf", "HOST_NAME_MAX", NULL};
        EXPECT_TRUE(run_io(bu_cmd_getconf, av_gc7, 2, NULL, out, sizeof(out)) == 0 && atoi(out) >= 64);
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
        {
            struct statvfs sv;
            unsigned long long total_k = 0, used_k = 0, avail_k = 0;
            EXPECT_TRUE(statvfs(dir, &sv) == 0);
            const char *nl = strchr(out, '\n');
            EXPECT_TRUE(nl != NULL && sscanf(nl + 1, "%*s %llu %llu %llu", &total_k, &used_k, &avail_k) == 3);
            unsigned long long exp_total = (unsigned long long)sv.f_blocks * ((unsigned long long)(sv.f_frsize ? sv.f_frsize : sv.f_bsize) / 1024ULL);
            EXPECT_TRUE(total_k == exp_total && total_k > 0);
            char *av4_bad[] = {"df", "/no_such_df_path_xyz", NULL};
            EXPECT_TRUE(run_io(bu_cmd_df, av4_bad, 2, NULL, out, sizeof(out)) == 1);
        }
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

        /* logger -t / -p flag parsing and error handling */
        char *av1_tp[] = {"logger", "-t", "audit", "-p", "AUTH.WARN", "tagged", "msg", NULL};
        EXPECT_TRUE(bu_cmd_logger(7, av1_tp) == 0);
        read_file(logf, buf, sizeof(buf));
        EXPECT_TRUE(strstr(buf, "tagged msg\n") != NULL);
        char *av1_badp[] = {"logger", "-p", "bogus.pri", "x", NULL};
        EXPECT_TRUE(bu_cmd_logger(4, av1_badp) == 1);
        char *av1_misp[] = {"logger", "-p", NULL};
        EXPECT_TRUE(bu_cmd_logger(2, av1_misp) == 1);
        char *av1_mist[] = {"logger", "-t", NULL};
        EXPECT_TRUE(bu_cmd_logger(2, av1_mist) == 1);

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
        char *av5[] = {"mailx", "-e", "-f", mbox, NULL};
        EXPECT_TRUE(run_io(bu_cmd_mailx, av5, 4, NULL, out, sizeof(out)) == 0 && out[0] == '\0');

        /* lp -n 2 with stdin */
        (void)unlink(spool);
        char *av6[] = {"lp", "-n", "2", NULL};
        EXPECT_TRUE(run_io(bu_cmd_lp, av6, 3, "LINE\n", out, sizeof(out)) == 0);
        read_file(spool, buf, sizeof(buf));
        EXPECT_STR_EQ(buf, "LINE\nLINE\n");
    }

    /* Regression checks: kill -l all signals + invalid, getconf error, realpath trailing slash,
     * locale charmap, timeout 0/nan, stty on PTY, nohup/nice/newgrp in forked children */
    {
        char *av_k1[] = {"kill", "-l", "11", NULL};
        EXPECT_TRUE(run_io(bu_cmd_kill, av_k1, 3, NULL, out, sizeof(out)) == 0);
        EXPECT_STR_EQ(out, "SEGV\n");
        char *av_k2[] = {"kill", "-l", "9999", NULL};
        EXPECT_TRUE(run_io(bu_cmd_kill, av_k2, 3, NULL, out, sizeof(out)) == 1);
        char *av_gc[] = {"getconf", "NAME_MAX", "/no_such_dir_xyz", NULL};
        EXPECT_TRUE(run_io(bu_cmd_getconf, av_gc, 3, NULL, out, sizeof(out)) == 1);
        char fslash[140];
        (void)snprintf(fslash, sizeof(fslash), "%s/", fpath);
        char *av_rp[] = {"realpath", fslash, NULL};
        EXPECT_TRUE(run_io(bu_cmd_realpath, av_rp, 2, NULL, out, sizeof(out)) == 1);
        char *av_lc[] = {"locale", "charmap", NULL};
        EXPECT_TRUE(run_io(bu_cmd_locale, av_lc, 2, NULL, out, sizeof(out)) == 0 && out[0] != '\0');
        char *av_t0[] = {"timeout", "0", "/bin/true", NULL};
        EXPECT_TRUE(bu_cmd_timeout(3, av_t0) == 0);
        char *av_tnan[] = {"timeout", "nan", "/bin/true", NULL};
        EXPECT_TRUE(bu_cmd_timeout(3, av_tnan) == 125);

        /* stty round-trip -g on a real PTY */
        int ptm = posix_openpt(O_RDWR | O_NOCTTY);
        if (ptm >= 0 && grantpt(ptm) == 0 && unlockpt(ptm) == 0) {
            const char *sname = ptsname(ptm);
            int pts = sname != NULL ? open(sname, O_RDWR | O_NOCTTY) : -1;
            if (pts >= 0) {
                int sv_in = dup(STDIN_FILENO);
                int sv_out = dup(STDOUT_FILENO);
                char g_out[256];
                char out_p[] = "/tmp/bu_stty_XXXXXX";
                int ofd = mkstemp(out_p);
                if (ofd >= 0) {
                    (void)dup2(pts, STDIN_FILENO);
                    (void)dup2(ofd, STDOUT_FILENO);
                    char *av_g[] = {"stty", "-g", NULL};
                    EXPECT_TRUE(bu_cmd_stty(2, av_g) == 0);
                    (void)fflush(stdout);
                    (void)lseek(ofd, 0, SEEK_SET);
                    ssize_t n = read(ofd, g_out, sizeof(g_out) - 1U);
                    g_out[n > 0 ? n : 0] = '\0';
                    if (n > 0 && g_out[n - 1] == '\n') g_out[n - 1] = '\0';
                    char *av_raw[] = {"stty", "-echo", NULL};
                    EXPECT_TRUE(bu_cmd_stty(2, av_raw) == 0);
                    char *av_rest[] = {"stty", g_out, NULL};
                    EXPECT_TRUE(bu_cmd_stty(2, av_rest) == 0);
                    (void)dup2(sv_in, STDIN_FILENO);
                    (void)dup2(sv_out, STDOUT_FILENO);
                    (void)close(ofd);
                    (void)unlink(out_p);
                }
                (void)close(sv_in);
                (void)close(sv_out);
                (void)close(pts);
            }
            (void)close(ptm);
        }

        /* nohup, nice, newgrp via forked children */
        {
            pid_t pid = fork();
            if (pid == 0) {
                char *av[] = {"nohup", "/bin/true", NULL};
                _exit(bu_cmd_nohup(2, av));
            }
            int st = 0;
            EXPECT_TRUE(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
        }
        {
            int pfd[2];
            EXPECT_TRUE(pipe(pfd) == 0);
            int base_nice = getpriority(PRIO_PROCESS, 0);
            pid_t pid = fork();
            if (pid == 0) {
                (void)close(pfd[0]);
                (void)dup2(pfd[1], STDOUT_FILENO);
                (void)close(pfd[1]);
                char *av[] = {"nice", "-n", "5", "/bin/sh", "-c", "echo ok; exec sleep 5", NULL};
                _exit(bu_cmd_nice(6, av));
            }
            (void)close(pfd[1]);
            char line[16] = {0};
            ssize_t r = read(pfd[0], line, sizeof(line) - 1U);
            (void)close(pfd[0]);
            EXPECT_TRUE(r >= 2 && strncmp(line, "ok", 2) == 0);
            int child_nice = getpriority(PRIO_PROCESS, (id_t)pid);
            int exp_nice = base_nice + 5 > 19 ? 19 : base_nice + 5;
            EXPECT_TRUE(child_nice == exp_nice);
            (void)kill(pid, SIGKILL);
            int st = 0;
            EXPECT_TRUE(waitpid(pid, &st, 0) == pid);
        }
        {
            pid_t pid = fork();
            if (pid == 0) {
                (void)setenv("SHELL", "/bin/true", 1);
                char *av[] = {"newgrp", NULL};
                _exit(bu_cmd_newgrp(1, av));
            }
            int st = 0;
            EXPECT_TRUE(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
        }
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
        int pfd[2];
        EXPECT_TRUE(pipe(pfd) == 0);
        pid_t rpid = fork();
        if (rpid == 0) {
            char b;
            (void)close(pfd[1]);
            (void)read(pfd[0], &b, 1);
            (void)close(pfd[0]);
            _exit(0);
        }
        (void)close(pfd[0]);
        int before_n = getpriority(PRIO_PROCESS, (id_t)rpid);
        (void)snprintf(pid_s, sizeof(pid_s), "%ld", (long)rpid);
        char *av4[] = {"renice", "-n", "3", "-p", pid_s, NULL};
        EXPECT_TRUE(bu_cmd_renice(5, av4) == 0);
        int after_n = getpriority(PRIO_PROCESS, (id_t)rpid);
        int exp_n = before_n + 3 > 19 ? 19 : before_n + 3;
        EXPECT_TRUE(after_n == exp_n);
        char *av4_bad[] = {"renice", "-n", "1", "-p", "999999", NULL};
        EXPECT_TRUE(bu_cmd_renice(5, av4_bad) == 1);
        /* Overflow-safe large positive increment clamps cleanly to 19 without UB. */
        char *av4_huge[] = {"renice", "-n", "9223372036854775807", "-p", pid_s, NULL};
        EXPECT_TRUE(bu_cmd_renice(5, av4_huge) == 0);
        EXPECT_TRUE(getpriority(PRIO_PROCESS, (id_t)rpid) == 19);
        /* Non-root renice -u root must not silently retarget caller via who==0. */
        if (getuid() != 0) {
            char *av4_root[] = {"renice", "-n", "5", "-u", "root", NULL};
            EXPECT_TRUE(bu_cmd_renice(5, av4_root) == 1);
        }
        (void)close(pfd[1]);
        int rst = 0;
        EXPECT_TRUE(waitpid(rpid, &rst, 0) == rpid);
    }

    (void)unlink(fpath);
    (void)unlink(lpath);
    (void)unlink(fifo);
    (void)unlink(mbox);
    (void)unlink(spool);
    (void)unlink(logf);
    (void)rmdir(dir);
}

#include <errno.h>
#include <sys/mount.h>

struct mock_mount_call {
    char source[128];
    char target[128];
    char fstype[32];
    unsigned long flags;
    char data[64];
};

static struct mock_mount_call g_mock_mounts[8];
static size_t g_mock_mount_count = 0U;
static int g_mock_mount_errno = 0;
static char g_mock_umount_target[128];
static int g_mock_umount_flags = 0;
static size_t g_mock_umount_count = 0U;
static int g_mock_umount_errno = 0;

static int mock_mount_cb(
    const char *source, const char *target, const char *fstype,
    unsigned long flags, const void *data
)
{
    if (g_mock_mount_errno != 0) {
        errno = g_mock_mount_errno;
        return -1;
    }
    if (g_mock_mount_count < 8U) {
        struct mock_mount_call *c = &g_mock_mounts[g_mock_mount_count++];
        memset(c, 0, sizeof(*c));
        (void)snprintf(c->source, sizeof(c->source), "%s", source != NULL ? source : "");
        (void)snprintf(c->target, sizeof(c->target), "%s", target != NULL ? target : "");
        (void)snprintf(c->fstype, sizeof(c->fstype), "%s", fstype != NULL ? fstype : "");
        c->flags = flags;
        (void)snprintf(c->data, sizeof(c->data), "%s", data != NULL ? (const char *)data : "");
    }
    return 0;
}

static int mock_umount2_cb(const char *target, int flags)
{
    if (g_mock_umount_errno != 0) {
        errno = g_mock_umount_errno;
        return -1;
    }
    ++g_mock_umount_count;
    (void)snprintf(g_mock_umount_target, sizeof(g_mock_umount_target), "%s", target != NULL ? target : "");
    g_mock_umount_flags = flags;
    return 0;
}

static void test_mount_utils(void)
{
    char dir[128];
    char pm_path[192];
    char fs_path[192];
    char out[2048];
    unsigned long flags = 0UL;
    char data[64] = {0};

    (void)snprintf(dir, sizeof(dir), "/tmp/micros_bu_mnt_%ld", (long)getpid());
    (void)mkdir(dir, 0755);
    (void)snprintf(pm_path, sizeof(pm_path), "%s/mounts", dir);
    (void)snprintf(fs_path, sizeof(fs_path), "%s/fstab", dir);

    write_file(
        pm_path,
        "mfs / mfs rw 0 0\n"
        "devfs /dev devfs rw 0 0\n"
        "proc /proc proc ro 0 0\n"
        "tmpfs /already tmpfs rw,nosuid,size=32k 0 0\n"
    );
    write_file(
        fs_path,
        "# comment line\n"
        "\n"
        "mfs / mfs rw 0 0\n"
        "tmpfs /already tmpfs size=32k 0 0\n"
        "tmpfs /skipped tmpfs noauto,size=16k 0 0\n"
        "tmpfs /run tmpfs auto,size=64k,nosuid,nodev,noexec 0 0\n"
        "/etc /mnt/etc none bind,ro 0 0\n"
    );

    /* Option parser: valid combos + negation + unknown rejection */
    EXPECT_TRUE(bu_mount_parse_options("ro,nosuid,nodev,noexec,size=48k", &flags, data, sizeof(data)));
    EXPECT_TRUE(flags == (MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC));
    EXPECT_STR_EQ(data, "size=48k");
    EXPECT_TRUE(bu_mount_parse_options("rw,exec,dev,suid", &flags, data, sizeof(data)));
    EXPECT_TRUE(flags == 0UL);
    EXPECT_TRUE(!bu_mount_parse_options("bogusopt", &flags, data, sizeof(data)));

    bu_mount_test_set_hooks(mock_mount_cb, mock_umount2_cb, pm_path, fs_path);

    /* mount (no args) lists active mounts from /proc/mounts */
    {
        char *av[] = {"mount", NULL};
        EXPECT_TRUE(run_io(bu_cmd_mount, av, 1, NULL, out, sizeof(out)) == 0);
        EXPECT_TRUE(strstr(out, "mfs on / type mfs (rw)") != NULL);
        EXPECT_TRUE(strstr(out, "tmpfs on /already type tmpfs (rw,nosuid,size=32k)") != NULL);
    }
    /* mount -t tmpfs -o size=32k,noexec tmpfs /mnt */
    g_mock_mount_count = 0U;
    g_mock_mount_errno = 0;
    {
        char *av[] = {"mount", "-t", "tmpfs", "-o", "size=32k,noexec,nosuid", "tmpfs", "/mnt", NULL};
        EXPECT_TRUE(bu_cmd_mount(7, av) == 0 && g_mock_mount_count == 1U);
        EXPECT_STR_EQ(g_mock_mounts[0].source, "tmpfs");
        EXPECT_STR_EQ(g_mock_mounts[0].target, "/mnt");
        EXPECT_STR_EQ(g_mock_mounts[0].fstype, "tmpfs");
        EXPECT_TRUE(g_mock_mounts[0].flags == (MS_NOEXEC | MS_NOSUID));
        EXPECT_STR_EQ(g_mock_mounts[0].data, "size=32k");
    }
    /* mount --bind -r /etc /mnt/etc */
    g_mock_mount_count = 0U;
    {
        char *av[] = {"mount", "--bind", "-r", "/etc", "/mnt/etc", NULL};
        EXPECT_TRUE(bu_cmd_mount(5, av) == 0 && g_mock_mount_count == 1U);
        EXPECT_STR_EQ(g_mock_mounts[0].source, "/etc");
        EXPECT_STR_EQ(g_mock_mounts[0].target, "/mnt/etc");
        EXPECT_TRUE(g_mock_mounts[0].flags == (MS_BIND | MS_RDONLY));
    }
    /* mount -o remount,ro /mnt */
    g_mock_mount_count = 0U;
    {
        char *av[] = {"mount", "-o", "remount,ro", "/mnt", NULL};
        EXPECT_TRUE(bu_cmd_mount(4, av) == 0 && g_mock_mount_count == 1U);
        EXPECT_STR_EQ(g_mock_mounts[0].target, "/mnt");
        EXPECT_TRUE(g_mock_mounts[0].flags == (MS_REMOUNT | MS_RDONLY));
    }
    /* mount -a skips comments, /, and already-mounted /already; mounts /run and /mnt/etc */
    g_mock_mount_count = 0U;
    {
        char *av[] = {"mount", "-a", NULL};
        EXPECT_TRUE(bu_cmd_mount(2, av) == 0 && g_mock_mount_count == 2U);
        EXPECT_STR_EQ(g_mock_mounts[0].target, "/run");
        EXPECT_STR_EQ(g_mock_mounts[0].fstype, "tmpfs");
        EXPECT_TRUE(g_mock_mounts[0].flags == (MS_NOSUID | MS_NODEV | MS_NOEXEC));
        EXPECT_STR_EQ(g_mock_mounts[0].data, "size=64k");
        EXPECT_STR_EQ(g_mock_mounts[1].source, "/etc");
        EXPECT_STR_EQ(g_mock_mounts[1].target, "/mnt/etc");
        EXPECT_TRUE(g_mock_mounts[1].flags == (MS_BIND | MS_RDONLY));
    }
    /* Error paths: missing fstype, unknown flag, kernel errno */
    {
        char *av_nofs[] = {"mount", "src", "/mnt", NULL};
        char *av_bad[] = {"mount", "-Z", NULL};
        EXPECT_TRUE(bu_cmd_mount(3, av_nofs) == 1);
        EXPECT_TRUE(bu_cmd_mount(2, av_bad) == 1);
        g_mock_mount_errno = EPERM;
        char *av_perm[] = {"mount", "-t", "tmpfs", "tmpfs", "/mnt", NULL};
        EXPECT_TRUE(bu_cmd_mount(5, av_perm) == 1);
        g_mock_mount_errno = 0;
    }
    /* umount normal, -f, bad flag, EBUSY */
    g_mock_umount_count = 0U;
    g_mock_umount_errno = 0;
    {
        char *av[] = {"umount", "/run", NULL};
        EXPECT_TRUE(bu_cmd_umount(2, av) == 0 && g_mock_umount_count == 1U);
        EXPECT_STR_EQ(g_mock_umount_target, "/run");
        EXPECT_TRUE(g_mock_umount_flags == 0);
        char *av_f[] = {"umount", "-f", "/run", NULL};
        EXPECT_TRUE(bu_cmd_umount(3, av_f) == 0 && g_mock_umount_flags == MNT_FORCE);
        char *av_bad[] = {"umount", "-Z", "/run", NULL};
        EXPECT_TRUE(bu_cmd_umount(3, av_bad) == 1);
        g_mock_umount_errno = EBUSY;
        EXPECT_TRUE(bu_cmd_umount(2, av) == 1);
        g_mock_umount_errno = 0;
    }

    bu_mount_test_set_hooks(NULL, NULL, NULL, NULL);
    (void)unlink(pm_path);
    (void)unlink(fs_path);
    (void)rmdir(dir);
}

int main(void)
{
    (void)setvbuf(stdin, NULL, _IONBF, 0);
    test_text_utils();
    test_fmt_utils();
    test_sys_utils();
    test_mount_utils();

    if (g_failures != 0) {
        fprintf(stderr, "posix_base_utils_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("posix_base_utils_test: all assertions passed\n");
    return 0;
}

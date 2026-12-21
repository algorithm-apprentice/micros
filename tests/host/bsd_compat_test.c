#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utime.h>
#include <wchar.h>

#include "include/bsd/err.h"
#include "include/bsd/fts.h"
#include "include/bsd/getopt.h"
#include "include/bsd/paths.h"
#include "include/bsd/sys/event.h"
#include "include/bsd/sys/extattr.h"
#include "include/bsd/sys/queue.h"
#include "include/bsd/sys/sysctl.h"
#include "include/bsd/sysexits.h"
#include "include/bsd/term.h"
#include "include/bsd/tzfile.h"
#include "include/bsd/util.h"
#include "include/bsd/vis.h"

#define HN_DECIMAL      0x01
#define HN_NOSPACE      0x02
#define HN_B            0x04
#define HN_DIVISOR_1000 0x08
#define HN_GETSCALE     0x10
#define HN_AUTOSCALE    0x20

extern int uid_from_user(const char *name, uid_t *uid);
extern int gid_from_group(const char *name, gid_t *gid);
extern char *getbsize(int *headerlenp, long *blocksizep);
extern int humanize_number(
    char *buf, size_t len, int64_t bytes, const char *suffix, int scale, int flags
);
extern long long strsuftollx(
    const char *desc, const char *val, long long min, long long max, char *ebuf, size_t ebuflen
);
extern char *flags_to_string(unsigned long flags, const char *def);
extern int string_to_flags(char **stringp, unsigned long *setp, unsigned long *clrp);
extern wchar_t *fgetwln(FILE *restrict stream, size_t *restrict len);
extern int issetugid(void);
extern char *devname(dev_t dev, mode_t type);

extern const char *getprogname(void);
extern void setprogname(const char *progname);
extern char *strsep(char **stringp, const char *delim);
extern int timingsafe_bcmp(const void *b1, const void *b2, size_t len);
extern long long strtonum(
    const char *numstr, long long minval, long long maxval, const char **errstrp
);
extern char *fgetln(FILE *stream, size_t *len);
extern void setlinebuf(FILE *stream);
extern int mergesort(
    void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *)
);
extern int heapsort(
    void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *)
);
extern unsigned int arc4random(void);
extern void arc4random_buf(void *buf, size_t nbytes);
extern unsigned int arc4random_uniform(unsigned int upper_bound);
extern void *setmode(const char *mode_str);
extern mode_t getmode(const void *set, mode_t mode);
extern int signalnumber(const char *name);
extern const char *signalname(int sig);
extern int signalnext(int sig);
extern void setproctitle(const char *fmt, ...);
extern int lchmod(const char *path, mode_t mode);
extern int undelete(const char *path);
extern void strmode(mode_t mode, char *bp);
extern int reallocarr(void *ptrp, size_t number, size_t size);
extern void setbuffer(FILE *stream, char *buf, size_t size);
extern const char *user_from_uid(uid_t uid, int nouser);
extern const char *group_from_gid(gid_t gid, int nogroup);
extern int getgrouplist(const char *user, gid_t group, gid_t *groups, int *ngroups);

#define CHECK(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

struct qnode {
    int id;
    SLIST_ENTRY(qnode) slist;
    STAILQ_ENTRY(qnode) stailq;
    LIST_ENTRY(qnode) list;
    TAILQ_ENTRY(qnode) tailq;
};

static bool test_queue_macros(void)
{
    SLIST_HEAD(shead, qnode) sh = SLIST_HEAD_INITIALIZER(sh);
    STAILQ_HEAD(sqhead, qnode) sqh = STAILQ_HEAD_INITIALIZER(sqh);
    LIST_HEAD(lhead, qnode) lh = LIST_HEAD_INITIALIZER(lh);
    TAILQ_HEAD(thead, qnode) th = TAILQ_HEAD_INITIALIZER(th);
    struct qnode nodes[4] = {{.id = 1}, {.id = 2}, {.id = 3}, {.id = 4}};
    struct qnode *it;
    struct qnode *tmp;
    int sum = 0;

    CHECK(SLIST_EMPTY(&sh) && STAILQ_EMPTY(&sqh) && LIST_EMPTY(&lh) && TAILQ_EMPTY(&th));
    for (int i = 0; i < 4; ++i) {
        SLIST_INSERT_HEAD(&sh, &nodes[i], slist);
        STAILQ_INSERT_TAIL(&sqh, &nodes[i], stailq);
        LIST_INSERT_HEAD(&lh, &nodes[i], list);
        TAILQ_INSERT_TAIL(&th, &nodes[i], tailq);
    }
    SLIST_REMOVE(&sh, &nodes[1], qnode, slist);
    SLIST_FOREACH(it, &sh, slist) {
        sum += it->id;
    }
    CHECK(sum == 1 + 3 + 4);

    sum = 0;
    STAILQ_REMOVE(&sqh, &nodes[2], qnode, stailq);
    STAILQ_FOREACH_SAFE(it, &sqh, stailq, tmp) {
        sum = sum * 10 + it->id;
    }
    CHECK(sum == 124);

    LIST_REMOVE(&nodes[0], list);
    sum = 0;
    LIST_FOREACH(it, &lh, list) {
        sum += it->id;
    }
    CHECK(sum == 2 + 3 + 4);

    TAILQ_REMOVE(&th, &nodes[1], tailq);
    sum = 0;
    TAILQ_FOREACH_REVERSE(it, &th, thead, tailq) {
        sum = sum * 10 + it->id;
    }
    CHECK(sum == 431);
    return true;
}

struct sort_item {
    int key;
    int seq;
};

static int cmp_item(const void *a, const void *b)
{
    const struct sort_item *ia = a;
    const struct sort_item *ib = b;

    return (ia->key > ib->key) - (ia->key < ib->key);
}

static bool test_strings_and_stdlib_helpers(void)
{
    char buf[] = "alpha,beta,,delta";
    char *cursor = buf;
    const char *errstr = NULL;

    setprogname("/usr/bin/bsdtest");
    CHECK(strcmp(getprogname(), "bsdtest") == 0);
    setprogname("plain");
    CHECK(strcmp(getprogname(), "plain") == 0);

    CHECK(strcmp(strsep(&cursor, ","), "alpha") == 0);
    CHECK(strcmp(strsep(&cursor, ","), "beta") == 0);
    CHECK(strcmp(strsep(&cursor, ","), "") == 0);
    CHECK(strcmp(strsep(&cursor, ","), "delta") == 0);
    CHECK(strsep(&cursor, ",") == NULL);

    CHECK(timingsafe_bcmp("abcd", "abcd", 4U) == 0);
    CHECK(timingsafe_bcmp("abcd", "abce", 4U) != 0);

    CHECK(strtonum("42", 0, 100, &errstr) == 42 && errstr == NULL);
    CHECK(strtonum("-10", -100, 0, &errstr) == -10 && errstr == NULL);
    CHECK(strtonum("101", 0, 100, &errstr) == 0 && strcmp(errstr, "too large") == 0);
    CHECK(strtonum("-1", 0, 100, &errstr) == 0 && strcmp(errstr, "too small") == 0);
    CHECK(strtonum("12x", 0, 100, &errstr) == 0 && strcmp(errstr, "invalid") == 0);
    CHECK(strtonum("5", 10, 5, &errstr) == 0 && strcmp(errstr, "invalid") == 0);

    /* Stable mergesort preserves relative order of equal keys. */
    struct sort_item ms[6] = {{3, 0}, {1, 1}, {2, 2}, {1, 3}, {3, 4}, {1, 5}};
    CHECK(mergesort(ms, 6U, sizeof(ms[0]), cmp_item) == 0);
    CHECK(ms[0].key == 1 && ms[0].seq == 1);
    CHECK(ms[1].key == 1 && ms[1].seq == 3);
    CHECK(ms[2].key == 1 && ms[2].seq == 5);
    CHECK(ms[3].key == 2 && ms[3].seq == 2);
    CHECK(ms[4].key == 3 && ms[4].seq == 0);
    CHECK(ms[5].key == 3 && ms[5].seq == 4);

    /* Heapsort sorts arbitrary keys in O(N log N) with O(1) space. */
    struct sort_item hs[6] = {{9, 0}, {2, 1}, {7, 2}, {1, 3}, {5, 4}, {4, 5}};
    CHECK(heapsort(hs, 6U, sizeof(hs[0]), cmp_item) == 0);
    for (size_t i = 1U; i < 6U; ++i) {
        CHECK(hs[i - 1U].key <= hs[i].key);
    }

    /* arc4random_uniform bounds + arc4random_buf non-zero entropy. */
    uint8_t rnd[32] = {0};
    bool any_nz = false;
    arc4random_buf(rnd, sizeof(rnd));
    for (size_t i = 0U; i < sizeof(rnd); ++i) {
        if (rnd[i] != 0U) {
            any_nz = true;
        }
    }
    CHECK(any_nz);
    for (int i = 0; i < 64; ++i) {
        CHECK(arc4random_uniform(7U) < 7U);
    }
    CHECK(arc4random_uniform(0U) == 0U && arc4random_uniform(1U) == 0U);
    CHECK(EX_OK == 0 && EX_USAGE == 64 && strcmp(_PATH_DEVNULL, "/dev/null") == 0);
    return true;
}

static bool test_fgetln_and_err_warn(void)
{
    FILE *fp = tmpfile();
    size_t len = 0U;
    char *line;

    CHECK(fp != NULL);
    setlinebuf(fp);
    CHECK(fputs("line-one\nline-two-no-nl", fp) >= 0);
    rewind(fp);
    line = fgetln(fp, &len);
    CHECK(line != NULL && len == 9U && memcmp(line, "line-one\n", 9U) == 0);
    line = fgetln(fp, &len);
    CHECK(line != NULL && len == 14U && memcmp(line, "line-two-no-nl", 14U) == 0);
    CHECK(fgetln(fp, &len) == NULL && len == 0U);
    (void)fclose(fp);

    /* Interleaved fgetln across two independent streams must not alias/UAF. */
    FILE *fp1 = tmpfile();
    FILE *fp2 = tmpfile();
    CHECK(fp1 != NULL && fp2 != NULL);
    CHECK(fputs("stream1-first-line\n", fp1) >= 0);
    for (int i = 0; i < 300; ++i) {
        CHECK(fputc('Z', fp2) != EOF);
    }
    CHECK(fputc('\n', fp2) != EOF);
    rewind(fp1);
    rewind(fp2);
    size_t l1 = 0U, l2 = 0U;
    char *p1 = fgetln(fp1, &l1);
    char *p2 = fgetln(fp2, &l2);
    CHECK(p1 != NULL && p2 != NULL && p1 != p2);
    CHECK(l1 == 19U && memcmp(p1, "stream1-first-line\n", 19U) == 0);
    CHECK(l2 == 301U && p2[0] == 'Z' && p2[299] == 'Z' && p2[300] == '\n');
    (void)fclose(fp1);
    (void)fclose(fp2);

    /* arc4random_buf preserves errno across call. */
    errno = EEXIST;
    uint8_t rb[8] = {0};
    arc4random_buf(rb, sizeof(rb));
    CHECK(errno == EEXIST);

    /* Verify errx exits with expected code via fork/waitpid. */
    int pipefd[2];
    CHECK(pipe(pipefd) == 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        (void)close(pipefd[0]);
        (void)dup2(pipefd[1], STDERR_FILENO);
        (void)close(pipefd[1]);
        setprogname("/bin/errdemo");
        warnx("hello %d", 7);
        errx(42, "boom %s", "now");
    }
    (void)close(pipefd[1]);
    char msg[256] = {0};
    size_t total = 0U;
    for (;;) {
        ssize_t r = read(pipefd[0], msg + total, sizeof(msg) - 1U - total);

        if (r <= 0) {
            break;
        }
        total += (size_t)r;
        if (total >= sizeof(msg) - 1U) {
            break;
        }
    }
    (void)close(pipefd[0]);
    int st = 0;
    pid_t wr = waitpid(pid, &st, 0);
    if (wr != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 42) {
        fprintf(stderr, "child errx failed: wr=%d st=0x%x msg=[%s]\n", (int)wr, st, msg);
        return false;
    }
    CHECK(total > 0U && strstr(msg, "errdemo: hello 7\n") != NULL);
    CHECK(strstr(msg, "errdemo: boom now\n") != NULL);
    return true;
}

static bool test_getopt_long(void)
{
    int verbose = 0;
    const struct option opts[] = {
        {"verbose", no_argument, &verbose, 1},
        {"output", required_argument, NULL, 'o'},
        {"color", optional_argument, NULL, 1000},
        {NULL, 0, NULL, 0},
    };
    char a0[] = "prog";
    char a1[] = "pos1";
    char a2[] = "--verbose";
    char a3[] = "--out=file.txt";
    char a4[] = "-n";
    char a5[] = "5";
    char a6[] = "--color=auto";
    char a7[] = "--";
    char a8[] = "-notopt";
    char *argv[] = {a0, a1, a2, a3, a4, a5, a6, a7, a8, NULL};
    int argc = 9;
    int idx = -1;
    int c;
    bool saw_o = false;
    bool saw_n = false;
    bool saw_color = false;

    optind = 0;
    opterr = 0;
    while ((c = getopt_long(argc, argv, "o:n:", opts, &idx)) != -1) {
        if (c == 0) {
            CHECK(idx == 0 && verbose == 1);
        } else if (c == 'o') {
            CHECK(strcmp(optarg, "file.txt") == 0);
            saw_o = true;
        } else if (c == 'n') {
            CHECK(strcmp(optarg, "5") == 0);
            saw_n = true;
        } else if (c == 1000) {
            CHECK(strcmp(optarg, "auto") == 0);
            saw_color = true;
        } else {
            return false;
        }
    }
    CHECK(verbose == 1 && saw_o && saw_n && saw_color);
    CHECK(optind == 7 && strcmp(argv[optind], "pos1") == 0 && strcmp(argv[optind + 1], "-notopt") == 0);

    /* Abbreviated long option and clustered short option with separate argument after positional. */
    {
        char b0[] = "prog";
        char b1[] = "pos1";
        char b2[] = "--out";
        char b3[] = "file.txt";
        char b4[] = "pos2";
        char b5[] = "-vn";
        char b6[] = "99";
        char *bargv[] = {b0, b1, b2, b3, b4, b5, b6, NULL};
        int bargc = 7;
        bool b_o = false, b_v = false, b_n = false;

        optind = 0;
        opterr = 0;
        while ((c = getopt_long(bargc, bargv, "vo:n:", opts, NULL)) != -1) {
            if (c == 'o') {
                CHECK(strcmp(optarg, "file.txt") == 0);
                b_o = true;
            } else if (c == 'v') {
                b_v = true;
            } else if (c == 'n') {
                CHECK(strcmp(optarg, "99") == 0);
                b_n = true;
            } else {
                return false;
            }
        }
        CHECK(b_o && b_v && b_n);
        CHECK(optind == 5 && strcmp(bargv[optind], "pos1") == 0 && strcmp(bargv[optind + 1], "pos2") == 0);
    }

    /* getopt_long_only permutation with separate argument after positional. */
    {
        char c0[] = "prog";
        char c1[] = "pos1";
        char c2[] = "-out";
        char c3[] = "only.txt";
        char *cargv[] = {c0, c1, c2, c3, NULL};

        optind = 0;
        opterr = 0;
        CHECK(getopt_long_only(4, cargv, "n:", opts, NULL) == 'o');
        CHECK(strcmp(optarg, "only.txt") == 0);
        CHECK(getopt_long_only(4, cargv, "n:", opts, NULL) == -1);
        CHECK(optind == 3 && strcmp(cargv[optind], "pos1") == 0);
    }

    /* Empty "--=foo" must not match any long option; '-' optstring returns 1 for positionals. */
    {
        char d0[] = "prog";
        char d1[] = "--=foo";
        char *dargv[] = {d0, d1, NULL};

        optind = 0;
        opterr = 0;
        CHECK(getopt_long(2, dargv, "a", opts, NULL) == '?');

        char e0[] = "prog";
        char e1[] = "posA";
        char e2[] = "-n";
        char e3[] = "7";
        char *eargv[] = {e0, e1, e2, e3, NULL};

        optind = 0;
        CHECK(getopt_long(4, eargv, "-n:", opts, NULL) == 1 && strcmp(optarg, "posA") == 0);
        CHECK(getopt_long(4, eargv, "-n:", opts, NULL) == 'n' && strcmp(optarg, "7") == 0);
        CHECK(getopt_long(4, eargv, "-n:", opts, NULL) == -1);
    }

    /* Early abort mid-cluster followed by fresh parse with optind = 1 and shorter argv. */
    {
        char f0[] = "prog";
        char f1[] = "-vx";
        char *fargv[] = {f0, f1, NULL};
        char g0[] = "prog";
        char *gargv[] = {g0, NULL};

        optind = 0;
        opterr = 0;
        CHECK(getopt_long(2, fargv, "v", opts, NULL) == 'v');
        optind = 1;
        CHECK(getopt_long(1, gargv, "v", opts, NULL) == -1);
    }
    return true;
}

static int fts_name_cmp(const FTSENT **a, const FTSENT **b)
{
    return strcmp((*a)->fts_name, (*b)->fts_name);
}

static bool test_fts_traversal_and_cycle(void)
{
    char tmpl[] = "/tmp/micros-fts-test-XXXXXX";
    char *root = mkdtemp(tmpl);
    char p1[PATH_MAX];
    char p2[PATH_MAX];
    char p3[PATH_MAX];
    char plink[PATH_MAX];

    CHECK(root != NULL);
    snprintf(p1, sizeof(p1), "%s/sub", root);
    snprintf(p2, sizeof(p2), "%s/a.txt", root);
    snprintf(p3, sizeof(p3), "%s/sub/b.txt", root);
    snprintf(plink, sizeof(plink), "%s/sub/loop", root);
    CHECK(mkdir(p1, 0755) == 0);
    {
        int fd = open(p2, O_CREAT | O_WRONLY, 0644);
        CHECK(fd >= 0);
        (void)close(fd);
        fd = open(p3, O_CREAT | O_WRONLY, 0644);
        CHECK(fd >= 0);
        (void)close(fd);
    }
    CHECK(symlink(root, plink) == 0);

    /* 1. FTS_PHYSICAL walk sees symlink as FTS_SL and visits sorted entries pre/post order. */
    char *paths[] = {root, NULL};
    FTS *fts = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, fts_name_cmp);
    CHECK(fts != NULL);
    int seen_d = 0, seen_dp = 0, seen_f = 0, seen_sl = 0;
    FTSENT *ent;
    while ((ent = fts_read(fts)) != NULL) {
        CHECK(ent->fts_parent != NULL);
        if (ent->fts_level == FTS_ROOTLEVEL) {
            CHECK(ent->fts_parent->fts_level == FTS_ROOTPARENTLEVEL);
        }
        if (ent->fts_info == FTS_D) {
            ++seen_d;
            if (ent->fts_level == 0) {
                FTSENT *ch = fts_children(fts, 0);
                CHECK(ch != NULL && strcmp(ch->fts_name, "a.txt") == 0);
                CHECK(ch->fts_link != NULL && strcmp(ch->fts_link->fts_name, "sub") == 0);
                ch->fts_number = 99;
            }
        } else if (ent->fts_info == FTS_DP) {
            ++seen_dp;
        } else if (ent->fts_info == FTS_F) {
            if (strcmp(ent->fts_name, "a.txt") == 0) {
                CHECK(ent->fts_number == 99);
            }
            ++seen_f;
        } else if (ent->fts_info == FTS_SL) {
            ++seen_sl;
        }
    }
    CHECK(fts_close(fts) == 0);
    CHECK(seen_d == 2 && seen_dp == 2 && seen_f == 2 && seen_sl == 1);

    /* 2. FTS_LOGICAL detects symlink loop back to root as FTS_DC without infinite recursion! */
    fts = fts_open(paths, FTS_LOGICAL | FTS_NOCHDIR, fts_name_cmp);
    CHECK(fts != NULL);
    int seen_dc = 0;
    while ((ent = fts_read(fts)) != NULL) {
        if (ent->fts_info == FTS_DC) {
            ++seen_dc;
        }
    }
    CHECK(fts_close(fts) == 0);
    CHECK(seen_dc == 1);

    /* 3. FTS_SKIP on fts_children() live entry omits child completely from fts_read(). */
    fts = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, fts_name_cmp);
    CHECK(fts != NULL);
    bool saw_sub = false;
    bool saw_b = false;
    while ((ent = fts_read(fts)) != NULL) {
        if (ent->fts_info == FTS_D && ent->fts_level == FTS_ROOTLEVEL) {
            for (FTSENT *ch = fts_children(fts, 0); ch != NULL; ch = ch->fts_link) {
                if (strcmp(ch->fts_name, "sub") == 0) {
                    CHECK(fts_set(fts, ch, FTS_SKIP) == 0);
                }
            }
        }
        if (strcmp(ent->fts_name, "sub") == 0) {
            saw_sub = true;
        }
        if (strcmp(ent->fts_name, "b.txt") == 0) {
            saw_b = true;
        }
    }
    CHECK(fts_close(fts) == 0);
    CHECK(!saw_sub && !saw_b);

    /* 4. Unreadable directory after fts_children() still delivers FTS_DNR via fts_read(). */
    if (geteuid() != 0) {
        CHECK(chmod(p1, 0000) == 0);
        fts = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, fts_name_cmp);
        CHECK(fts != NULL);
        int seen_dnr = 0;
        while ((ent = fts_read(fts)) != NULL) {
            if (ent->fts_info == FTS_D && strcmp(ent->fts_name, "sub") == 0) {
                CHECK(fts_children(fts, 0) == NULL && errno == EACCES);
            } else if (ent->fts_info == FTS_DNR && strcmp(ent->fts_name, "sub") == 0) {
                ++seen_dnr;
            }
        }
        CHECK(fts_close(fts) == 0);
        CHECK(chmod(p1, 0755) == 0);
        CHECK(seen_dnr == 1);
    }

    /* 5. Multi-entry bottom-up linked-list mergesort exercises multiple merge passes cleanly. */
    {
        static const char *const names[7] = {"z.f", "m.f", "a.f", "q.f", "d.f", "k.f", "b.f"};
        char sdir[PATH_MAX];
        char fpath[PATH_MAX];

        snprintf(sdir, sizeof(sdir), "%s/sortdir", root);
        CHECK(mkdir(sdir, 0755) == 0);
        for (size_t i = 0U; i < 7U; ++i) {
            snprintf(fpath, sizeof(fpath), "%s/%s", sdir, names[i]);
            int fd = open(fpath, O_CREAT | O_WRONLY, 0644);
            CHECK(fd >= 0);
            (void)close(fd);
        }
        char *spaths[] = {sdir, NULL};
        fts = fts_open(spaths, FTS_PHYSICAL | FTS_NOCHDIR, fts_name_cmp);
        CHECK(fts != NULL);
        const char *prev = "";
        int cnt = 0;
        while ((ent = fts_read(fts)) != NULL) {
            if (ent->fts_info == FTS_F) {
                CHECK(strcmp(prev, ent->fts_name) < 0);
                prev = ent->fts_name;
                ++cnt;
            }
        }
        CHECK(fts_close(fts) == 0 && cnt == 7);

        /* 6. FTS_NOSTAT returns FTS_NSOK for non-directories and FTS_D/FTS_DP for directories. */
        fts = fts_open(spaths, FTS_PHYSICAL | FTS_NOCHDIR | FTS_NOSTAT, NULL);
        CHECK(fts != NULL);
        int nsok_cnt = 0;
        int d_cnt = 0;
        int dp_cnt = 0;
        while ((ent = fts_read(fts)) != NULL) {
            if (ent->fts_info == FTS_NSOK) {
                ++nsok_cnt;
            } else if (ent->fts_info == FTS_D) {
                ++d_cnt;
            } else if (ent->fts_info == FTS_DP) {
                ++dp_cnt;
            }
        }
        CHECK(fts_close(fts) == 0 && nsok_cnt == 7 && d_cnt == 1 && dp_cnt == 1);

        for (size_t i = 0U; i < 7U; ++i) {
            snprintf(fpath, sizeof(fpath), "%s/%s", sdir, names[i]);
            (void)unlink(fpath);
        }
        (void)rmdir(sdir);
    }

    /* utime updates mtime cleanly via utimensat. */
    {
        struct utimbuf tb = {.actime = 1700000100, .modtime = 1700000200};
        struct stat ust;

        CHECK(utime(p2, &tb) == 0);
        CHECK(stat(p2, &ust) == 0 && ust.st_mtime == 1700000200);
        CHECK(utime(p2, NULL) == 0);
    }

    (void)unlink(plink);
    (void)unlink(p3);
    (void)unlink(p2);
    (void)rmdir(p1);
    (void)rmdir(root);
    return true;
}

static bool test_setmode_signals_and_util(void)
{
    mode_t saved_umask = umask(0022);
    void *s = setmode("0755");
    CHECK(s != NULL && getmode(s, 0600) == 0755);
    free(s);

    s = setmode("u=rwx,g=rx,o=r");
    CHECK(s != NULL && getmode(s, 0) == 0754);
    free(s);

    s = setmode("a+X");
    CHECK(s != NULL);
    CHECK(getmode(s, 0644) == 0644);
    CHECK(getmode(s, 0744) == 0755);
    CHECK(getmode(s, S_IFDIR | 0644) == 0755);
    free(s);

    s = setmode("g=u,o-rwx");
    CHECK(s != NULL && getmode(s, 0707) == 0770);
    free(s);

    /* Omitted who with '=' must clear all bits first, then set only bits allowed by ~umask. */
    s = setmode("=rx");
    CHECK(s != NULL && getmode(s, 0777) == 0555);
    free(s);
    s = setmode("=rwx");
    CHECK(s != NULL && getmode(s, 0777) == 0755);
    free(s);
    s = setmode("=");
    CHECK(s != NULL && getmode(s, 0777) == 0000);
    free(s);

    /* Copy bits under omitted who must respect ~umask. */
    s = setmode("+u");
    CHECK(s != NULL && getmode(s, 0700) == 0755);
    free(s);

    /* 'o' must not own or clear S_ISVTX. */
    s = setmode("o=rx");
    CHECK(s != NULL && getmode(s, 01777) == 01775);
    free(s);
    s = setmode("o+t");
    CHECK(s != NULL && getmode(s, 0755) == 0755);
    free(s);

    /* Special bits 's' and 't' must remain unaffected by restrictive umask(0077). */
    (void)umask(0077);
    s = setmode("+t");
    CHECK(s != NULL && getmode(s, 0700) == 01700);
    free(s);
    s = setmode("-t");
    CHECK(s != NULL && getmode(s, 01700) == 0700);
    free(s);
    s = setmode("+s");
    CHECK(s != NULL && getmode(s, 0700) == 06700);
    free(s);
    (void)umask(saved_umask);

    CHECK(setmode("") == NULL && errno == EINVAL);
    CHECK(setmode("999") == NULL && errno == EINVAL);
    CHECK(setmode("u=z") == NULL && errno == EINVAL);

    /* NetBSD signalnumber(3) returns 0 on unknown/numeric strings so kill -9 parses digits. */
    CHECK(signalnumber("TERM") == SIGTERM && signalnumber("sigint") == SIGINT);
    CHECK(signalnumber("HUP") == SIGHUP && signalnumber("NO_SUCH") == 0);
    CHECK(signalnumber("9") == 0 && signalnumber("") == 0 && signalnumber(NULL) == 0);
    CHECK(signalnumber("RTMIN") == 32 && signalnumber("RTMAX") == 63);
    CHECK(signalnumber("RTMIN+1") == 33 && signalnumber("RTMAX-1") == 62);
    CHECK(strcmp(signalname(SIGTERM), "TERM") == 0 && signalname(0) == NULL);
    CHECK(strcmp(signalname(32), "RTMIN") == 0 && strcmp(signalname(63), "RTMAX") == 0);
    CHECK(signalnext(0) == SIGHUP && signalnext(SIGHUP) == SIGINT);
    CHECK(signalnext(31) == 32 && signalnext(63) == 0 && signalnext(99) == -1);

    int mib[2] = {CTL_USER, USER_CS_PATH};
    size_t plen = 0U;
    char pbuf[64] = {0};
    CHECK(sysctl(mib, 2U, NULL, &plen, NULL, 0U) == 0 && plen > 1U && plen <= sizeof(pbuf));
    CHECK(sysctl(mib, 2U, pbuf, &plen, NULL, 0U) == 0 && strstr(pbuf, "/bin") != NULL);

    int hwmib[2] = {CTL_HW, HW_MACHINE_ARCH};
    char archbuf[32] = {0};
    size_t archlen = sizeof(archbuf);
    CHECK(sysctl(hwmib, 2U, archbuf, &archlen, NULL, 0U) == 0 && strcmp(archbuf, "riscv64") == 0);

    int nmib[4] = {0};
    size_t nlen = 4U;
    int32_t pgsz = 0;
    size_t pgsz_len = sizeof(pgsz);
    char osbuf[32] = {0};
    size_t oslen = sizeof(osbuf);
    CHECK(sysctlnametomib("hw.pagesize", nmib, &nlen) == 0 && nlen == 2U
          && nmib[0] == CTL_HW && nmib[1] == HW_PAGESIZE);
    CHECK(sysctlbyname("hw.pagesize", &pgsz, &pgsz_len, NULL, 0U) == 0 && pgsz == 4096);
    CHECK(sysctlbyname("kern.ostype", osbuf, &oslen, NULL, 0U) == 0 && strcmp(osbuf, "micros") == 0);
    CHECK(sysctlnametomib("no.such.node", nmib, &nlen) == -1 && errno == ENOENT);
    /* Fallback order: ENOENT before ENOMEM, and ENOMEM updates *namelenp */
    nlen = 1U;
    CHECK(sysctlnametomib("no.such.node", nmib, &nlen) == -1 && errno == ENOENT);
    nlen = 1U;
    CHECK(sysctlnametomib("hw.pagesize", nmib, &nlen) == -1 && errno == ENOMEM && nlen == 2U);
    /* Malformed write / oldp arguments must fail EINVAL */
    CHECK(sysctl(hwmib, 2U, archbuf, NULL, NULL, 0U) == -1 && errno == EINVAL);
    CHECK(sysctl(hwmib, 2U, NULL, &archlen, NULL, 4U) == -1 && errno == EINVAL);
    CHECK(sysctl(hwmib, 2U, NULL, &archlen, archbuf, 0U) == -1 && errno == EINVAL);
    CHECK(sysctlbyname("kern.ostype", osbuf, NULL, NULL, 0U) == -1 && errno == EINVAL);
    CHECK(sysctlbyname("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
                       osbuf, &oslen, NULL, 0U) == -1 && errno == ENOENT);

    char *dup = estrdup("netbsd");
    CHECK(strcmp(dup, "netbsd") == 0);
    free(dup);
    void *mem = ecalloc(4U, 16U);
    CHECK(mem != NULL);
    free(mem);
    /* Zero-sized ecalloc with huge peer must clamp both to 1 and not OOM. */
    void *z1 = ecalloc(0U, SIZE_MAX);
    void *z2 = ecalloc(SIZE_MAX, 0U);
    CHECK(z1 != NULL && z2 != NULL);
    free(z1);
    free(z2);
    setproctitle("bsd-test %d", 1);

    /* strmode: file types + suid/sgid/sticky combinations. */
    char mbuf[16];
    strmode(S_IFREG | 0755, mbuf);
    CHECK(strcmp(mbuf, "-rwxr-xr-x ") == 0);
    strmode(S_IFDIR | S_ISVTX | 0777, mbuf);
    CHECK(strcmp(mbuf, "drwxrwxrwt ") == 0);
    strmode(S_IFREG | S_ISUID | S_ISGID | 0640, mbuf);
    CHECK(strcmp(mbuf, "-rwSr-S--- ") == 0);
    strmode(S_IFLNK | 0777, mbuf);
    CHECK(strcmp(mbuf, "lrwxrwxrwx ") == 0);
    strmode(S_IFIFO | 0600, mbuf);
    CHECK(strcmp(mbuf, "prw------- ") == 0);

    /* reallocarr: alloc, grow, overflow preserves ptr & errno, zero frees and clears ptr. */
    int *arr = NULL;
    errno = ENOENT;
    CHECK(reallocarr(&arr, 4U, sizeof(int)) == 0 && arr != NULL && errno == ENOENT);
    arr[0] = 42;
    arr[3] = 99;
    CHECK(reallocarr(&arr, 8U, sizeof(int)) == 0 && arr != NULL && arr[0] == 42 && arr[3] == 99);
    int *saved_arr = arr;
    CHECK(reallocarr(&arr, SIZE_MAX, sizeof(int)) == EOVERFLOW && arr == saved_arr && errno == ENOENT);
    CHECK(reallocarr(&arr, 0U, sizeof(int)) == 0 && arr == NULL && errno == ENOENT);

    /* lchmod on regular file + EOPNOTSUPP on symlink + undelete ENOTSUP. */
    {
        char root[PATH_MAX];
        char fpath[PATH_MAX];
        char lpath[PATH_MAX];
        struct stat st;

        snprintf(root, sizeof(root), "/tmp/bsd_lchmod_%ld", (long)getpid());
        (void)rmdir(root);
        CHECK(mkdir(root, 0755) == 0);
        snprintf(fpath, sizeof(fpath), "%s/f", root);
        snprintf(lpath, sizeof(lpath), "%s/l", root);
        int fd = open(fpath, O_CREAT | O_WRONLY | O_TRUNC, 0644);
        CHECK(fd >= 0 && close(fd) == 0);
        CHECK(symlink(fpath, lpath) == 0);
        CHECK(lchmod(fpath, 0600) == 0 && stat(fpath, &st) == 0 && (st.st_mode & 0777) == 0600);
        errno = 0;
        CHECK(lchmod(lpath, 0644) == -1 && errno == EOPNOTSUPP);
        errno = 0;
        CHECK(undelete(fpath) == -1 && errno == ENOTSUP);
        (void)unlink(lpath);
        (void)unlink(fpath);
        (void)rmdir(root);
    }

    /* setbuffer, user_from_uid, group_from_gid, and getgrouplist. */
    {
        char iobuf[128];
        FILE *tf = tmpfile();

        CHECK(tf != NULL);
        setbuffer(tf, iobuf, sizeof(iobuf));
        CHECK(fputs("bufok", tf) != EOF && fflush(tf) == 0);
        setbuffer(tf, NULL, 0U);
        CHECK(fclose(tf) == 0);

        CHECK(user_from_uid(0, 0) != NULL && group_from_gid(0, 0) != NULL);
        const char *unk_u = user_from_uid((uid_t)999999, 0);
        CHECK(unk_u != NULL && strcmp(unk_u, "999999") == 0);
        CHECK(user_from_uid((uid_t)999999, 1) == NULL);
        const char *unk_g = group_from_gid((gid_t)999999, 0);
        CHECK(unk_g != NULL && strcmp(unk_g, "999999") == 0);
        CHECK(group_from_gid((gid_t)999999, 1) == NULL);

        gid_t gids[16];
        int ng = 16;
        CHECK(getgrouplist("no_such_user_micros", (gid_t)123, gids, &ng) == 0 && ng == 1 && gids[0] == 123);
        ng = 0;
        CHECK(getgrouplist("no_such_user_micros", (gid_t)123, NULL, &ng) == -1 && ng == 1);
    }

    /* vis / unvis round-trip and truncation checks. */
    {
        char enc[64];
        char dec[64];
        char *alloc_enc = NULL;

        CHECK(strvis(enc, "a\nb\tc\\d\x01", VIS_CSTYLE | VIS_WHITE) > 0);
        CHECK(strcmp(enc, "a\\nb\\tc\\\\d\\^A") == 0);
        CHECK(strunvis(dec, enc) == 8 && strcmp(dec, "a\nb\tc\\d\x01") == 0);
        CHECK(strvis(enc, "a\tb\nc", VIS_CSTYLE) == 5 && strcmp(enc, "a\tb\nc") == 0);
        CHECK(strnvis(enc, 4U, "hello", 0) == -1 && errno == ENOSPC);
        CHECK(stravis(&alloc_enc, "x y", VIS_WHITE | VIS_CSTYLE) == 4 && strcmp(alloc_enc, "x\\sy") == 0);
        free(alloc_enc);
        errno = 0;
        CHECK(strnunvis(dec, sizeof(dec), "abc\\") == -1 && errno == EINVAL);
        errno = 0;
        CHECK(strnunvis(dec, sizeof(dec), "abc\\^") == -1 && errno == EINVAL);
        errno = 0;
        CHECK(strnunvis(dec, sizeof(dec), "abc\\M-") == -1 && errno == EINVAL);
    }

    /* termcap / terminfo VT100 + dumb checks. */
    {
        char capbuf[256];
        char *area = capbuf;

        CHECK(tgetent(NULL, "vt100") == 1);
        CHECK(tgetflag("am") == 1 && tgetflag("xn") == 1);
        CHECK(tgetnum("co") >= 20 && tgetnum("li") >= 10);
        char *cm = tgetstr("cm", &area);
        CHECK(cm != NULL && strcmp(tgoto(cm, 4, 2), "\033[3;5H") == 0);
        CHECK(strcmp(tparm(cm, 2L, 4L), "\033[3;5H") == 0);
        char *ri = tgetstr("RI", &area);
        CHECK(ri != NULL && strcmp(tgoto(ri, 7, 7), "\033[7C") == 0);
        CHECK(strcmp(tparm(ri, 7L), "\033[7C") == 0);
        CHECK(strcmp(tparm("\033[H"), "\033[H") == 0);
        CHECK(setupterm("dumb", STDOUT_FILENO, NULL) == 0);
        CHECK(tgetstr("cm", NULL) == NULL && tgetstr("cr", NULL) != NULL);
        CHECK(tigetstr("clear") == NULL);
        CHECK(tigetstr("no_such_micros_cap") == (char *)-1);
        CHECK(tgetent(NULL, "xterm") == 1);
    }

    /* easprintf, humanize_number, strsuftollx, getbsize, parsedate, uid/gid lookup, fgetwln, kqueue. */
    {
        char *es = NULL;
        CHECK(easprintf(&es, "v=%d", 42) == 4 && strcmp(es, "v=42") == 0);
        free(es);

        char hbuf[16];
        CHECK(humanize_number(hbuf, 5U, 0, "", HN_AUTOSCALE, HN_B | HN_NOSPACE | HN_DECIMAL) > 0);
        CHECK(strcmp(hbuf, "0B") == 0);
        CHECK(humanize_number(hbuf, 5U, 1536, "", HN_AUTOSCALE, HN_B | HN_NOSPACE | HN_DECIMAL) > 0);
        CHECK(strcmp(hbuf, "1.5K") == 0);
        CHECK(humanize_number(hbuf, 5U, 1023488, "", HN_AUTOSCALE, HN_B | HN_NOSPACE | HN_DECIMAL) > 0);
        CHECK(strcmp(hbuf, "1.0M") == 0);
        CHECK(humanize_number(hbuf, 5U, -1536, "", HN_AUTOSCALE, HN_B | HN_NOSPACE | HN_DECIMAL) > 0);
        CHECK(strcmp(hbuf, "-2K") == 0);
        CHECK(humanize_number(hbuf, sizeof(hbuf), 500, "", HN_AUTOSCALE, 0) == 3);
        CHECK(strcmp(hbuf, "500") == 0);
        CHECK(humanize_number(hbuf, 6U, 1536, "", HN_AUTOSCALE, HN_B | HN_NOSPACE | HN_DECIMAL) > 0);
        CHECK(strcmp(hbuf, "1536B") == 0);
        CHECK(humanize_number(hbuf, 5U, 2000000, "", HN_AUTOSCALE, HN_DIVISOR_1000 | HN_NOSPACE) > 0);
        CHECK(strcmp(hbuf, "2M") == 0);
        CHECK(humanize_number(hbuf, 8U, INT64_MIN, "", HN_AUTOSCALE, HN_NOSPACE) > 0);

        char ebuf[128];
        CHECK(strsuftollx("bs", "4k*2", 1, 65536, ebuf, sizeof(ebuf)) == 8192 && ebuf[0] == '\0');
        CHECK(strsuftollx("bs", "2b", 1, 4096, ebuf, sizeof(ebuf)) == 1024 && ebuf[0] == '\0');
        CHECK(strsuftollx("bs", "5*-2", -100, 100, ebuf, sizeof(ebuf)) == -10 && ebuf[0] == '\0');
        CHECK(strsuftollx("bs", "1*-1", -100, 100, ebuf, sizeof(ebuf)) == -1 && ebuf[0] == '\0');
        (void)strsuftollx("bs", "-9223372036854775808*-1", LLONG_MIN, LLONG_MAX, ebuf, sizeof(ebuf));
        CHECK(ebuf[0] != '\0');
        (void)strsuftollx("bs", "999g", 1, 4096, ebuf, sizeof(ebuf));
        CHECK(ebuf[0] != '\0');

        int hlen = 0;
        long bsz = 0;
        CHECK(getbsize(&hlen, &bsz) != NULL && hlen > 0 && bsz >= 512L);

        time_t ref = 1700000000;
        CHECK(parsedate("@1700000123", &ref, NULL) == 1700000123);
        CHECK(parsedate("+2 hours", &ref, NULL) == 1700007200);
        CHECK(parsedate("yesterday", &ref, NULL) == ref - 86400);
        CHECK(parsedate("2026-06-15 12:30:00", &ref, NULL) != (time_t)-1);
        CHECK(parsedate("not-a-date", &ref, NULL) == (time_t)-1);
        CHECK(parsedate("+999999999999999999999 weeks", &ref, NULL) == (time_t)-1);
        CHECK(parsedate("+1000000000000000 weeks", &ref, NULL) == (time_t)-1);
        {
            char bigp[32];
            uintmax_t den = UINTMAX_MAX - 1U;
            CHECK(strpct(bigp, sizeof(bigp), den - 1U, den, 2U)[0] != '\0');
        }

        uid_t u = (uid_t)-1;
        gid_t g = (gid_t)-1;
        CHECK(uid_from_user("root", &u) == 0 && u == 0);
        CHECK(uid_from_user("no_such_micros_user", &u) == -1);
        CHECK(gid_from_group("no_such_micros_group", &g) == -1);

        char *fs = flags_to_string(0UL, "-");
        CHECK(fs != NULL && strcmp(fs, "-") == 0);
        free(fs);
        CHECK(issetugid() == 0);
        CHECK(extattr_copy_fd(-1, -1, EXTATTR_NAMESPACE_USER) == 0);
        logwtmp("tty0", "root", "local");
        CHECK(devname((dev_t)0, S_IFCHR) == NULL);
        CHECK(strcmp(devname((dev_t)0x0102, S_IFCHR), "1,2") == 0);
        char pbuf2[32];
        CHECK(strcmp(strpct(pbuf2, sizeof(pbuf2), 1U, 4U, 0U), "25") == 0);
        CHECK(strcmp(strpct(pbuf2, sizeof(pbuf2), 1U, 8U, 1U), "12.5") == 0);
        CHECK(strcmp(strspct(pbuf2, sizeof(pbuf2), -3, 4, 0U), "-75") == 0);

        FILE *wf = tmpfile();
        CHECK(wf != NULL);
        CHECK(fputws(L"abc\ndef", wf) >= 0);
        rewind(wf);
        size_t wlen = 0U;
        wchar_t *wl = fgetwln(wf, &wlen);
        CHECK(wl != NULL && wlen == 4U && wl[0] == L'a' && wl[3] == L'\n');
        wl = fgetwln(wf, &wlen);
        CHECK(wl != NULL && wlen == 3U && wl[2] == L'f');
        CHECK(fgetwln(wf, &wlen) == NULL);
        CHECK(fclose(wf) == 0);

        /* Poll-backed kqueue/kevent: EVFILT_READ, EVFILT_VNODE NOTE_EXTEND, slot reclaim, EVFILT_TIMER EINVAL. */
        int kq = kqueue();
        int pfd[2];
        CHECK(kq >= 0 && pipe(pfd) == 0);
        struct kevent ch;
        struct kevent ev;
        struct timespec zero_to = { 0, 0 };
        EV_SET(&ch, 1, EVFILT_TIMER, EV_ADD | EV_ENABLE, 0, 100, NULL);
        errno = 0;
        CHECK(kevent(kq, &ch, 1U, NULL, 0U, NULL) == -1 && errno == EINVAL);
        EV_SET(&ch, pfd[0], EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0, NULL);
        CHECK(kevent(kq, &ch, 1U, NULL, 0U, NULL) == 0);
        CHECK(kevent(kq, NULL, 0U, &ev, 1U, &zero_to) == 0);
        CHECK(write(pfd[1], "x", 1U) == 1);
        CHECK(kevent(kq, NULL, 0U, &ev, 1U, &zero_to) == 1 && ev.ident == (uintptr_t)pfd[0]);
        CHECK(close(pfd[0]) == 0 && close(pfd[1]) == 0);

        FILE *vf = tmpfile();
        CHECK(vf != NULL);
        int vfd = fileno(vf);
        EV_SET(&ch, (uintptr_t)vfd, EVFILT_VNODE, EV_ADD | EV_ENABLE, NOTE_EXTEND | NOTE_WRITE, 0, NULL);
        CHECK(kevent(kq, &ch, 1U, NULL, 0U, NULL) == 0);
        CHECK(write(vfd, "grow", 4U) == 4);
        CHECK(kevent(kq, NULL, 0U, &ev, 1U, &zero_to) == 1 && (ev.fflags & NOTE_EXTEND) != 0U);
        CHECK(fclose(vf) == 0);
        CHECK(close(kq) == 0);

        /* Verify closed kq fd reused by pipe() does not alias stale kqueue, and > 8 open/close cycles never leak. */
        CHECK(pipe(pfd) == 0);
        if (pfd[0] == kq) {
            errno = 0;
            CHECK(kevent(pfd[0], NULL, 0U, &ev, 1U, &zero_to) == -1 && errno == EBADF);
        }
        CHECK(close(pfd[0]) == 0 && close(pfd[1]) == 0);
        for (int cyc = 0; cyc < 12; ++cyc) {
            int tkq = kqueue();
            CHECK(tkq >= 0 && close(tkq) == 0);
        }
    }
    return true;
}

int main(void)
{
    if (
        !test_queue_macros()
        || !test_strings_and_stdlib_helpers()
        || !test_fgetln_and_err_warn()
        || !test_getopt_long()
        || !test_fts_traversal_and_cycle()
        || !test_setmode_signals_and_util()
    ) {
        return EXIT_FAILURE;
    }
    printf("bsd_compat_test: PASS\n");
    return EXIT_SUCCESS;
}

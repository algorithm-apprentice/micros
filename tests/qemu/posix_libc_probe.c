#include <assert.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Verify C17 <assert.h> re-inclusion honors NDEBUG toggling. */
#define NDEBUG
#include <assert.h>
static void check_assert_ndebug(void)
{
    assert(0);
}
#undef NDEBUG
#include <assert.h>

static volatile sig_atomic_t sig_got_signo;
static volatile sig_atomic_t sig_got_info;
static volatile sig_atomic_t sig_pipe_wfd = -1;
static volatile sig_atomic_t sig_got_ppid;

static void on_sigusr1(int signo, siginfo_t *info, void *ucontext)
{
    int wfd = (int)sig_pipe_wfd;

    (void)ucontext;
    errno = EIO; /* Verify trampoline preserves caller's errno! */
    sig_got_signo = signo;
    if (info != NULL && info->si_signo == signo && info->si_value.sival_ptr == NULL) {
        sig_got_info = 1;
    }
    if (getppid() > 1) {
        sig_got_ppid = 1;
    }
    if (wfd >= 0) {
        (void)write(wfd, "S", 1);
    }
}

static void on_atexit_first(void)
{
    (void)fputs("1", stdout);
}

static void on_atexit_second(void)
{
    (void)fputs("2", stdout);
}

static int cmp_i32(const void *a, const void *b)
{
    int va = *(const int *)a;
    int vb = *(const int *)b;

    return (va > vb) - (va < vb);
}

static __attribute__((noinline)) int call_vasprintf(char **out, const char *fmt, ...)
{
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = vasprintf(out, fmt, ap);
    va_end(ap);
    return rc;
}

static __attribute__((noinline)) int call_vsscanf(const char *s, const char *fmt, ...)
{
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = vsscanf(s, fmt, ap);
    va_end(ap);
    return rc;
}

static __attribute__((noinline)) int call_vfscanf(FILE *fp, const char *fmt, ...)
{
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = vfscanf(fp, fmt, ap);
    va_end(ap);
    return rc;
}

static __attribute__((noinline)) int call_vscanf(const char *fmt, ...)
{
    va_list ap;
    int rc;

    va_start(ap, fmt);
    rc = vscanf(fmt, ap);
    va_end(ap);
    return rc;
}

static __attribute__((noinline)) int check_stdio_scanf_and_asprintf(void)
{
    int a = 0;
    unsigned int u = 0;
    long long ll = 0;
    char word[24] = {0};
    char *mstr = NULL;
    void *ptr = NULL;
    int npos = -1;
    char *as1 = NULL;
    char *as2 = NULL;

    /* 1. printf %n + asprintf / vasprintf (small and >256-byte heap formatting) */
    {
        char tmp[32];
        int pn = -1;

        if (snprintf(tmp, sizeof(tmp), "abc%n=%d", &pn, 42) != 6 || pn != 3
            || strcmp(tmp, "abc=42") != 0) {
            return 0;
        }
    }
    if (asprintf(&as1, "k=%s v=%d", "ok", 123) != 10 || as1 == NULL
        || strcmp(as1, "k=ok v=123") != 0) {
        free(as1);
        return 0;
    }
    free(as1);
    {
        char big[300];

        memset(big, 'Z', sizeof(big) - 1U);
        big[sizeof(big) - 1U] = '\0';
        if (call_vasprintf(&as2, "[%s]", big) != 301 || as2 == NULL
            || as2[0] != '[' || as2[1] != 'Z' || as2[300] != ']' || as2[301] != '\0') {
            free(as2);
            return 0;
        }
        free(as2);
    }

    /* 2. sscanf / vsscanf: ints, %m, %[...], %p, %n, %n$, %% EOF semantics */
    if (sscanf(
            " -42 0x1a -9999999999 hello world 0xdead",
            "%d %x %lld %[a-z] %ms %p %n",
            &a, &u, &ll, word, &mstr, &ptr, &npos
        ) != 6) {
        free(mstr);
        return 0;
    }
    if (a != -42 || u != 0x1aU || ll != -9999999999LL
        || strcmp(word, "hello") != 0 || mstr == NULL || strcmp(mstr, "world") != 0
        || ptr != (void *)(uintptr_t)0xdead || npos != 40) {
        free(mstr);
        return 0;
    }
    free(mstr);
    mstr = NULL;

    if (sscanf("%", "%%%d", &a) != EOF) {
        return 0;
    }
    if (call_vsscanf("second 77", "%2$d %1$ms", &mstr, &a) != 0) {
        free(mstr);
        return 0;
    }
    if (call_vsscanf("second 77", "%2$ms %1$d", &a, &mstr) != 2
        || a != 77 || mstr == NULL || strcmp(mstr, "second") != 0) {
        free(mstr);
        return 0;
    }
    free(mstr);
    return 1;
}

static __attribute__((noinline)) int check_stdio_lines_pos_tmp_freopen(void)
{
    FILE *fp = NULL;
    fpos_t pos;
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    struct stat st;
    char ct[L_ctermid];
    char tn[L_tmpnam];

    /* 1. ctermid & tmpnam + macros L_ctermid / L_tmpnam / TMP_MAX */
    if (L_ctermid < 9 || L_tmpnam < 16 || TMP_MAX < 10000) {
        return 0;
    }
    if (strcmp(ctermid(ct), "/dev/tty") != 0 || strcmp(ctermid(NULL), "/dev/tty") != 0) {
        return 0;
    }
    if (tmpnam(tn) != tn || tn[0] != '/' || tmpnam(NULL) == NULL) {
        return 0;
    }

    /* 2. tmpfile(): unlinked inode (st_nlink == 0, mode 0600), write/seek/read, fgetpos/fsetpos */
    fp = tmpfile();
    if (fp == NULL) {
        return 0;
    }
    if (fstat(fileno(fp), &st) != 0 || st.st_nlink != 0 || (st.st_mode & 0777) != 0600) {
        fclose(fp);
        return 0;
    }
    if (fwrite("ab\0cd\nline2;tail", 1, 16, fp) != 16 || fflush(fp) != 0) {
        fclose(fp);
        return 0;
    }
    if (fseek(fp, 6, SEEK_SET) != 0 || fgetpos(fp, &pos) != 0) {
        fclose(fp);
        return 0;
    }
    rewind(fp);
    /* getline preserves embedded NUL byte */
    n = getline(&line, &cap, fp);
    if (n != 6 || line == NULL || memcmp(line, "ab\0cd\n", 6) != 0 || line[6] != '\0') {
        free(line);
        fclose(fp);
        return 0;
    }
    /* fsetpos restores saved offset 6, getdelim with ';' then EOF without delimiter */
    if (fsetpos(fp, &pos) != 0) {
        free(line);
        fclose(fp);
        return 0;
    }
    n = getdelim(&line, &cap, ';', fp);
    if (n != 6 || strcmp(line, "line2;") != 0) {
        free(line);
        fclose(fp);
        return 0;
    }
    n = getline(&line, &cap, fp);
    if (n != 4 || strcmp(line, "tail") != 0) {
        free(line);
        fclose(fp);
        return 0;
    }
    if (getline(&line, &cap, fp) != -1 || !feof(fp)) {
        free(line);
        fclose(fp);
        return 0;
    }
    free(line);
    if (fclose(fp) != 0) {
        return 0;
    }

    /* fgetpos on a pipe fails with ESPIPE */
    {
        int pfd[2];
        FILE *pfp;

        if (pipe(pfd) != 0) {
            return 0;
        }
        pfp = fdopen(pfd[0], "r");
        if (pfp == NULL) {
            close(pfd[0]);
            close(pfd[1]);
            return 0;
        }
        errno = 0;
        if (fgetpos(pfp, &pos) != -1 || errno != ESPIPE) {
            fclose(pfp);
            close(pfd[1]);
            return 0;
        }
        fclose(pfp);
        close(pfd[1]);
    }

    /* 3. freopen (file redirect, NULL mode change, stdin redirect + scanf/vscanf/fscanf/vfscanf) */
    {
        int ok = 0;
        int x = 0;
        int y = 0;
        int saved_stdin = -1;
        int s1 = 0, s2 = 0, s3 = 0, s4 = 0;

        fp = fopen("/sio_re1.txt", "w+");
        if (fp == NULL || fputs("11 22\n", fp) == EOF || fclose(fp) != 0) {
            fp = NULL;
            goto cleanup_re;
        }
        fp = fopen("/sio_re2.txt", "w+");
        if (fp == NULL || fputs("33 44 55 66\n", fp) == EOF) {
            goto cleanup_re;
        }
        if (freopen("/sio_re1.txt", "r", fp) != fp) {
            fp = NULL;
            goto cleanup_re;
        }
        if (fscanf(fp, "%d", &x) != 1 || x != 11) {
            goto cleanup_re;
        }
        if (freopen(NULL, "rb", fp) != fp || call_vfscanf(fp, "%d", &y) != 1 || y != 22) {
            goto cleanup_re;
        }
        errno = 0;
        if (freopen("/no_such_dir_xyz/file", "r", fp) != NULL || errno != ENOENT) {
            fp = NULL;
            goto cleanup_re;
        }
        fp = NULL;
        saved_stdin = dup(STDIN_FILENO);
        if (saved_stdin < 0) {
            goto cleanup_re;
        }
        if (freopen("/sio_re2.txt", "r", stdin) == stdin
            && scanf("%d %d", &s1, &s2) == 2 && call_vscanf("%d %d", &s3, &s4) == 2
            && s1 == 33 && s2 == 44 && s3 == 55 && s4 == 66) {
            ok = 1;
        }
        if (dup2(saved_stdin, STDIN_FILENO) < 0 || close(saved_stdin) != 0
            || freopen(NULL, "r", stdin) != stdin) {
            ok = 0;
        }
    cleanup_re:
        if (fp != NULL) {
            fclose(fp);
        }
        (void)remove("/sio_re1.txt");
        (void)remove("/sio_re2.txt");
        if (!ok) {
            return 0;
        }
    }
    return 1;
}

static __attribute__((noinline)) int check_stdio_memstreams(void)
{
    char backing[24];
    FILE *fp;
    int v1 = 0;
    char w1[16] = {0};

    /* 1. fmemopen: read/write/seek/ungetc/fscanf/fileno(EBADF)/ENOSPC/NULL+w+ */
    memcpy(backing, "123 alpha \0extra", 16);
    fp = fmemopen(backing, 16, "r");
    if (fp == NULL) {
        return 0;
    }
    errno = 0;
    if (fileno(fp) != -1 || errno != EBADF
        || fscanf(fp, "%d %15s", &v1, w1) != 2 || v1 != 123 || strcmp(w1, "alpha") != 0
        || fgetc(fp) != ' ' || fgetc(fp) != '\0' || fgetc(fp) != 'e'
        || ungetc('E', fp) != 'E' || fgetc(fp) != 'E') {
        fclose(fp);
        return 0;
    }
    if (fclose(fp) != 0) {
        return 0;
    }
    errno = 0;
    if (fmemopen(NULL, 16, "r") != NULL || errno != EINVAL) {
        return 0;
    }
    fp = fmemopen(NULL, 8, "w+");
    if (fp == NULL) {
        return 0;
    }
    if (fwrite("1234567890", 1, 10, fp) != 8 || !ferror(fp) || errno != ENOSPC) {
        fclose(fp);
        return 0;
    }
    clearerr(fp);
    if (fseek(fp, 0, SEEK_SET) != 0 || fread(w1, 1, 8, fp) != 8 || memcmp(w1, "12345678", 8) != 0) {
        fclose(fp);
        return 0;
    }
    if (fclose(fp) != 0) {
        return 0;
    }

    /* 2. open_memstream: growth, fflush(NULL), fwide < 0, back-seek + flush + ftell/fgetpos */
    {
        char *mbuf = NULL;
        size_t msz = 0;
        fpos_t mpos;
        int ok = 0;

        fp = open_memstream(&mbuf, &msz);
        if (fp == NULL) {
            return 0;
        }
        errno = 0;
        if (fileno(fp) != -1 || errno != EBADF) {
            goto fail_ms;
        }
        if (fprintf(fp, "hello world") != 11 || fflush(NULL) != 0
            || msz != 11 || mbuf == NULL || strcmp(mbuf, "hello world") != 0) {
            goto fail_ms;
        }
        if (fseek(fp, 5, SEEK_SET) != 0 || fflush(fp) != 0 || msz != 5
            || strcmp(mbuf, "hello") != 0) {
            goto fail_ms;
        }
        /* Finding 1: ftell/fgetpos and failed fseek must preserve NUL at offset 5 */
        if (ftell(fp) != 5 || fgetpos(fp, &mpos) != 0 || strcmp(mbuf, "hello") != 0
            || fseek(fp, -1, SEEK_SET) != -1 || strcmp(mbuf, "hello") != 0) {
            goto fail_ms;
        }
        if (fseek(fp, 0, SEEK_END) != 0 || fseek(fp, 20, SEEK_SET) != 0
            || fputs("END", fp) == EOF) {
            goto fail_ms;
        }
        if (fclose(fp) == 0 && msz == 23 && memcmp(mbuf, "hello world", 11) == 0
            && mbuf[15] == '\0' && memcmp(mbuf + 20, "END", 4) == 0) {
            ok = 1;
        }
        fp = NULL;
    fail_ms:
        if (fp != NULL) {
            fclose(fp);
        }
        free(mbuf);
        return ok;
    }
}

static __attribute__((noinline)) int check_stdio_review_regressions(void)
{
    /* freopen on memory stream (NULL -> EBADF, path -> file) and FD_CLOFORK preservation */
    char mem[8] = "hi";
    FILE *fp = fmemopen(mem, 2, "r");
    int ok = 0;

    if (fp == NULL) {
        return 0;
    }
    errno = 0;
    if (freopen(NULL, "r", fp) != NULL || errno != EBADF) {
        return 0;
    }
    fp = fmemopen(mem, 2, "r");
    if (fp != NULL && freopen("/sio_clofork.txt", "w+", fp) == fp) {
        int fd = fileno(fp);

        if (fd >= 0 && fcntl(fd, F_SETFD, FD_CLOFORK) == 0
            && freopen(NULL, "r+e", fp) == fp
            && fcntl(fileno(fp), F_GETFD) == (FD_CLOFORK | FD_CLOEXEC)) {
            ok = 1;
        }
        fclose(fp);
    }
    (void)remove("/sio_clofork.txt");
    return ok;
}

static __attribute__((noinline)) int check_stdio_edge_cases(void)
{
    FILE *fp;
    int fd;
    char line[64];

    /* C17 "wx" exclusive creation, fopen/fseek/ftell/ungetc/fgets + remove */
    fp = fopen("/plibc.txt", "wx+");
    if (fp == NULL) {
        return 0;
    }
    errno = 0;
    if (fopen("/plibc.txt", "wx") != NULL || errno != EEXIST) {
        fclose(fp);
        return 0;
    }
    if (fprintf(fp, "line1=%d\nline2\n", 99) != 15 || ftell(fp) != 15 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return 0;
    }
    if (fgetc(fp) != 'l' || ungetc('L', fp) != 'L') {
        fclose(fp);
        return 0;
    }
    if (fgets(line, sizeof(line), fp) == NULL || strcmp(line, "Line1=99\n") != 0) {
        fclose(fp);
        return 0;
    }
    if (fgets(line, sizeof(line), fp) == NULL || strcmp(line, "line2\n") != 0 || fclose(fp) != 0) {
        return 0;
    }

    /* fdopen validation (EBADF on closed fd, EINVAL on mode mismatch) and empty-format checks */
    errno = 0;
    if (fdopen(15, "r") != NULL || errno != EBADF) {
        return 0;
    }
    fd = open("/plibc.txt", O_RDONLY);
    if (fd < 0) {
        return 0;
    }
    errno = 0;
    if (fdopen(fd, "w") != NULL || errno != EINVAL) {
        (void)close(fd);
        return 0;
    }
    fp = fdopen(fd, "r");
    if (fp == NULL) {
        (void)close(fd);
        return 0;
    }
    errno = 0;
    if (fprintf(fp, "") != -1 || errno != EBADF) {
        fclose(fp);
        return 0;
    }
    errno = 0;
    if (dprintf(-1, "") != -1 || errno != EBADF) {
        fclose(fp);
        return 0;
    }
    errno = 0;
    if (dprintf(15, "") != -1 || errno != EBADF) {
        fclose(fp);
        return 0;
    }
    if (fclose(fp) != 0 || remove("/plibc.txt") != 0) {
        return 0;
    }
    if (!check_stdio_scanf_and_asprintf()
        || !check_stdio_lines_pos_tmp_freopen()
        || !check_stdio_memstreams()
        || !check_stdio_review_regressions()) {
        return 0;
    }
    return 1;
}

static __attribute__((noinline)) int check_core_libc(void)
{
    char *p;
    char *q;
    void *mapped;
    int nums[] = {9, -2, 7, 1, 5, 3};
    int key = 7;
    char sbuf[64];
    char *endp = NULL;

    /* 0. limits.h RISC-V64 unsigned char + promoted UCHAR_MAX + NAME_MAX + assert.h */
    check_assert_ndebug();
    assert(CHAR_MIN == 0 && CHAR_MAX == 255 && EOF < UCHAR_MAX && NAME_MAX == 255 && ATEXIT_MAX >= 32);

    /* 1. malloc / calloc / realloc / free + mmap / mprotect / munmap */
    p = (char *)malloc(128);
    q = (char *)calloc(16, 16);
    if (p == NULL || q == NULL || q[0] != 0 || q[255] != 0) {
        return 0;
    }
    strcpy(p, "micros-posix");
    p = (char *)realloc(p, 512);
    if (p == NULL || strcmp(p, "micros-posix") != 0) {
        return 0;
    }
    free(p);
    free(q);

    mapped = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapped == MAP_FAILED) {
        return 0;
    }
    memset(mapped, 0x42, 4096);
    if (mprotect(mapped, 4096, PROT_READ) != 0 || ((unsigned char *)mapped)[0] != 0x42) {
        return 0;
    }
    if (munmap(mapped, 4096) != 0) {
        return 0;
    }

    /* 2. qsort, bsearch, strtol, snprintf, ctype/strings, getopt, setenv/getenv/unsetenv */
    assert(isdigit('7') && toupper('a') == 'A' && strcasecmp("MicroS", "micros") == 0);
    qsort(nums, 6, sizeof(nums[0]), cmp_i32);
    if (nums[0] != -2 || nums[5] != 9 || bsearch(&key, nums, 6, sizeof(nums[0]), cmp_i32) == NULL) {
        return 0;
    }
    if (strtol("0x10", &endp, 0) != 16 || *endp != '\0') {
        return 0;
    }
    if (snprintf(sbuf, sizeof(sbuf), "%s=%#.4o", "ans", 7U) != 8 || strcmp(sbuf, "ans=0007") != 0) {
        return 0;
    }
    {
        char opt_a0[] = "prog";
        char opt_a1[] = "-ab";
        char opt_a2[] = "val";
        char *opt_argv[] = {opt_a0, opt_a1, opt_a2, NULL};

        optind = 1;
        opterr = 0;
        if (
            getopt(3, opt_argv, "ab:") != 'a'
            || getopt(3, opt_argv, "ab:") != 'b'
            || optarg == NULL
            || strcmp(optarg, "val") != 0
            || getopt(3, opt_argv, "ab:") != -1
        ) {
            return 0;
        }
    }
    if (
        setenv("POSIX_KEY", "ok123", 1) != 0
        || getenv("POSIX_KEY") == NULL
        || strcmp(getenv("POSIX_KEY"), "ok123") != 0
        || setenv("POSIX_KEY", "ok456", 1) != 0
        || strcmp(getenv("POSIX_KEY"), "ok456") != 0
        || unsetenv("POSIX_KEY") != 0
        || getenv("POSIX_KEY") != NULL
    ) {
        return 0;
    }

    if (!check_stdio_edge_cases()) {
        return 0;
    }
    printf("MICROS_POSIX_LIBC_CORE_PASS\n");
    return 1;
}

static int ts_ge(struct timespec a, struct timespec b)
{
    return a.tv_sec > b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec >= b.tv_nsec);
}

static int ts_between(struct timespec v, struct timespec lo, struct timespec hi)
{
    return ts_ge(v, lo) && ts_ge(hi, v);
}

static __attribute__((noinline)) int check_dirfd_at_and_atomic_flags(void)
{
    int d1 = -1;
    int d2 = -1;
    int fd = -1;
    int pfd[2] = {-1, -1};
    int dupfd = -1;
    int oldcwd = -1;
    struct stat st;
    char buf[64];
    char cwd[64];
    struct timespec ts[2];

    oldcwd = open(".", O_RDONLY | O_DIRECTORY);
    if (oldcwd < 0 || mkdir("/at1", 0755) != 0 || mkdir("/at2", 0755) != 0) {
        goto fail;
    }
    d1 = open("/at1", O_SEARCH | O_DIRECTORY);
    d2 = open("/at2", O_RDONLY | O_DIRECTORY);
    if (d1 < 0 || d2 < 0) {
        goto fail;
    }

    /* 1. openat, mkdirat, mkfifoat, symlinkat, readlinkat, fstatat, absolute ignores dirfd */
    fd = openat(d1, "f1", O_RDWR | O_CREAT | O_EXCL, 0644);
    if (fd < 0) {
        goto fail;
    }
    errno = 0;
    if (openat(29, "f1", O_RDONLY) != -1 || errno != EBADF) {
        goto fail;
    }
    errno = 0;
    if (openat(fd, "f1", O_RDONLY) != -1 || errno != ENOTDIR) {
        goto fail;
    }
    if (fstatat(29, "/at1/f1", &st, 0) != 0 || !S_ISREG(st.st_mode) || st.st_size != 0) {
        goto fail;
    }
    if (mkdirat(d1, "sub", 0755) != 0 || mkfifoat(d1, "fifo", 0640) != 0
        || symlinkat("f1", d1, "sym") != 0) {
        goto fail;
    }
    memset(buf, 0, sizeof(buf));
    if (readlinkat(d1, "sym", buf, sizeof(buf)) != 2 || memcmp(buf, "f1", 2) != 0
        || readlinkat(d1, "sym", buf, 0) != 0) {
        goto fail;
    }
    if (fstatat(d1, "sym", &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISLNK(st.st_mode)
        || fstatat(d1, "sym", &st, 0) != 0 || !S_ISREG(st.st_mode)) {
        goto fail;
    }

    /* 2. fchmodat (0 & AT_SYMLINK_NOFOLLOW), fchownat, lchown, faccessat, linkat validation */
    errno = 0;
    if (fchmodat(d1, "sym", 0600, AT_SYMLINK_NOFOLLOW) != -1 || errno != ENOTSUP) {
        goto fail;
    }
    if (fchmodat(d1, "f1", 0640, AT_SYMLINK_NOFOLLOW) != 0
        || fstatat(d1, "f1", &st, 0) != 0 || (st.st_mode & 0777U) != 0640U) {
        goto fail;
    }
    if (fchownat(d1, "sym", 123, 456, AT_SYMLINK_NOFOLLOW) != 0
        || fstatat(d1, "sym", &st, AT_SYMLINK_NOFOLLOW) != 0
        || st.st_uid != 123 || st.st_gid != 456
        || lchown("/at1/sym", 0, 0) != 0) {
        goto fail;
    }
    if (faccessat(d1, "f1", R_OK | W_OK, AT_EACCESS) != 0) {
        goto fail;
    }
    errno = 0;
    if (faccessat(d1, "f1", R_OK, 0x1000) != -1 || errno != EINVAL) {
        goto fail;
    }
    errno = 0;
    if (linkat(d1, "f1", d2, "h1", 0x1000) != -1 || errno != EINVAL) {
        goto fail;
    }

    /* 3. utimensat + futimens + authoritative VFS clock + clock_settime sync + ctime */
    {
        struct timespec set_t = {1700005000, 0};
        struct timespec before = {0};
        struct timespec after = {0};
        struct timespec past_ts[2] = {{1000, 123456789L}, {2000, 987654321L}};
        struct timespec fut_ts[2] = {{0, UTIME_OMIT}, {1900000000, 555555555L}};
        struct timespec sym_ts[2] = {{1700004000, 111L}, {1700004001, 222L}};

        if (clock_settime(CLOCK_REALTIME, &set_t) != 0
            || clock_gettime(CLOCK_REALTIME, &before) != 0
            || utimensat(d1, "f1", past_ts, 0) != 0
            || clock_gettime(CLOCK_REALTIME, &after) != 0
            || fstatat(d1, "f1", &st, 0) != 0
            || st.st_atim.tv_sec != 1000 || st.st_atim.tv_nsec != 123456789L
            || st.st_mtim.tv_sec != 2000 || st.st_mtim.tv_nsec != 987654321L
            || !ts_between(st.st_ctim, before, after)
            || clock_gettime(CLOCK_REALTIME, &before) != 0
            || futimens(fd, fut_ts) != 0
            || clock_gettime(CLOCK_REALTIME, &after) != 0
            || fstat(fd, &st) != 0
            || st.st_atim.tv_sec != 1000 || st.st_mtim.tv_sec != 1900000000
            || !ts_between(st.st_ctim, before, after)
            || utimensat(d1, "sym", sym_ts, AT_SYMLINK_NOFOLLOW) != 0
            || fstatat(d1, "sym", &st, AT_SYMLINK_NOFOLLOW) != 0
            || st.st_atim.tv_sec != 1700004000 || st.st_mtim.tv_sec != 1700004001
            || unlinkat(d1, "sym", 0) != 0
            || clock_gettime(CLOCK_REALTIME, &before) != 0
            || utimensat(d1, "f1", NULL, 0) != 0
            || clock_gettime(CLOCK_REALTIME, &after) != 0
            || fstat(fd, &st) != 0
            || !ts_between(st.st_atim, before, after)
            || !ts_between(st.st_mtim, before, after)
            || !ts_between(st.st_ctim, before, after)) {
            goto fail;
        }
    }
    ts[0].tv_sec = 0;
    ts[0].tv_nsec = 1000000000L;
    ts[1].tv_sec = 0;
    ts[1].tv_nsec = 0;
    errno = 0;
    if (futimens(fd, ts) != -1 || errno != EINVAL) {
        goto fail;
    }

    /* 4. O_SEARCH/O_EXEC F_GETFL + fdopendir EBADF/OK + read EBADF + fchdir + unlink nlink == 0 */
    if ((fcntl(d1, F_GETFL) & O_ACCMODE) != O_SEARCH
        || (errno = 0, fdopendir(d1) != NULL || errno != EBADF)) {
        goto fail;
    }
    {
        int rd1 = open("/at1", O_RDONLY | O_DIRECTORY);
        int xf = openat(d1, "f1", O_EXEC);
        DIR *dp;
        struct dirent *de;
        int found_f1 = 0;

        if (rd1 < 0 || xf >= 0 || errno != EACCES
            || fchmodat(d1, "f1", 0755, 0) != 0 || (xf = openat(d1, "f1", O_EXEC)) < 0
            || (fcntl(xf, F_GETFL) & O_ACCMODE) != O_EXEC
            || (errno = 0, read(xf, buf, 1) != -1 || errno != EBADF)
            || close(xf) != 0) {
            if (xf >= 0) {
                (void)close(xf);
            }
            if (rd1 >= 0) {
                (void)close(rd1);
            }
            goto fail;
        }
        dp = fdopendir(rd1);
        if (dp == NULL || dirfd(dp) != rd1) {
            (void)close(rd1);
            goto fail;
        }
        while ((de = readdir(dp)) != NULL) {
            if (strcmp(de->d_name, "f1") == 0) {
                found_f1 = 1;
            }
        }
        if (closedir(dp) != 0 || !found_f1) {
            goto fail;
        }
    }
    errno = 0;
    if (fchdir(fd) != -1 || errno != ENOTDIR
        || fchdir(d1) != 0 || getcwd(cwd, sizeof(cwd)) == NULL || strcmp(cwd, "/at1") != 0
        || fchdir(oldcwd) != 0
        || renameat(d1, "fifo", d2, "fifo_moved") != 0
        || unlinkat(d2, "fifo_moved", 0) != 0
        || unlinkat(d1, "sub", AT_REMOVEDIR) != 0
        || unlinkat(d1, "f1", 0) != 0
        || fstat(fd, &st) != 0 || st.st_nlink != 0) {
        goto fail;
    }

    /* 5. pipe2(O_CLOEXEC | O_CLOFORK | O_NONBLOCK) & dup3(O_CLOEXEC | O_CLOFORK) */
    if (pipe2(pfd, O_CLOEXEC | O_CLOFORK | O_NONBLOCK) != 0
        || fcntl(pfd[0], F_GETFD) != (FD_CLOEXEC | FD_CLOFORK)
        || fcntl(pfd[1], F_GETFD) != (FD_CLOEXEC | FD_CLOFORK)
        || (fcntl(pfd[0], F_GETFL) & O_NONBLOCK) == 0
        || (errno = 0, read(pfd[0], buf, 1) != -1 || errno != EAGAIN)) {
        goto fail;
    }
    errno = 0;
    if (dup3(pfd[0], pfd[0], 0) != -1 || errno != EINVAL) {
        goto fail;
    }
    dupfd = dup3(pfd[0], 24, O_CLOEXEC | O_CLOFORK);
    if (dupfd != 24 || fcntl(dupfd, F_GETFD) != (FD_CLOEXEC | FD_CLOFORK)) {
        goto fail;
    }

    (void)close(dupfd);
    (void)close(pfd[0]);
    (void)close(pfd[1]);
    (void)close(fd);
    (void)close(d1);
    (void)close(d2);
    (void)close(oldcwd);
    if (rmdir("/at1") != 0 || rmdir("/at2") != 0) {
        return 0;
    }
    return 1;

fail:
    if (dupfd >= 0) (void)close(dupfd);
    if (pfd[0] >= 0) (void)close(pfd[0]);
    if (pfd[1] >= 0) (void)close(pfd[1]);
    if (fd >= 0) (void)close(fd);
    if (d1 >= 0) (void)close(d1);
    if (d2 >= 0) (void)close(d2);
    if (oldcwd >= 0) {
        (void)fchdir(oldcwd);
        (void)close(oldcwd);
    }
    return 0;
}

static __attribute__((noinline)) int check_fs_and_errno(void)
{
    int pfd[2];
    int fd;
    int dfd;
    struct stat st;
    char buf[32];
    char cwd[128];
    DIR *dir;
    struct dirent *ent;
    int saw_item = 0;

    /* 1. isatty, errno checks (ENOENT including empty path "", EBADF, ENOTTY) */
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        return 0;
    }
    errno = 0;
    if (open("/no_such_posix_file", O_RDONLY) != -1 || errno != ENOENT) {
        return 0;
    }
    errno = 0;
    if (open("", O_RDONLY) != -1 || errno != ENOENT) {
        return 0;
    }
    errno = 0;
    if (close(55) != -1 || errno != EBADF) {
        return 0;
    }

    /* 2. pipe + fcntl (F_GETFD/F_SETFD/F_DUPFD_CLOEXEC) + read/write + isatty(pipe)==0/ENOTTY */
    if (pipe(pfd) != 0) {
        return 0;
    }
    errno = 0;
    if (isatty(pfd[0]) != 0 || errno != ENOTTY) {
        return 0;
    }
    dfd = fcntl(pfd[1], F_DUPFD_CLOEXEC, 10);
    if (
        dfd < 10
        || fcntl(dfd, F_GETFD) != FD_CLOEXEC
        || write(dfd, "pipe!", 5) != 5
        || read(pfd[0], buf, 5) != 5
        || memcmp(buf, "pipe!", 5) != 0
        || close(dfd) != 0
        || close(pfd[0]) != 0
        || close(pfd[1]) != 0
    ) {
        return 0;
    }

    /* 3. mkdir/chdir/getcwd/open/fstat/lseek(EINVAL)/chmod/access/opendir/rewinddir/unlink/rmdir */
    if (
        mkdir("/pdir", 0755) != 0
        || chdir("/pdir") != 0
        || getcwd(cwd, sizeof(cwd)) == NULL
        || strcmp(cwd, "/pdir") != 0
    ) {
        return 0;
    }
    fd = open("item", O_RDWR | O_CREAT | O_EXCL, 0644);
    if (
        fd < 0
        || write(fd, "abcd", 4) != 4
        || fstat(fd, &st) != 0
        || !S_ISREG(st.st_mode)
        || st.st_size != 4
        || (errno = 0, lseek(fd, -10, SEEK_SET) != (off_t)-1 || errno != EINVAL)
        || fchmod(fd, 0600) != 0
        || fstat(fd, &st) != 0
        || (st.st_mode & 0777U) != 0600U
        || close(fd) != 0
        || access("/pdir/item", R_OK | W_OK) != 0
    ) {
        return 0;
    }
    dir = opendir("/pdir");
    if (dir == NULL) {
        return 0;
    }
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, "item") == 0 && ent->d_type == DT_REG) {
            saw_item = 1;
        }
    }
    if (!saw_item) {
        (void)closedir(dir);
        return 0;
    }
    /* Verify rewinddir() rewinds VFS directory cursor and preserves errno. */
    errno = ENOENT;
    rewinddir(dir);
    if (errno != ENOENT) {
        (void)closedir(dir);
        return 0;
    }
    saw_item = 0;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, "item") == 0 && ent->d_type == DT_REG) {
            saw_item = 1;
        }
    }
    if (closedir(dir) != 0 || !saw_item) {
        return 0;
    }
    /* 4. Symlinks, readlink, lstat, O_NOFOLLOW, dangling O_CREAT/O_EXCL, ELOOP,
     * authoritative getcwd() across dir-symlink, CWD rename, and exec via symlink! */
    {
        char lbuf[32];
        pid_t cpid;
        int cstatus = 0;

        if (
            symlink("item", "/pdir/slink") != 0
            || lstat("/pdir/slink", &st) != 0
            || !S_ISLNK(st.st_mode)
            || st.st_size != 4
            || (errno = 0, lstat("/pdir/slink/", &st) != -1 || errno != ENOTDIR)
            || stat("/pdir/slink", &st) != 0
            || !S_ISREG(st.st_mode)
            || st.st_size != 4
            || readlink("/pdir/slink", lbuf, sizeof(lbuf)) != 4
            || memcmp(lbuf, "item", 4) != 0
            || readlink("/pdir/slink", lbuf, 2) != 2
            || memcmp(lbuf, "it", 2) != 0
            || readlink("/pdir/slink", lbuf, 0) != 0
            || (errno = 0, readlink("/pdir/item", lbuf, sizeof(lbuf)) != -1 || errno != EINVAL)
            || (errno = 0, readlink("/dev/console", lbuf, sizeof(lbuf)) != -1 || errno != EINVAL)
            || (errno = 0, open("/pdir/slink", O_RDONLY | O_NOFOLLOW) != -1 || errno != ELOOP)
        ) {
            return 0;
        }
        fd = open("/pdir/slink", O_RDONLY);
        if (fd < 0 || read(fd, buf, 4) != 4 || memcmp(buf, "abcd", 4) != 0 || close(fd) != 0) {
            return 0;
        }
        if (
            symlink("created", "/pdir/dangle") != 0
            || (errno = 0, open("/pdir/dangle", O_WRONLY | O_CREAT | O_EXCL, 0644) != -1 || errno != EEXIST)
        ) {
            return 0;
        }
        fd = open("/pdir/dangle", O_WRONLY | O_CREAT, 0644);
        if (fd < 0 || close(fd) != 0 || stat("/pdir/created", &st) != 0 || !S_ISREG(st.st_mode)) {
            return 0;
        }
        if (unlink("/pdir/dangle") != 0 || unlink("/pdir/created") != 0 || unlink("/pdir/slink") != 0) {
            return 0;
        }
        if (
            symlink("/pdir/cyc", "/pdir/cyc") != 0
            || (errno = 0, stat("/pdir/cyc", &st) != -1 || errno != ELOOP)
            || unlink("/pdir/cyc") != 0
            || symlink("/pdir", "/dlink") != 0
            || chdir("/dlink") != 0
            || getcwd(cwd, sizeof(cwd)) == NULL
            || strcmp(cwd, "/pdir") != 0
            || rename("/pdir", "/pdir2") != 0
            || getcwd(cwd, sizeof(cwd)) == NULL
            || strcmp(cwd, "/pdir2") != 0
            || symlink("/sbin/posixtest", "/pdir2/pt_sym") != 0
        ) {
            return 0;
        }
        cpid = fork();
        if (cpid < 0) {
            return 0;
        }
        if (cpid == 0) {
            char *const cargv[] = {"pt_sym", "cwd_check", "/pdir2", NULL};

            (void)execve("/pdir2/pt_sym", cargv, environ);
            _exit(97);
        }
        if (waitpid(cpid, &cstatus, 0) != cpid || !WIFEXITED(cstatus) || WEXITSTATUS(cstatus) != 0) {
            return 0;
        }
        if (unlink("/dlink") != 0 || unlink("/pdir2/pt_sym") != 0) {
            return 0;
        }
        /* 5. Advisory fcntl byte-range record locks (F_GETLK/F_SETLK/F_SETLKW, EDEADLK,
         * close-any-fd release, and fork non-inheritance). */
        {
            int lfd = open("/pdir2/lockf", O_RDWR | O_CREAT | O_EXCL, 0644);
            int c2p[2];
            int p2c[2];
            struct flock fl;
            char ch = 0;

            if (lfd < 0 || write(lfd, "0123456789", 10) != 10
                || pipe(c2p) != 0 || pipe(p2c) != 0) {
                return 0;
            }
            memset(&fl, 0, sizeof(fl));
            fl.l_type = F_WRLCK;
            fl.l_whence = SEEK_SET;
            fl.l_start = 0;
            fl.l_len = 10;
            if (fcntl(lfd, F_SETLK, &fl) != 0) {
                return 0;
            }
            fl.l_type = F_RDLCK;
            fl.l_start = 20;
            fl.l_len = 10;
            if (fcntl(lfd, F_SETLK, &fl) != 0) {
                return 0;
            }
            cpid = fork();
            if (cpid < 0) {
                return 0;
            }
            if (cpid == 0) {
                struct flock cfl;
                char msg = 'O';
                int rc;

                (void)close(c2p[0]);
                (void)close(p2c[1]);
                /* Verify fork did NOT inherit locks: F_GETLK sees parent's WRLCK + PID,
                 * and F_GETLK on unlocked range sets ONLY l_type=F_UNLCK leaving other fields intact. */
                memset(&cfl, 0, sizeof(cfl));
                cfl.l_type = F_WRLCK;
                cfl.l_whence = SEEK_CUR;
                cfl.l_start = 100;
                cfl.l_len = 10;
                cfl.l_pid = 777;
                if (fcntl(lfd, F_GETLK, &cfl) != 0 || cfl.l_type != F_UNLCK
                    || cfl.l_whence != SEEK_CUR || cfl.l_start != 100
                    || cfl.l_len != 10 || cfl.l_pid != 777) {
                    _exit(80);
                }
                memset(&cfl, 0, sizeof(cfl));
                cfl.l_type = F_RDLCK;
                cfl.l_whence = SEEK_SET;
                cfl.l_start = 0;
                cfl.l_len = 10;
                if (fcntl(lfd, F_GETLK, &cfl) != 0 || cfl.l_type != F_WRLCK
                    || cfl.l_whence != SEEK_SET || cfl.l_start != 0 || cfl.l_len != 10
                    || cfl.l_pid != getppid()) {
                    _exit(81);
                }
                /* F_SETLK on parent's WRLCK fails with EAGAIN; shared RDLCK on [20,30) succeeds. */
                cfl.l_type = F_WRLCK;
                errno = 0;
                if (fcntl(lfd, F_SETLK, &cfl) != -1 || errno != EAGAIN) {
                    _exit(82);
                }
                cfl.l_type = F_RDLCK;
                cfl.l_start = 20;
                cfl.l_len = 10;
                if (fcntl(lfd, F_SETLK, &cfl) != 0) {
                    _exit(83);
                }
                /* Acquire WRLCK [40,50) and run symmetric EDEADLK handshake with parent. */
                cfl.l_type = F_WRLCK;
                cfl.l_start = 40;
                cfl.l_len = 10;
                if (fcntl(lfd, F_SETLK, &cfl) != 0 || write(c2p[1], "R", 1) != 1) {
                    _exit(84);
                }
                cfl.l_type = F_WRLCK;
                cfl.l_start = 0;
                cfl.l_len = 10;
                errno = 0;
                rc = fcntl(lfd, F_SETLKW, &cfl);
                if (rc == -1) {
                    if (errno != EDEADLK) {
                        _exit(85);
                    }
                    msg = 'D';
                    cfl.l_type = F_UNLCK;
                    cfl.l_start = 40;
                    cfl.l_len = 10;
                    if (fcntl(lfd, F_SETLK, &cfl) != 0) {
                        _exit(86);
                    }
                }
                if (write(c2p[1], &msg, 1) != 1 || read(p2c[0], &ch, 1) != 1) {
                    _exit(87);
                }
                /* Release [0,50) if held, then wait for parent's close(dup_fd) to release [0,10)! */
                cfl.l_type = F_UNLCK;
                cfl.l_start = 0;
                cfl.l_len = 0;
                if (fcntl(lfd, F_SETLK, &cfl) != 0 || write(c2p[1], "U", 1) != 1
                    || read(p2c[0], &ch, 1) != 1) {
                    _exit(88);
                }
                /* Verify signal interruption (EINTR) on blocking F_SETLKW via CLOCK_MONOTONIC timer! */
                {
                    struct sigaction lsa;
                    struct sigevent lsev;
                    struct itimerspec lits;
                    timer_t ltid = 0;

                    memset(&lsa, 0, sizeof(lsa));
                    lsa.sa_sigaction = on_sigusr1;
                    lsa.sa_flags = SA_SIGINFO;
                    sigemptyset(&lsa.sa_mask);
                    sig_got_signo = 0;
                    lsev.sigev_notify = SIGEV_SIGNAL;
                    lsev.sigev_signo = SIGUSR1;
                    lsev.sigev_value.sival_int = 0;
                    memset(&lits, 0, sizeof(lits));
                    lits.it_value.tv_nsec = 20000000L;
                    lits.it_interval.tv_nsec = 20000000L;
                    cfl.l_type = F_WRLCK;
                    cfl.l_start = 0;
                    cfl.l_len = 10;
                    if (sigaction(SIGUSR1, &lsa, NULL) != 0
                        || timer_create(CLOCK_MONOTONIC, &lsev, &ltid) != 0
                        || timer_settime(ltid, 0, &lits, NULL) != 0
                        || (errno = 0, fcntl(lfd, F_SETLKW, &cfl) != -1 || errno != EINTR)
                        || sig_got_signo != SIGUSR1
                        || timer_delete(ltid) != 0
                        || write(c2p[1], "I", 1) != 1) {
                        _exit(90);
                    }
                }
                cfl.l_type = F_WRLCK;
                cfl.l_start = 0;
                cfl.l_len = 10;
                if (fcntl(lfd, F_SETLKW, &cfl) != 0 || write(c2p[1], "W", 1) != 1) {
                    _exit(89);
                }
                _exit(0);
            }
            (void)close(c2p[1]);
            (void)close(p2c[0]);
            if (read(c2p[0], &ch, 1) != 1 || ch != 'R') {
                return 0;
            }
            fl.l_type = F_WRLCK;
            fl.l_whence = SEEK_SET;
            fl.l_start = 40;
            fl.l_len = 10;
            errno = 0;
            int prc = fcntl(lfd, F_SETLKW, &fl);
            int p_deadlk = (prc == -1 && errno == EDEADLK);
            if (prc == -1 && !p_deadlk) {
                return 0;
            }
            if (p_deadlk) {
                fl.l_type = F_UNLCK;
                fl.l_start = 0;
                fl.l_len = 10;
                if (fcntl(lfd, F_SETLK, &fl) != 0) {
                    return 0;
                }
            }
            if (read(c2p[0], &ch, 1) != 1 || (p_deadlk ? ch != 'O' : ch != 'D')) {
                return 0;
            }
            if (write(p2c[1], "G", 1) != 1 || read(c2p[0], &ch, 1) != 1 || ch != 'U') {
                return 0;
            }
            /* Close-any-fd release: lock [0,10), dup(lfd), tell child, wait for EINTR ('I'),
             * then close(dup_fd) -> child acquires [0,10)! */
            fl.l_type = F_WRLCK;
            fl.l_start = 0;
            fl.l_len = 10;
            int dup_lfd = dup(lfd);
            if (dup_lfd < 0 || fcntl(lfd, F_SETLK, &fl) != 0
                || write(p2c[1], "L", 1) != 1
                || read(c2p[0], &ch, 1) != 1 || ch != 'I'
                || close(dup_lfd) != 0
                || read(c2p[0], &ch, 1) != 1 || ch != 'W'
                || close(c2p[0]) != 0 || close(p2c[1]) != 0
                || waitpid(cpid, &cstatus, 0) != cpid
                || !WIFEXITED(cstatus) || WEXITSTATUS(cstatus) != 0
                || close(lfd) != 0 || unlink("/pdir2/lockf") != 0) {
                return 0;
            }
        }
        /* 6. O_CLOFORK / F_DUPFD_CLOFORK + poll / ppoll / select / pselect! */
        {
            int cfd = open("/pdir2/item", O_RDONLY | O_CLOFORK);
            int dfd_cf;
            int dfd_keep;
            int mp[2];
            struct pollfd pfds[3];
            fd_set rfds;
            struct timeval tv = {.tv_sec = 0, .tv_usec = 10000};
            char b = 0;

            if (cfd < 0 || fcntl(cfd, F_GETFD) != FD_CLOFORK) {
                return 0;
            }
            dfd_cf = fcntl(cfd, F_DUPFD_CLOFORK, 0);
            dfd_keep = dup(cfd);
            if (dfd_cf < 0 || fcntl(dfd_cf, F_GETFD) != FD_CLOFORK
                || dfd_keep < 0 || fcntl(dfd_keep, F_GETFD) != 0
                || pipe(mp) != 0) {
                return 0;
            }
            /* Immediate poll: read end not ready, write end POLLOUT, closed fd 14 -> POLLNVAL, negative fd -> 0. */
            pfds[0] = (struct pollfd){.fd = mp[0], .events = POLLIN, .revents = 0};
            pfds[1] = (struct pollfd){.fd = mp[1], .events = POLLOUT, .revents = 0};
            pfds[2] = (struct pollfd){.fd = -5, .events = POLLIN, .revents = 0};
            if (poll(pfds, 3, 0) != 1 || pfds[0].revents != 0 || pfds[1].revents != POLLOUT
                || pfds[2].revents != 0) {
                return 0;
            }
            pfds[0] = (struct pollfd){.fd = 14, .events = POLLIN, .revents = 0};
            if (poll(pfds, 1, 0) != 1 || pfds[0].revents != POLLNVAL) {
                return 0;
            }
            /* select on closed fd 14 fails with EBADF; timed select on empty pipe returns 0. */
            FD_ZERO(&rfds);
            FD_SET(14, &rfds);
            errno = 0;
            if (select(15, &rfds, NULL, NULL, &tv) != -1 || errno != EBADF) {
                return 0;
            }
            FD_ZERO(&rfds);
            FD_SET(mp[0], &rfds);
            tv.tv_sec = 0;
            tv.tv_usec = 10000;
            if (select(mp[0] + 1, &rfds, NULL, NULL, &tv) != 0) {
                return 0;
            }
            cpid = fork();
            if (cpid < 0) {
                return 0;
            }
            if (cpid == 0) {
                struct stat cst;

                /* Verify O_CLOFORK and F_DUPFD_CLOFORK fds are closed in child, while dup fd is open! */
                if ((errno = 0, fstat(cfd, &cst) != -1 || errno != EBADF)
                    || (errno = 0, fstat(dfd_cf, &cst) != -1 || errno != EBADF)
                    || fstat(dfd_keep, &cst) != 0) {
                    _exit(71);
                }
                (void)close(mp[0]);
                if (write(mp[1], "P", 1) != 1) {
                    _exit(72);
                }
                (void)close(mp[1]);
                _exit(0);
            }
            (void)close(mp[1]);
            /* Blocking poll(-1) wakes when child writes 'P'! */
            pfds[0] = (struct pollfd){.fd = mp[0], .events = POLLIN, .revents = 0};
            if (poll(pfds, 1, -1) != 1 || (pfds[0].revents & POLLIN) == 0
                || read(mp[0], &b, 1) != 1 || b != 'P') {
                return 0;
            }
            /* Blocking pselect(NULL) wakes with readfds set when child closes mp[1] (EOF/POLLHUP)! */
            FD_ZERO(&rfds);
            FD_SET(mp[0], &rfds);
            if (pselect(mp[0] + 1, &rfds, NULL, NULL, NULL, NULL) != 1
                || !FD_ISSET(mp[0], &rfds)
                || read(mp[0], &b, 1) != 0) {
                return 0;
            }
            if (waitpid(cpid, &cstatus, 0) != cpid || !WIFEXITED(cstatus) || WEXITSTATUS(cstatus) != 0
                || close(mp[0]) != 0 || close(cfd) != 0 || close(dfd_cf) != 0 || close(dfd_keep) != 0) {
                return 0;
            }
            /* Verify pipe POLLERR on write end when read end is closed. */
            if (pipe(mp) != 0 || close(mp[0]) != 0) {
                return 0;
            }
            pfds[0] = (struct pollfd){.fd = mp[1], .events = POLLOUT, .revents = 0};
            if (poll(pfds, 1, 0) != 1 || pfds[0].revents != POLLERR || close(mp[1]) != 0) {
                return 0;
            }
            /* Verify ppoll() unblocking an already-pending SIGUSR1 returns EINTR and restores mask,
             * and posix_openpt(O_CLOFORK) sets FD_CLOFORK! */
            {
                struct sigaction psa;
                sigset_t blk;
                sigset_t empty;
                sigset_t cur;
                int ptm;

                if (pipe(mp) != 0) {
                    return 0;
                }
                memset(&psa, 0, sizeof(psa));
                psa.sa_sigaction = on_sigusr1;
                psa.sa_flags = SA_SIGINFO;
                sigemptyset(&psa.sa_mask);
                sigemptyset(&blk);
                sigaddset(&blk, SIGUSR1);
                sigemptyset(&empty);
                sig_got_signo = 0;
                pfds[0] = (struct pollfd){.fd = mp[0], .events = POLLIN, .revents = 0};
                if (sigaction(SIGUSR1, &psa, NULL) != 0
                    || sigprocmask(SIG_SETMASK, &blk, NULL) != 0
                    || raise(SIGUSR1) != 0
                    || sig_got_signo != 0
                    || (errno = 0, ppoll(pfds, 1, NULL, &empty) != -1 || errno != EINTR)
                    || sig_got_signo != SIGUSR1
                    || sigprocmask(SIG_SETMASK, NULL, &cur) != 0
                    || !sigismember(&cur, SIGUSR1)
                    || sigprocmask(SIG_SETMASK, &empty, NULL) != 0
                    || close(mp[0]) != 0 || close(mp[1]) != 0) {
                    return 0;
                }
                ptm = posix_openpt(O_RDWR | O_NOCTTY | O_CLOFORK);
                if (ptm < 0 || fcntl(ptm, F_GETFD) != FD_CLOFORK || close(ptm) != 0) {
                    return 0;
                }
            }
        }
    }
    if (
        chdir("/etc") != 0
        || getcwd(cwd, sizeof(cwd)) == NULL
        || strcmp(cwd, "/etc") != 0
        || unlink("/pdir2/item") != 0
        || rmdir("/pdir2") != 0
        || !check_dirfd_at_and_atomic_flags()
    ) {
        return 0;
    }
    printf("MICROS_POSIX_LIBC_FS_PASS\n");
    return 1;
}

static __attribute__((noinline)) void touch_lower_stack_page(void)
{
    volatile char buf[4096];

    buf[0] = 1;
    buf[4095] = 2;
}

static __attribute__((noinline)) int raise_crossing_next_page(size_t extra_pages)
{
    volatile char anchor = 0;
    size_t rem = (size_t)((uintptr_t)&anchor & 4095U);
    size_t pad_len = extra_pages * 4096U + (rem > 192U ? (rem - 192U) : (4096U + rem - 192U));
    volatile char pad[pad_len];

    pad[pad_len - 1U] = 1;
    sig_got_signo = 0;
    if (raise(SIGUSR1) != 0 || sig_got_signo != SIGUSR1) {
        return 0;
    }
    return (int)pad[pad_len - 1U];
}

static __attribute__((noinline)) int check_proc_signals_and_timers(void)
{
    struct sigaction act;
    struct timespec t0;
    struct timespec t1;
    struct timespec req = {.tv_sec = 0, .tv_nsec = 20000000L};
    struct sigevent sev;
    struct itimerspec its;
    timer_t tid = 0;
    pid_t pid;
    int status = 0;
    int spfd[2];
    char sbyte = 0;

    /* 1. Unknown sa_flags -> EINVAL; SA_RESTART round-trips; SA_SIGINFO + raise + async write/getppid */
    memset(&act, 0, sizeof(act));
    act.sa_handler = SIG_IGN;
    act.sa_flags = 0x40000000;
    errno = 0;
    if (sigaction(SIGUSR1, &act, NULL) != -1 || errno != EINVAL) {
        return 0;
    }
    memset(&act, 0, sizeof(act));
    act.sa_sigaction = on_sigusr1;
    act.sa_flags = SA_SIGINFO | SA_RESTART;
    if (sigaction(SIGUSR1, &act, NULL) != 0) {
        return 0;
    }
    memset(&act, 0, sizeof(act));
    if (sigaction(SIGUSR1, NULL, &act) != 0 || (act.sa_flags & SA_RESTART) == 0) {
        return 0;
    }
    if (pipe(spfd) != 0) {
        return 0;
    }
    sig_pipe_wfd = spfd[1];
    memset(&act, 0, sizeof(act));
    act.sa_sigaction = on_sigusr1;
    act.sa_flags = SA_SIGINFO;
    sigemptyset(&act.sa_mask);
    sig_got_signo = 0;
    sig_got_info = 0;
    sig_got_ppid = 0;
    errno = ENOENT;
    if (
        sigaction(SIGUSR1, &act, NULL) != 0
        || raise(SIGUSR1) != 0
        || sig_got_signo != SIGUSR1
        || sig_got_info != 1
        || sig_got_ppid != 1
        || errno != ENOENT
        || read(spfd[0], &sbyte, 1) != 1
        || sbyte != 'S'
    ) {
        sig_pipe_wfd = -1;
        (void)close(spfd[0]);
        (void)close(spfd[1]);
        return 0;
    }
    sig_pipe_wfd = -1;
    if (close(spfd[0]) != 0 || close(spfd[1]) != 0) {
        return 0;
    }

    /* 1b. Signal delivery across post-fork COW and untouched demand-zero dynamic stack pages. */
    touch_lower_stack_page();
    pid = fork();
    if (pid < 0) {
        return 0;
    }
    if (pid == 0) {
        if (!raise_crossing_next_page(0) || !raise_crossing_next_page(2)) {
            _exit(77);
        }
        _exit(0);
    }
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return 0;
    }

    /* 2. clock_gettime + nanosleep + POSIX timer_create/settime/delete */
    if (
        clock_gettime(CLOCK_MONOTONIC, &t0) != 0
        || nanosleep(&req, NULL) != 0
        || clock_gettime(CLOCK_MONOTONIC, &t1) != 0
    ) {
        return 0;
    }
    if ((t1.tv_sec - t0.tv_sec) * 1000000000LL + (t1.tv_nsec - t0.tv_nsec) < 20000000LL) {
        return 0;
    }
    sev.sigev_notify = SIGEV_SIGNAL;
    sev.sigev_signo = SIGUSR1;
    sev.sigev_value.sival_int = 0;
    sig_got_signo = 0;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_nsec = 20000000L;
    if (
        timer_create(CLOCK_MONOTONIC, &sev, &tid) != 0
        || timer_settime(tid, 0, &its, NULL) != 0
    ) {
        return 0;
    }
    while (sig_got_signo != SIGUSR1) {
        struct timespec wait_ts = {.tv_sec = 0, .tv_nsec = 100000000L};

        (void)nanosleep(&wait_ts, NULL);
    }
    if (timer_delete(tid) != 0) {
        return 0;
    }

    /* 3. getpid/getppid(preserves errno)/getuid + execve(E2BIG) + fork + execvp + waitpid */
    errno = ENOENT;
    if (getpid() <= 1 || getppid() <= 1 || errno != ENOENT || getuid() != 0 || geteuid() != 0) {
        return 0;
    }
    {
        char arg_a[] = "a";
        char *big_args[34];

        for (size_t i = 0; i < 33U; ++i) {
            big_args[i] = arg_a;
        }
        big_args[33] = NULL;
        errno = 0;
        if (execve("/sbin/posixtest", big_args, environ) != -1 || errno != E2BIG) {
            return 0;
        }
    }
    if (setenv("PATH", "/bin:/sbin", 1) != 0) {
        return 0;
    }
    pid = fork();
    if (pid < 0) {
        return 0;
    }
    if (pid == 0) {
        char *const args[] = {"posixtest", "exec_ok", NULL};

        (void)execvp("posixtest", args);
        _exit(99);
    }
    if (
        waitpid(pid, &status, 0) != pid
        || !WIFEXITED(status)
        || WEXITSTATUS(status) != 42
    ) {
        return 0;
    }

    /* 4. fork + setpgid + execvp + post-exec setpgid(EACCES) + killpg(child, SIGTERM) */
    {
        int rfd[2];
        char rbyte = 0;

        if (pipe(rfd) != 0) {
            return 0;
        }
        pid = fork();
        if (pid < 0) {
            (void)close(rfd[0]);
            (void)close(rfd[1]);
            return 0;
        }
        if (pid == 0) {
            char *const args[] = {"posixtest", "pause_ready", NULL};

            (void)close(rfd[0]);
            if (setpgid(0, 0) != 0 || dup2(rfd[1], STDOUT_FILENO) < 0) {
                _exit(93);
            }
            (void)close(rfd[1]);
            (void)execvp("posixtest", args);
            _exit(94);
        }
        (void)close(rfd[1]);
        if (
            read(rfd[0], &rbyte, 1) != 1
            || rbyte != 'R'
            || close(rfd[0]) != 0
            || (errno = 0, setpgid(pid, pid) != -1 || errno != EACCES)
            || killpg(pid, SIGTERM) != 0
            || waitpid(pid, &status, 0) != pid
            || !WIFSIGNALED(status)
            || WTERMSIG(status) != SIGTERM
        ) {
            return 0;
        }
    }

    /* 5. fork + non-root killpg(1, 0)==EPERM vs kill(-1, 0)==0 + atexit LIFO + stdio flush */
    {
        int afd[2];
        char abuf[4] = {0};

        if (pipe(afd) != 0) {
            return 0;
        }
        pid = fork();
        if (pid < 0) {
            (void)close(afd[0]);
            (void)close(afd[1]);
            return 0;
        }
        if (pid == 0) {
            (void)close(afd[0]);
            if (setpgid(0, 0) != 0 || setuid(1000) != 0) {
                _exit(90);
            }
            if (
                kill(-1, 0) != 0
                || killpg(getpgrp(), 0) != 0
                || (errno = 0, killpg(1, 0) != -1 || errno != EPERM)
            ) {
                _exit(95);
            }
            if (dup2(afd[1], STDOUT_FILENO) < 0) {
                _exit(91);
            }
            (void)close(afd[1]);
            if (atexit(on_atexit_first) != 0 || atexit(on_atexit_second) != 0) {
                _exit(92);
            }
            exit(0);
        }
        (void)close(afd[1]);
        if (
            read(afd[0], abuf, sizeof(abuf)) != 2
            || memcmp(abuf, "21", 2) != 0
            || close(afd[0]) != 0
            || waitpid(pid, &status, 0) != pid
            || !WIFEXITED(status)
            || WEXITSTATUS(status) != 0
        ) {
            return 0;
        }
    }

    printf("MICROS_POSIX_LIBC_PROC_PASS\n");
    return 1;
}

int main(int argc, char *argv[])
{
    if (argc == 2 && strcmp(argv[1], "exec_ok") == 0) {
        return 42;
    }
    if (argc == 3 && strcmp(argv[1], "cwd_check") == 0) {
        char got[64];

        return (getcwd(got, sizeof(got)) != NULL && strcmp(got, argv[2]) == 0) ? 0 : 96;
    }
    if (argc == 2 && strcmp(argv[1], "pause_ready") == 0) {
        if (write(STDOUT_FILENO, "R", 1) != 1) {
            return 98;
        }
        for (;;) {
            (void)pause();
        }
    }
    if (
        !check_core_libc()
        || !check_fs_and_errno()
        || !check_proc_signals_and_timers()
    ) {
        fprintf(stderr, "MICROS_POSIX_LIBC_FAIL errno=%d (%s)\n", errno, strerror(errno));
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}

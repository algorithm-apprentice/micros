#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <glob.h>
#include <grp.h>
#include <limits.h>
#include <locale.h>
#include <mqueue.h>
#include <pwd.h>
#include <regex.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

static int check_locale_and_sysconf(void)
{
    struct utsname *uts;
    struct lconv *lc;
    char host[32];

    if (
        setlocale(LC_ALL, NULL) == NULL
        || strcmp(setlocale(LC_ALL, "C"), "C") != 0
        || strcmp(setlocale(LC_CTYPE, "POSIX"), "C") != 0
        || strcmp(setlocale(LC_MESSAGES, ""), "C") != 0
        || setlocale(LC_ALL, "xx_XX") != NULL
        || setlocale(99, "C") != NULL
    ) {
        return 0;
    }
    lc = localeconv();
    if (lc == NULL || strcmp(lc->decimal_point, ".") != 0 || lc->frac_digits != CHAR_MAX) {
        return 0;
    }
    uts = (struct utsname *)calloc(1, sizeof(*uts));
    if (uts == NULL) {
        return 0;
    }
    if (
        uname(uts) != 0
        || strcmp(uts->sysname, "micros") != 0
        || strcmp(uts->nodename, "micros") != 0
        || strcmp(uts->release, "0.1.0") != 0
        || strcmp(uts->machine, "riscv64") != 0
    ) {
        free(uts);
        return 0;
    }
    free(uts);
    if (
        gethostname(host, sizeof(host)) != 0
        || strcmp(host, "micros") != 0
        || (errno = 0, gethostname(host, 2) != -1 || errno != ENAMETOOLONG)
        || sysconf(_SC_PAGESIZE) != 4096
        || sysconf(_SC_OPEN_MAX) != OPEN_MAX
        || OPEN_MAX < _POSIX_OPEN_MAX
        || sysconf(_SC_CHILD_MAX) < _POSIX_CHILD_MAX
        || sysconf(_SC_SEM_NSEMS_MAX) != SEM_NSEMS_MAX
        || SEM_NSEMS_MAX < _POSIX_SEM_NSEMS_MAX
        || sysconf(_SC_THREAD_KEYS_MAX) != PTHREAD_KEYS_MAX
        || PTHREAD_KEYS_MAX < _POSIX_THREAD_KEYS_MAX
        || sysconf(_SC_THREAD_THREADS_MAX) != PTHREAD_THREADS_MAX
        || PTHREAD_THREADS_MAX < _POSIX_THREAD_THREADS_MAX
        || sysconf(_SC_HOST_NAME_MAX) != HOST_NAME_MAX
        || HOST_NAME_MAX < _POSIX_HOST_NAME_MAX
        || sysconf(_SC_STREAM_MAX) != FOPEN_MAX
        || FOPEN_MAX < _POSIX_STREAM_MAX
        || sysconf(_SC_NGROUPS_MAX) != NGROUPS_MAX
        || sysconf(_SC_VERSION) != 202405L
        || sysconf(_SC_NPROCESSORS_ONLN) != 1
        || sysconf(_SC_RE_DUP_MAX) != RE_DUP_MAX
        || (errno = 0, sysconf(9999) != -1 || errno != EINVAL)
        || pathconf("/etc/motd", _PC_NAME_MAX) != NAME_MAX
        || pathconf("/etc/motd", _PC_PATH_MAX) != PATH_MAX
        || (errno = 0, pathconf("/no_such_pc", _PC_NAME_MAX) != -1 || errno != ENOENT)
        || fpathconf(STDIN_FILENO, _PC_PIPE_BUF) != PIPE_BUF
        || (errno = 0, fpathconf(55, _PC_PIPE_BUF) != -1 || errno != EBADF)
    ) {
        return 0;
    }
    return 1;
}

static int check_fnmatch_glob_and_regex(void)
{
    glob_t gl;
    regex_t re;
    regmatch_t pm[4];
    char errbuf[32];
    int fd;

    if (
        fnmatch("a*b/?.c", "axb/1.c", FNM_PATHNAME) != 0
        || fnmatch("a*c", "a/b/c", FNM_PATHNAME) != FNM_NOMATCH
        || fnmatch("*/*", "a/.x", FNM_PATHNAME | FNM_PERIOD) != FNM_NOMATCH
        || fnmatch("*/.*", "a/.x", FNM_PATHNAME | FNM_PERIOD) != 0
        || fnmatch("[[:alpha:]][[:digit:]][!0-9]", "k9z", 0) != 0
    ) {
        return 0;
    }

    if (mkdir("/etc/s20", 0755) != 0 || mkdir("/etc/s20/sub", 0755) != 0) {
        return 0;
    }
    fd = open("/etc/s20/b.txt", O_WRONLY | O_CREAT, 0644);
    if (fd < 0 || close(fd) != 0) return 0;
    fd = open("/etc/s20/a.txt", O_WRONLY | O_CREAT, 0644);
    if (fd < 0 || close(fd) != 0) return 0;

    memset(&gl, 0, sizeof(gl));
    if (
        glob("/etc/s20/*", GLOB_MARK, NULL, &gl) != 0
        || gl.gl_pathc != 3
        || strcmp(gl.gl_pathv[0], "/etc/s20/a.txt") != 0
        || strcmp(gl.gl_pathv[1], "/etc/s20/b.txt") != 0
        || strcmp(gl.gl_pathv[2], "/etc/s20/sub/") != 0
    ) {
        globfree(&gl);
        return 0;
    }
    globfree(&gl);
    if (
        glob("/etc/s20/none*", 0, NULL, &gl) != GLOB_NOMATCH
        || glob("/etc/s20/none*", GLOB_NOCHECK, NULL, &gl) != 0
        || gl.gl_pathc != 1
        || strcmp(gl.gl_pathv[0], "/etc/s20/none*") != 0
    ) {
        globfree(&gl);
        return 0;
    }
    globfree(&gl);
    if (
        unlink("/etc/s20/a.txt") != 0
        || unlink("/etc/s20/b.txt") != 0
        || rmdir("/etc/s20/sub") != 0
        || rmdir("/etc/s20") != 0
    ) {
        return 0;
    }

    /* ERE leftmost-longest + captures + BRE + REG_ICASE + REG_NEWLINE + regerror */
    if (
        regcomp(&re, "(a|ab)(b|c)", REG_EXTENDED) != 0
        || re.re_nsub != 2
        || regexec(&re, "zzabczz", 3, pm, 0) != 0
        || pm[0].rm_so != 2 || pm[0].rm_eo != 5
        || pm[1].rm_so != 2 || pm[1].rm_eo != 4
        || pm[2].rm_so != 4 || pm[2].rm_eo != 5
    ) {
        regfree(&re);
        return 0;
    }
    regfree(&re);
    if (
        regcomp(&re, "^\\([a-z]\\{2\\}\\):\\([0-9]*\\)$", REG_ICASE | REG_NEWLINE) != 0
        || regexec(&re, "hdr\nHi:42\ntail", 3, pm, 0) != 0
        || pm[1].rm_so != 4 || pm[1].rm_eo != 6
        || pm[2].rm_so != 7 || pm[2].rm_eo != 9
    ) {
        regfree(&re);
        return 0;
    }
    regfree(&re);
    if (
        regcomp(&re, "+bad", REG_EXTENDED) != REG_BADRPT
        || regcomp(&re, "a**", 0) != REG_BADRPT
        || regcomp(&re, "(((((((((((((((a)))))))))))))))", REG_EXTENDED) != 0
        || re.re_nsub != 15
        || regexec(&re, "a", 2, pm, 0) != 0
        || pm[0].rm_so != 0 || pm[0].rm_eo != 1
    ) {
        regfree(&re);
        return 0;
    }
    regfree(&re);
    if (
        regerror(REG_NOMATCH, NULL, errbuf, sizeof(errbuf)) != 9
        || strcmp(errbuf, "No match") != 0
    ) {
        return 0;
    }
    return 1;
}

static int check_pwd_and_grp(void)
{
    struct passwd *pw;
    struct passwd pwr;
    struct passwd *pw_res = NULL;
    struct group *gr;
    struct group grr;
    struct group *gr_res = NULL;
    char *buf;
    FILE *fp;
    int ok = 0;

    /* 1. Fallback when /etc/passwd and /etc/group are absent (errno must stay 0 on not-found) */
    errno = 0;
    pw = getpwuid(0);
    if (pw == NULL || strcmp(pw->pw_name, "root") != 0 || pw->pw_uid != 0 || errno != 0) {
        return 0;
    }
    errno = 0;
    gr = getgrgid(0);
    if (gr == NULL || strcmp(gr->gr_name, "root") != 0 || gr->gr_gid != 0 || errno != 0) {
        return 0;
    }
    errno = 0;
    if (getpwnam("alice") != NULL || errno != 0) {
        return 0;
    }
    errno = 0;
    if (getgrnam("wheel") != NULL || errno != 0) {
        return 0;
    }

    /* 2. Real file-backed /etc/passwd & /etc/group lookup, *_r + ERANGE, enumeration */
    fp = fopen("/etc/passwd", "w");
    if (fp == NULL) return 0;
    (void)fputs("root:x:0:0:root:/:/bin/sh\nalice:x:1000:100:Alice:/home/alice:/bin/sh\n", fp);
    if (fclose(fp) != 0) {
        (void)unlink("/etc/passwd");
        return 0;
    }
    fp = fopen("/etc/group", "w");
    if (fp == NULL) {
        (void)unlink("/etc/passwd");
        return 0;
    }
    (void)fputs("root:x:0:root\nwheel:x:10:root,alice\n", fp);
    if (fclose(fp) != 0) {
        (void)unlink("/etc/passwd");
        (void)unlink("/etc/group");
        return 0;
    }

    buf = (char *)malloc(256);
    if (buf == NULL) {
        goto cleanup;
    }
    setpwent();
    pw = getpwent();
    if (pw == NULL || strcmp(pw->pw_name, "root") != 0) {
        endpwent();
        goto cleanup;
    }
    pw = getpwent();
    if (pw == NULL || strcmp(pw->pw_name, "alice") != 0 || pw->pw_uid != 1000) {
        endpwent();
        goto cleanup;
    }
    if (getpwent() != NULL) {
        endpwent();
        goto cleanup;
    }
    endpwent();

    setgrent();
    gr = getgrent();
    if (gr == NULL || strcmp(gr->gr_name, "root") != 0) {
        endgrent();
        goto cleanup;
    }
    gr = getgrent();
    if (gr == NULL || strcmp(gr->gr_name, "wheel") != 0 || gr->gr_gid != 10) {
        endgrent();
        goto cleanup;
    }
    endgrent();

    if (
        getpwnam_r("alice", &pwr, buf, 8, &pw_res) != ERANGE
        || pw_res != NULL
        || getpwnam_r("nobody", &pwr, buf, 8, &pw_res) != 0
        || pw_res != NULL
        || getpwnam_r("alice", &pwr, buf, 256, &pw_res) != 0
        || pw_res != &pwr
        || pwr.pw_uid != 1000
        || strcmp(pwr.pw_dir, "/home/alice") != 0
        || getgrnam_r("wheel", &grr, buf, 8, &gr_res) != ERANGE
        || gr_res != NULL
        || getgrnam_r("wheel", &grr, buf, 256, &gr_res) != 0
        || gr_res != &grr
        || grr.gr_gid != 10
        || grr.gr_mem[0] == NULL || strcmp(grr.gr_mem[0], "root") != 0
        || grr.gr_mem[1] == NULL || strcmp(grr.gr_mem[1], "alice") != 0
        || grr.gr_mem[2] != NULL
    ) {
        goto cleanup;
    }
    /* 3. getlogin / getlogin_r (including namesize==0 ERANGE and >256-byte passwd line)
     *    and TSF / TZNAME_MAX sysconf */
    {
        char tiny[1];
        char lname[LOGIN_NAME_MAX];
        const char *gl = getlogin();

        if (
            getlogin_r(tiny, 0) != ERANGE
            || getlogin_r(tiny, sizeof(tiny)) != ERANGE
            || getlogin_r(lname, sizeof(lname)) != 0
            || strcmp(lname, "root") != 0
            || gl == NULL || strcmp(gl, "root") != 0
            || sysconf(_SC_THREAD_SAFE_FUNCTIONS) != _POSIX_THREAD_SAFE_FUNCTIONS
            || sysconf(_SC_TZNAME_MAX) != TZNAME_MAX
        ) {
            goto cleanup;
        }
        /* Overwrite /etc/passwd with a >256-byte entry for uid 0 and verify getlogin_r succeeds. */
        fp = fopen("/etc/passwd", "w");
        if (fp == NULL) {
            goto cleanup;
        }
        (void)fputs("root:x:0:0:", fp);
        for (int i = 0; i < 300; ++i) {
            (void)fputc('g', fp);
        }
        (void)fputs(":/:/bin/sh\n", fp);
        if (fclose(fp) != 0) {
            goto cleanup;
        }
        memset(lname, 0, sizeof(lname));
        if (getlogin_r(lname, sizeof(lname)) != 0 || strcmp(lname, "root") != 0) {
            goto cleanup;
        }
    }
    ok = 1;

cleanup:
    free(buf);
    if (unlink("/etc/passwd") != 0 || unlink("/etc/group") != 0) {
        ok = 0;
    }
    return ok;
}

static int run_shm_worker(void)
{
    struct stat st;
    int fd;
    char *p;

    fd = shm_open("/s14", O_RDWR, 0);
    if (fd < 0 || fcntl(fd, F_GETFD) != FD_CLOEXEC
        || fstat(fd, &st) != 0 || st.st_size != 8192) {
        return 71;
    }
    p = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED || close(fd) != 0) {
        return 72;
    }
    if (memcmp(p, "PARENT_SHM", 10) != 0) {
        (void)munmap(p, 8192);
        return 73;
    }
    memcpy(p + 4096, "WORKER_SHM", 10);
    if (munmap(p, 8192) != 0) {
        return 74;
    }
    return 0;
}

static int mmap_fail_step;
#define MFAIL(n) do { mmap_fail_step = (n); return 0; } while (0)

static int check_mmap_shared_msync_and_shm(void)
{
    pid_t pid;
    int status = 0;

    /* 1. MAP_SHARED | MAP_ANONYMOUS across fork(): pre-faulted page 0 + post-fork-faulted page 1,
     * per-process mprotect isolation, partial munmap, and MAP_FIXED replacement. */
    {
        char *anon = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        int astep = 0;

        if (anon == MAP_FAILED) MFAIL(1);
        memcpy(anon, "PRE0", 4);
        pid = fork();
        if (pid < 0) { astep = 2; goto anon_cleanup; }
        if (pid == 0) {
            if (memcmp(anon, "PRE0", 4) != 0) _exit(61);
            memcpy(anon + 4, "CHD0", 4);
            memcpy(anon + 4096, "POST1", 5);
            if (mprotect(anon, 4096, PROT_READ) != 0) _exit(62);
            _exit(memcmp(anon, "PRE0CHD0", 8) == 0 ? 0 : 63);
        }
        if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            astep = 300 + (WIFEXITED(status) ? WEXITSTATUS(status) : 99);
            goto anon_cleanup;
        }
        if (memcmp(anon, "PRE0CHD0", 8) != 0 || memcmp(anon + 4096, "POST1", 5) != 0) {
            astep = 4; goto anon_cleanup;
        }
        anon[0] = 'X';
        if (anon[0] != 'X' || munmap(anon, 4096) != 0 || memcmp(anon + 4096, "POST1", 5) != 0) {
            astep = 5; goto anon_cleanup;
        }
        char *rep = mmap(
            anon + 4096, 4096, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0
        );
        if (rep != anon + 4096 || rep[0] != 0 || munmap(rep, 4096) != 0) {
            MFAIL(6);
        }
        anon = MAP_FAILED;
    anon_cleanup:
        if (anon != MAP_FAILED) (void)munmap(anon, 8192);
        if (astep != 0) MFAIL(astep);
    }

    /* 2. shm_open / shm_unlink: validation, FD_CLOEXEC, ftruncate, cross-process fork+exec sharing,
     * and unlink-while-mapped lifetime + distinct recreate. */
    {
        int sfd;
        int sfd2 = -1;
        char *sp = MAP_FAILED;
        char *sp2 = MAP_FAILED;

        errno = 0;
        if (shm_open("noslash", O_RDWR | O_CREAT, 0600) != -1 || errno != EINVAL) MFAIL(7);
        errno = 0;
        if (shm_open("/a/b", O_RDWR | O_CREAT, 0600) != -1 || errno != EINVAL) MFAIL(8);
        errno = 0;
        if (shm_open("/s14", O_WRONLY | O_CREAT, 0600) != -1 || errno != EINVAL) MFAIL(9);

        sfd = shm_open("/s14", O_CREAT | O_EXCL | O_RDWR, 0600);
        if (sfd < 0 || fcntl(sfd, F_GETFD) != FD_CLOEXEC || ftruncate(sfd, 8192) != 0) {
            if (sfd >= 0) (void)close(sfd);
            (void)shm_unlink("/s14");
            MFAIL(10);
        }
        int shm_step = 0;
        int shm_linked = 1;

        if ((errno = 0, shm_open("/s14", O_CREAT | O_EXCL | O_RDWR, 0600) != -1 || errno != EEXIST)) {
            shm_step = 11; goto shm_cleanup;
        }
        sp = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
        if (sp == MAP_FAILED || close(sfd) != 0) { shm_step = 12; goto shm_cleanup; }
        sfd = -1;
        memcpy(sp, "PARENT_SHM", 10);

        pid = fork();
        if (pid < 0) { shm_step = 13; goto shm_cleanup; }
        if (pid == 0) {
            char *const args[] = {"sysdbtest", "shm_worker", NULL};
            (void)execv("/sbin/sysdbtest", args);
            _exit(79);
        }
        if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0
            || memcmp(sp + 4096, "WORKER_SHM", 10) != 0) {
            shm_step = 400 + (WIFEXITED(status) ? WEXITSTATUS(status) : 99);
            goto shm_cleanup;
        }
        if (shm_unlink("/s14") != 0) { shm_step = 14; goto shm_cleanup; }
        shm_linked = 0;
        if ((errno = 0, shm_open("/s14", O_RDWR, 0) != -1 || errno != ENOENT)) {
            shm_step = 15; goto shm_cleanup;
        }
        sfd2 = shm_open("/s14", O_CREAT | O_EXCL | O_RDWR, 0600);
        if (sfd2 < 0 || ftruncate(sfd2, 4096) != 0) {
            shm_linked = sfd2 >= 0 ? 1 : 0;
            shm_step = 16; goto shm_cleanup;
        }
        shm_linked = 1;
        sp2 = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, sfd2, 0);
        if (sp2 == MAP_FAILED || close(sfd2) != 0) { shm_step = 17; goto shm_cleanup; }
        sfd2 = -1;
        if (sp2[0] != 0 || memcmp(sp, "PARENT_SHM", 10) != 0
            || munmap(sp2, 4096) != 0 || munmap(sp, 8192) != 0 || shm_unlink("/s14") != 0) {
            shm_step = 18;
        } else {
            sp2 = MAP_FAILED;
            sp = MAP_FAILED;
            shm_linked = 0;
        }
    shm_cleanup:
        if (sp2 != MAP_FAILED) (void)munmap(sp2, 4096);
        if (sp != MAP_FAILED) (void)munmap(sp, 8192);
        if (sfd2 >= 0) (void)close(sfd2);
        if (sfd >= 0) (void)close(sfd);
        if (shm_linked) (void)shm_unlink("/s14");
        if (shm_step != 0) MFAIL(shm_step);
    }

    /* 3. File-backed MAP_PRIVATE & MAP_SHARED, pread/pwrite seek preservation,
     * O_RDONLY EACCES on MAP_SHARED+PROT_WRITE and mprotect(PROT_WRITE),
     * close(fd) before write + msync(MS_SYNC) + MS_INVALIDATE + error checks! */
    {
        int fd = -1;
        int rofd = -1;
        char buf[16] = {0};
        char *mp = MAP_FAILED;
        char *ms = MAP_FAILED;
        char *ms2 = MAP_FAILED;
        char *ro_m = MAP_FAILED;
        char *pn = MAP_FAILED;
        int fstep = 0;

        fd = open("/mmap14.dat", O_CREAT | O_EXCL | O_RDWR, 0644);
        if (fd < 0 || write(fd, "0123456789AB", 12) != 12) { fstep = 19; goto file_cleanup; }
        if (pread(fd, buf, 4, 2) != 4 || memcmp(buf, "2345", 4) != 0
            || pwrite(fd, "XY", 2, 4) != 2 || lseek(fd, 0, SEEK_CUR) != 12) {
            fstep = 20; goto file_cleanup;
        }
        rofd = open("/mmap14.dat", O_RDONLY);
        if (rofd < 0 || lseek(rofd, 3, SEEK_SET) != 3) { fstep = 21; goto file_cleanup; }
        mp = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, rofd, 0);
        if (mp == MAP_FAILED || lseek(rofd, 0, SEEK_CUR) != 3
            || memcmp(mp, "0123XY6789AB", 12) != 0 || mp[12] != 0) {
            fstep = 22; goto file_cleanup;
        }
        memcpy(mp, "PRIV", 4);
        if (munmap(mp, 4096) != 0) { fstep = 23; goto file_cleanup; }
        mp = MAP_FAILED;
        pn = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE, rofd, 0);
        if (pn == MAP_FAILED || mprotect(pn, 4096, PROT_READ) != 0
            || memcmp(pn, "0123XY6789AB", 12) != 0 || munmap(pn, 4096) != 0) {
            fstep = 30; goto file_cleanup;
        }
        pn = MAP_FAILED;
        if ((errno = 0, mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, rofd, 0) != MAP_FAILED
                || errno != EACCES)) {
            fstep = 24; goto file_cleanup;
        }
        ro_m = mmap(NULL, 4096, PROT_READ, MAP_SHARED, rofd, 0);
        if (ro_m == MAP_FAILED
            || (errno = 0, mprotect(ro_m, 4096, PROT_READ | PROT_WRITE) != -1 || errno != EACCES)
            || memcmp(ro_m, "0123XY6789AB", 12) != 0
            || pwrite(fd, "ROUP", 4, 0) != 4
            || msync(ro_m, 4096, MS_SYNC | MS_INVALIDATE) != 0
            || memcmp(ro_m, "ROUPXY6789AB", 12) != 0
            || munmap(ro_m, 4096) != 0 || close(rofd) != 0) {
            fstep = 25; goto file_cleanup;
        }
        ro_m = MAP_FAILED;
        rofd = -1;
        ms = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        ms2 = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (ms == MAP_FAILED || ms2 == MAP_FAILED || ms == ms2 || close(fd) != 0) {
            fstep = 26; goto file_cleanup;
        }
        fd = -1;
        if ((errno = 0, msync(ms, 4096, MS_ASYNC | MS_SYNC) != -1 || errno != EINVAL)
            || (errno = 0, msync(ms + 1, 4096, MS_SYNC) != -1 || errno != EINVAL)) {
            fstep = 27; goto file_cleanup;
        }
        memcpy(ms, "SYNCED_DATA!", 12);
        if (memcmp(ms2, "SYNCED_DATA!", 12) != 0 || munmap(ms2, 4096) != 0) {
            fstep = 31; goto file_cleanup;
        }
        ms2 = MAP_FAILED;
        ms[100] = 'Z';
        if (msync(ms, 4096, MS_SYNC) != 0) { fstep = 28; goto file_cleanup; }
        fd = open("/mmap14.dat", O_RDWR);
        if (fd < 0 || pread(fd, buf, 16, 0) != 12 || memcmp(buf, "SYNCED_DATA!", 12) != 0
            || pwrite(fd, "INVAL", 5, 0) != 5 || close(fd) != 0
            || msync(ms, 4096, MS_INVALIDATE) != 0
            || memcmp(ms, "INVALD_DATA!", 12) != 0
            || munmap(ms, 4096) != 0
            || (errno = 0, msync(ms, 4096, MS_SYNC) != -1 || errno != ENOMEM)) {
            fstep = 29; goto file_cleanup;
        }
        fd = -1;
        ms = MAP_FAILED;
        if (unlink("/mmap14.dat") != 0) { fstep = 29; }

    file_cleanup:
        if (ms2 != MAP_FAILED) (void)munmap(ms2, 4096);
        if (ms != MAP_FAILED) (void)munmap(ms, 4096);
        if (ro_m != MAP_FAILED) (void)munmap(ro_m, 4096);
        if (pn != MAP_FAILED) (void)munmap(pn, 4096);
        if (mp != MAP_FAILED) (void)munmap(mp, 4096);
        if (rofd >= 0) (void)close(rofd);
        if (fd >= 0) (void)close(fd);
        if (fstep != 0) {
            (void)unlink("/mmap14.dat");
            MFAIL(fstep);
        }
    }
    return 1;
}

static volatile sig_atomic_t mq_got_sig;

static void on_mq_sig(int signo)
{
    mq_got_sig = signo;
}

static int run_ipc_worker(void)
{
    sem_t *s = sem_open("/sem15", 0);
    mqd_t q;

    if (s == SEM_FAILED) {
        return 81;
    }
    q = mq_open("/mq15", O_WRONLY);
    if (q == (mqd_t)-1) {
        (void)sem_close(s);
        return 82;
    }
    if (mq_send(q, "low1", 4, 1) != 0
        || mq_send(q, "high1", 5, 10) != 0
        || mq_send(q, "mid1", 4, 5) != 0
        || mq_send(q, "high2", 5, 10) != 0) {
        (void)mq_close(q);
        (void)sem_close(s);
        return 83;
    }
    if (mq_close(q) != 0 || sem_post(s) != 0 || sem_close(s) != 0) {
        return 84;
    }
    return 0;
}

static int check_sem_and_mqueue(void)
{
    pid_t pid;
    int status = 0;

    /* 1. Unnamed pshared semaphore in MAP_SHARED memory across fork() + timedwait/clockwait! */
    {
        struct {
            sem_t sem;
            char msg[16];
        } *shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        struct timespec ts;
        int val = -1;
        int sstep = 0;

        if (shared == MAP_FAILED) MFAIL(50);
        if (sem_init(&shared->sem, 1, 0) != 0 || sem_getvalue(&shared->sem, &val) != 0 || val != 0) {
            sstep = 51; goto sem_shared_out;
        }
        if ((errno = 0, sem_trywait(&shared->sem) != -1 || errno != EAGAIN)) {
            sstep = 52; goto sem_shared_out;
        }
        if ((errno = 0, sem_timedwait(&shared->sem, NULL) != -1 || errno != EINVAL)) {
            sstep = 53; goto sem_shared_out;
        }
        if (clock_gettime(CLOCK_REALTIME, &ts) != 0
            || (errno = 0, sem_timedwait(&shared->sem, &ts) != -1 || errno != ETIMEDOUT)
            || clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
            sstep = 54; goto sem_shared_out;
        }
        ts.tv_nsec += 5000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_nsec -= 1000000000L;
            ++ts.tv_sec;
        }
        if ((errno = 0, sem_clockwait(&shared->sem, CLOCK_MONOTONIC, &ts) != -1 || errno != ETIMEDOUT)) {
            sstep = 55; goto sem_shared_out;
        }
        pid = fork();
        if (pid < 0) { sstep = 56; goto sem_shared_out; }
        if (pid == 0) {
            struct timespec nap = {.tv_sec = 0, .tv_nsec = 5000000L};
            (void)nanosleep(&nap, NULL);
            memcpy(shared->msg, "SEM_OK", 7);
            _exit(sem_post(&shared->sem) == 0 ? 0 : 85);
        }
        if (sem_wait(&shared->sem) != 0 || strcmp(shared->msg, "SEM_OK") != 0
            || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0
            || sem_destroy(&shared->sem) != 0) {
            sstep = 57;
        }
    sem_shared_out:
        if (munmap(shared, 4096) != 0 && sstep == 0) {
            sstep = 57;
        }
        if (sstep != 0) MFAIL(sstep);
    }

    /* 2. Named semaphore (idempotency, O_CREAT|O_EXCL, unlink-while-open) + POSIX message queue
     * (priority-descending FIFO, O_NONBLOCK, mq_getattr/setattr, EMSGSIZE, ETIMEDOUT,
     * mq_notify(SIGEV_SIGNAL) across unrelated fork+exec worker)! */
    {
        sem_t *s1 = SEM_FAILED;
        sem_t *s2 = SEM_FAILED;
        mqd_t q = (mqd_t)-1;
        int sem_linked = 0;
        int mq_linked = 0;
        int step = 0;
        struct mq_attr attr = {.mq_flags = 0, .mq_maxmsg = 4, .mq_msgsize = 32, .mq_curmsgs = 0};
        struct mq_attr got = {0};
        struct mq_attr nb = {.mq_flags = O_NONBLOCK};
        struct mq_attr old = {0};
        struct sigaction sa;
        struct sigevent sev;
        struct timespec rt;
        char buf[32];
        unsigned int prio = 0;

        s1 = sem_open("/sem15", O_CREAT | O_EXCL, 0600, 0);
        if (s1 == SEM_FAILED) { step = 60; goto ipc_cleanup; }
        sem_linked = 1;
        if ((errno = 0, sem_open("/sem15", O_CREAT | O_EXCL, 0600, 0) != SEM_FAILED || errno != EEXIST)) {
            step = 61; goto ipc_cleanup;
        }
        s2 = sem_open("/sem15", 0);
        if (s2 != s1) { step = 62; goto ipc_cleanup; }
        q = mq_open("/mq15", O_CREAT | O_EXCL | O_RDWR, 0600, &attr);
        if (q == (mqd_t)-1) { step = 63; goto ipc_cleanup; }
        mq_linked = 1;
        {
            struct mq_attr big = {.mq_maxmsg = 64, .mq_msgsize = 256};
            mqd_t q2 = mq_open("/mq15", O_CREAT | O_RDWR, 0600, &big);
            if (q2 == (mqd_t)-1 || mq_close(q2) != 0
                || (errno = 0, mq_open("/mq15", O_CREAT | O_EXCL | O_RDWR, 0600, &big) != (mqd_t)-1
                    || errno != EEXIST)) {
                step = 63; goto ipc_cleanup;
            }
        }
        if (mq_getattr(q, &got) != 0 || got.mq_maxmsg != 4 || got.mq_msgsize != 32
            || got.mq_curmsgs != 0 || got.mq_flags != 0
            || mq_setattr(q, &nb, &old) != 0 || old.mq_flags != 0
            || (errno = 0, mq_receive(q, buf, 32, &prio) != -1 || errno != EAGAIN)
            || mq_setattr(q, &old, NULL) != 0) {
            step = 64; goto ipc_cleanup;
        }
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_mq_sig;
        sigemptyset(&sa.sa_mask);
        mq_got_sig = 0;
        memset(&sev, 0, sizeof(sev));
        sev.sigev_notify = SIGEV_SIGNAL;
        sev.sigev_signo = SIGUSR2;
        if (sigaction(SIGUSR2, &sa, NULL) != 0
            || mq_notify(q, &sev) != 0
            || (errno = 0, mq_notify(q, &sev) != -1 || errno != EBUSY)) {
            step = 65; goto ipc_cleanup;
        }
        pid = fork();
        if (pid < 0) { step = 66; goto ipc_cleanup; }
        if (pid == 0) {
            char *const args[] = {"sysdbtest", "ipc_worker", NULL};
            (void)execv("/sbin/sysdbtest", args);
            _exit(89);
        }
        int wrc;
        pid_t wpid;

        while ((wrc = sem_wait(s1)) == -1 && errno == EINTR) {
        }
        while ((wpid = waitpid(pid, &status, 0)) == -1 && errno == EINTR) {
        }
        if (wrc != 0 || wpid != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0
            || mq_got_sig != SIGUSR2
            || mq_notify(q, &sev) != 0
            || mq_notify(q, NULL) != 0) {
            step = 67; goto ipc_cleanup;
        }
        if (mq_receive(q, buf, 32, &prio) != 5 || prio != 10 || memcmp(buf, "high1", 5) != 0
            || mq_receive(q, buf, 32, &prio) != 5 || prio != 10 || memcmp(buf, "high2", 5) != 0
            || mq_receive(q, buf, 32, &prio) != 4 || prio != 5 || memcmp(buf, "mid1", 4) != 0
            || mq_receive(q, buf, 32, &prio) != 4 || prio != 1 || memcmp(buf, "low1", 4) != 0) {
            step = 68; goto ipc_cleanup;
        }
        if (clock_gettime(CLOCK_REALTIME, &rt) != 0
            || (errno = 0, mq_receive(q, buf, 16, &prio) != -1 || errno != EMSGSIZE)
            || (errno = 0, mq_timedreceive(q, buf, 32, &prio, &rt) != -1 || errno != ETIMEDOUT)
            || mq_unlink("/mq15") != 0) {
            step = 69; goto ipc_cleanup;
        }
        mq_linked = 0;
        if ((errno = 0, mq_open("/mq15", O_RDONLY) != (mqd_t)-1 || errno != ENOENT)
            || mq_close(q) != 0) {
            step = 70; goto ipc_cleanup;
        }
        q = (mqd_t)-1;
        if (sem_unlink("/sem15") != 0) { step = 71; goto ipc_cleanup; }
        sem_linked = 0;
        if ((errno = 0, sem_open("/sem15", 0) != SEM_FAILED || errno != ENOENT)
            || sem_post(s1) != 0 || sem_trywait(s2) != 0
            || sem_close(s2) != 0) {
            step = 72; goto ipc_cleanup;
        }
        s2 = SEM_FAILED;
        if (sem_close(s1) != 0) { step = 73; goto ipc_cleanup; }
        s1 = SEM_FAILED;

    ipc_cleanup:
        if (q != (mqd_t)-1) (void)mq_close(q);
        if (mq_linked) (void)mq_unlink("/mq15");
        if (s2 != SEM_FAILED) (void)sem_close(s2);
        if (s1 != SEM_FAILED) (void)sem_close(s1);
        if (sem_linked) (void)sem_unlink("/sem15");
        if (step != 0) MFAIL(step);
    }
    return 1;
}

int main(int argc, char *argv[])
{
    if (argc == 2 && strcmp(argv[1], "shm_worker") == 0) {
        return run_shm_worker();
    }
    if (argc == 2 && strcmp(argv[1], "ipc_worker") == 0) {
        return run_ipc_worker();
    }
    if (
        !check_locale_and_sysconf()
        || !check_fnmatch_glob_and_regex()
        || !check_pwd_and_grp()
        || !check_mmap_shared_msync_and_shm()
        || !check_sem_and_mqueue()
    ) {
        (void)fputs("MICROS_POSIX_SYSDB_FAIL\n", stderr);
        return mmap_fail_step != 0 ? mmap_fail_step : 1;
    }
    (void)puts("MICROS_POSIX_LIBC_SYSDB_PASS");
    return 0;
}

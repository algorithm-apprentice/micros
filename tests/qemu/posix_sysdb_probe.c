#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <glob.h>
#include <grp.h>
#include <limits.h>
#include <locale.h>
#include <pwd.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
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
    ok = 1;

cleanup:
    free(buf);
    if (unlink("/etc/passwd") != 0 || unlink("/etc/group") != 0) {
        ok = 0;
    }
    return ok;
}

int main(void)
{
    if (
        !check_locale_and_sysconf()
        || !check_fnmatch_glob_and_regex()
        || !check_pwd_and_grp()
    ) {
        fprintf(stderr, "MICROS_POSIX_SYSDB_FAIL\n");
        return 1;
    }
    printf("MICROS_POSIX_LIBC_SYSDB_PASS\n");
    return 0;
}

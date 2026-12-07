#include <assert.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t sig_got_signo;
static volatile sig_atomic_t sig_got_info;

static void on_sigusr1(int signo, siginfo_t *info, void *ucontext)
{
    (void)ucontext;
    errno = EIO; /* Verify trampoline preserves caller's errno! */
    sig_got_signo = signo;
    if (info != NULL && info->si_signo == signo) {
        sig_got_info = 1;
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

static int check_core_libc(void)
{
    char *p;
    char *q;
    void *mapped;
    int nums[] = {9, -2, 7, 1, 5, 3};
    int key = 7;
    char sbuf[64];
    char *endp = NULL;
    FILE *fp;
    char line[64];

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
    if (snprintf(sbuf, sizeof(sbuf), "%s=%d", "ans", 42) != 6 || strcmp(sbuf, "ans=42") != 0) {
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

    /* 3. stdio: fopen/fwrite/fseek/ftell/ungetc/fgets/fclose + remove */
    fp = fopen("/plibc.txt", "w+");
    if (fp == NULL) {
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
    if (remove("/plibc.txt") != 0) {
        return 0;
    }
    printf("MICROS_POSIX_LIBC_CORE_PASS\n");
    return 1;
}

static int check_fs_and_errno(void)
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

    /* 1. isatty, errno checks (ENOENT, EBADF, ENOTTY) */
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        return 0;
    }
    errno = 0;
    if (open("/no_such_posix_file", O_RDONLY) != -1 || errno != ENOENT) {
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

    /* 3. mkdir/chdir/getcwd/open/fstat/chmod/access/opendir/readdir/closedir/unlink/rmdir */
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
    if (closedir(dir) != 0 || !saw_item) {
        return 0;
    }
    if (
        chdir("/etc") != 0
        || getcwd(cwd, sizeof(cwd)) == NULL
        || strcmp(cwd, "/etc") != 0
        || unlink("/pdir/item") != 0
        || rmdir("/pdir") != 0
    ) {
        return 0;
    }
    printf("MICROS_POSIX_LIBC_FS_PASS\n");
    return 1;
}

static int check_proc_signals_and_timers(void)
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

    /* 1. sigaction(SA_SIGINFO) + raise + errno preservation across handler */
    memset(&act, 0, sizeof(act));
    act.sa_sigaction = on_sigusr1;
    act.sa_flags = SA_SIGINFO;
    sigemptyset(&act.sa_mask);
    sig_got_signo = 0;
    sig_got_info = 0;
    errno = ENOENT;
    if (
        sigaction(SIGUSR1, &act, NULL) != 0
        || raise(SIGUSR1) != 0
        || sig_got_signo != SIGUSR1
        || sig_got_info != 1
        || errno != ENOENT
    ) {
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

    /* 3. fork + execvp (PATH lookup) + waitpid(WIFEXITED) + getpid/getppid/getuid */
    if (getpid() <= 1 || getppid() <= 1 || getuid() != 0 || geteuid() != 0) {
        return 0;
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

    /* 4. fork + kill(SIGTERM) + waitpid(WIFSIGNALED) */
    pid = fork();
    if (pid < 0) {
        return 0;
    }
    if (pid == 0) {
        for (;;) {
            (void)pause();
        }
    }
    if (
        kill(pid, SIGTERM) != 0
        || waitpid(pid, &status, 0) != pid
        || !WIFSIGNALED(status)
        || WTERMSIG(status) != SIGTERM
    ) {
        return 0;
    }

    /* 5. fork + atexit LIFO + buffered stdio flush on exit() */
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

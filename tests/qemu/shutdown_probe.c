#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void on_sigterm(int sig)
{
    static const char msg[] = "MICROS_SHUTDOWN_GRACEFUL_SIGTERM_PASS\n";

    (void)sig;
    (void)write(1, msg, sizeof(msg) - 1U);
    _exit(0);
}

static void fail_step(int code)
{
    printf("MICROS_SHUTDOWN_PROBE_FAIL step=%d errno=%d\n", code, errno);
    _exit(code);
}

static void run_poweroff_test(void)
{
    int p_grace[2];
    int p_stub[2];
    pid_t pid;
    int st = 0;
    char ch = 0;

    /* 1. Non-root EPERM check on both POWEROFF and REBOOT */
    pid = fork();
    if (pid < 0) {
        fail_step(10);
    }
    if (pid == 0) {
        if (setuid(1000) != 0) {
            _exit(201);
        }
        errno = 0;
        if (reboot(RB_POWER_OFF) != -1 || errno != EPERM) {
            _exit(202);
        }
        errno = 0;
        if (reboot(RB_AUTOBOOT) != -1 || errno != EPERM) {
            _exit(203);
        }
        _exit(0);
    }
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        fail_step(11);
    }

    /* 2. Invalid howto argument rejected with EINVAL */
    errno = 0;
    if (reboot(0x1234) != -1 || errno != EINVAL) {
        fail_step(12);
    }

    /* 3. Public POSIX sync() */
    sync();

    /* 4. Spawn Child A (catches SIGTERM gracefully) & Child B (ignores SIGTERM -> SIGKILL at grace timeout) */
    if (pipe(p_grace) != 0 || pipe(p_stub) != 0) {
        fail_step(13);
    }
    pid = fork();
    if (pid < 0) {
        fail_step(14);
    }
    if (pid == 0) {
        struct sigaction sa;
        char ready = 'G';

        close(p_grace[0]);
        close(p_stub[0]);
        close(p_stub[1]);
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_sigterm;
        if (sigaction(SIGTERM, &sa, NULL) != 0) {
            _exit(210);
        }
        if (write(p_grace[1], &ready, 1) != 1) {
            _exit(211);
        }
        close(p_grace[1]);
        for (;;) {
            struct timespec ts = {1, 0};
            (void)nanosleep(&ts, NULL);
        }
    }
    close(p_grace[1]);

    pid = fork();
    if (pid < 0) {
        fail_step(15);
    }
    if (pid == 0) {
        struct sigaction sa;
        char ready = 'S';

        close(p_grace[0]);
        close(p_stub[0]);
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = SIG_IGN;
        if (sigaction(SIGTERM, &sa, NULL) != 0) {
            _exit(220);
        }
        if (write(p_stub[1], &ready, 1) != 1) {
            _exit(221);
        }
        close(p_stub[1]);
        for (;;) {
            struct timespec ts = {1, 0};
            (void)nanosleep(&ts, NULL);
        }
    }
    close(p_stub[1]);

    if (read(p_grace[0], &ch, 1) != 1 || ch != 'G') {
        fail_step(16);
    }
    close(p_grace[0]);
    if (read(p_stub[0], &ch, 1) != 1 || ch != 'S') {
        fail_step(17);
    }
    close(p_stub[0]);

    printf("MICROS_SHUTDOWN_AUTH_PASS\n");
    /* Orderly POWEROFF: SIGTERM -> graceful child exits -> 200ms timer SIGKILLs stubborn child -> VFS quiesce -> OpenSBI SHUTDOWN! */
    (void)reboot(RB_POWER_OFF);
    fail_step(18);
}

static void run_reboot_test(void)
{
    int pfd[2];
    pid_t pid;
    char ch = 0;

    if (pipe(pfd) != 0) {
        fail_step(30);
    }
    pid = fork();
    if (pid < 0) {
        fail_step(31);
    }
    if (pid == 0) {
        struct sigaction sa;
        char ready = 'R';

        close(pfd[0]);
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = SIG_IGN;
        (void)sigaction(SIGTERM, &sa, NULL);
        (void)write(pfd[1], &ready, 1);
        close(pfd[1]);
        for (;;) {
            struct timespec ts = {1, 0};
            (void)nanosleep(&ts, NULL);
        }
    }
    close(pfd[1]);
    if (read(pfd[0], &ch, 1) != 1 || ch != 'R') {
        fail_step(32);
    }
    close(pfd[0]);
    sync();
    printf("MICROS_SHUTDOWN_REBOOT_BEGIN\n");
    (void)reboot(RB_AUTOBOOT | RB_NOSYNC);
    fail_step(33);
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "reboot") == 0) {
        run_reboot_test();
    } else if (argc >= 2 && strcmp(argv[1], "poweroff-now") == 0) {
        printf("MICROS_SHUTDOWN_SECOND_BOOT_PASS\n");
        (void)reboot(RB_POWER_OFF | RB_NOSYNC);
        fail_step(40);
    } else {
        run_poweroff_test();
    }
    return 1;
}

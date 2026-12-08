#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t alarm_received;
static volatile sig_atomic_t winch_received;

static void record_alarm(int signo)
{
    alarm_received = signo;
}

static void record_winch(int signo)
{
    (void)signo;
    ++winch_received;
}

static int wait_for_winch(const sigset_t *original, int expected)
{
    alarm_received = 0;
    (void)alarm(2);
    while (winch_received < expected && alarm_received == 0) {
        if (sigsuspend(original) != -1 || errno != EINTR) {
            (void)alarm(0);
            return -1;
        }
    }
    (void)alarm(0);
    return winch_received == expected && alarm_received == 0 ? 0 : -1;
}

static long long elapsed_ns(const struct timespec *start, const struct timespec *stop)
{
    return (stop->tv_sec - start->tv_sec) * 1000000000LL + stop->tv_nsec - start->tv_nsec;
}

static int check_controls(int fd)
{
    struct winsize original;
    struct winsize current = {.ws_row = 45, .ws_col = 110, .ws_xpixel = 640, .ws_ypixel = 480};
    struct stat by_path, by_fd;
    char name[32];
    int pipes[2];

    if (!isatty(fd) || ttyname_r(fd, name, sizeof(name)) != 0 || strcmp(name, "/dev/console") != 0
        || stat(name, &by_path) != 0 || fstat(fd, &by_fd) != 0
        || !S_ISCHR(by_path.st_mode) || by_path.st_ino != by_fd.st_ino
        || access(name, R_OK | W_OK) != 0 || access(name, X_OK) != -1 || errno != EACCES
        || unlink(name) != -1 || errno != EACCES
        || tcgetsid(fd) != getsid(0) || ttyname_r(fd, name, 2) != ERANGE) {
        return 1;
    }
    sigset_t winch_mask, old_mask;
    struct sigaction sa = {.sa_handler = record_winch};

    winch_received = 0;
    if (sigemptyset(&sa.sa_mask) != 0 || sigaction(SIGWINCH, &sa, NULL) != 0
        || signal(SIGALRM, record_alarm) == SIG_ERR
        || sigemptyset(&winch_mask) != 0 || sigaddset(&winch_mask, SIGWINCH) != 0
        || sigprocmask(SIG_BLOCK, &winch_mask, &old_mask) != 0) {
        return 2;
    }
    if (tcgetwinsize(fd, &original) != 0 || original.ws_row != 24 || original.ws_col != 80
        || tcsetwinsize(fd, &current) != 0 || wait_for_winch(&old_mask, 1) != 0
        || tcgetwinsize(fd, &current) != 0
        || current.ws_row != 45 || current.ws_col != 110 || current.ws_xpixel != 640 || current.ws_ypixel != 480
        || sigprocmask(SIG_SETMASK, &old_mask, NULL) != 0
        || tcsetwinsize(fd, &current) != 0 || kill(getpid(), 0) != 0 || winch_received != 1
        || sigprocmask(SIG_BLOCK, &winch_mask, &old_mask) != 0
        || tcsetwinsize(fd, &original) != 0 || wait_for_winch(&old_mask, 2) != 0
        || sigprocmask(SIG_SETMASK, &old_mask, NULL) != 0 || signal(SIGWINCH, SIG_DFL) == SIG_ERR
        || tcflow(fd, TCOOFF) != 0 || tcflow(fd, TCOON) != 0
        || tcflow(fd, 99) != -1 || errno != EINVAL || tcsendbreak(fd, 0) != 0) {
        return 2;
    }
    if (pipe(pipes) != 0) {
        return 3;
    }
    struct termios attributes;
    int status = (tcgetattr(pipes[0], &attributes) == -1 && errno == ENOTTY
                  && grantpt(pipes[0]) == -1 && errno == EINVAL
                  && unlockpt(pipes[0]) == -1 && errno == EINVAL
                  && ptsname_r(pipes[0], name, sizeof(name)) == EINVAL) ? 0 : 4;

    if (close(pipes[0]) != 0 || close(pipes[1]) != 0) {
        return 5;
    }
    if (tcgetattr(15, &attributes) != -1 || errno != EBADF) {
        return 6;
    }
    return status;
}

static int check_raw(int fd, const struct termios *original)
{
    static const char raw_input[] = "MICROS_TERMIOS_RAW_INPUT\n";
    static const char timed_input[] = "MICROS_TERMIOS_INTERBYTE_INPUT\n";
    char bytes[8];
    struct termios raw = *original;
    struct timespec start;
    struct timespec stop;

    cfmakeraw(&raw);
    raw.c_cc[VMIN] = 0;
    if (tcsetattr(fd, TCSANOW, &raw) != 0 || read(fd, bytes, sizeof(bytes)) != 0) {
        return 10;
    }
    raw.c_cc[VMIN] = 3;
    if (tcsetattr(fd, TCSADRAIN, &raw) != 0 || fcntl(fd, F_SETFL, O_NONBLOCK) != 0
        || read(fd, bytes, sizeof(bytes)) != -1 || errno != EAGAIN || fcntl(fd, F_SETFL, 0) != 0) {
        return 11;
    }
    /* A raw CR and Ctrl-C must reach the caller unchanged. */
    if (write(STDOUT_FILENO, raw_input, sizeof(raw_input) - 1) != sizeof(raw_input) - 1
        || read(fd, bytes, sizeof(bytes)) != 3 || memcmp(bytes, "A\r\003", 3) != 0) {
        return 12;
    }
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 1;
    if (tcsetattr(fd, TCSANOW, &raw) != 0 || clock_gettime(CLOCK_MONOTONIC, &start) != 0
        || read(fd, bytes, sizeof(bytes)) != 0 || clock_gettime(CLOCK_MONOTONIC, &stop) != 0
        || elapsed_ns(&start, &stop) < 100000000LL) {
        return 13;
    }
    raw.c_cc[VMIN] = 3;
    if (tcsetattr(fd, TCSANOW, &raw) != 0
        || write(STDOUT_FILENO, timed_input, sizeof(timed_input) - 1) != sizeof(timed_input) - 1
        || read(fd, bytes, sizeof(bytes)) != 1 || bytes[0] != 'Z') {
        return 14;
    }
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 20;
    if (tcsetattr(fd, TCSANOW, &raw) != 0 || signal(SIGALRM, record_alarm) == SIG_ERR) {
        return 15;
    }
    (void)alarm(1);
    ssize_t n = read(fd, bytes, sizeof(bytes));
    int error = errno;

    (void)alarm(0);
    if (n != -1 || error != EINTR || alarm_received != SIGALRM) {
        fprintf(stderr, "timed read: count=%ld errno=%d signal=%d\n", (long)n, error, alarm_received);
        return 16;
    }
    return 0;
}

static int pty_controls(int master, int slave, const char *name, struct termios *settings)
{
    struct stat by_path, by_fd, pipe_info;
    struct winsize window = {.ws_row = 52, .ws_col = 100, .ws_xpixel = 800, .ws_ypixel = 480};
    struct winsize readback = {0};
    char tty_path[32];
    int ends[2];

    if (!isatty(master) || !isatty(slave) || ttyname_r(slave, tty_path, sizeof(tty_path)) != 0
        || strcmp(tty_path, name) != 0 || stat(name, &by_path) != 0 || fstat(slave, &by_fd) != 0
        || !S_ISCHR(by_path.st_mode) || (by_path.st_mode & 0777) != 0620
        || by_path.st_ino != by_fd.st_ino || by_path.st_uid != getuid()
        || access(name, R_OK | W_OK) != 0 || ptsname_r(slave, tty_path, sizeof(tty_path)) != EINVAL) {
        return 21;
    }
    if (pipe(ends) != 0 || fstat(ends[0], &pipe_info) != 0
        || (pipe_info.st_dev == by_fd.st_dev && pipe_info.st_ino == by_fd.st_ino)
        || close(ends[0]) != 0 || close(ends[1]) != 0) {
        return 29;
    }
    int read_only = open(name, O_RDONLY | O_NOCTTY);
    int write_only = open(name, O_WRONLY | O_NOCTTY);
    char byte;

    if (read_only < 0 || write_only < 0 || write(read_only, "x", 1) != -1 || errno != EBADF
        || read(write_only, &byte, 1) != -1 || errno != EBADF || close(read_only) != 0 || close(write_only) != 0) {
        return 30;
    }
    if (ioctl(master, TIOCSWINSZ, &window) != 0 || ioctl(slave, TIOCGWINSZ, &readback) != 0
        || memcmp(&window, &readback, sizeof(window)) != 0 || tcgetattr(slave, settings) != 0
        || (settings->c_lflag & (ICANON | ECHO)) != (ICANON | ECHO)) {
        return 22;
    }
    return 0;
}

static int pty_data(int master, int slave, struct termios *settings)
{
    const char input[] = "bad\177\r";
    const char echo[] = "bad\b \b\r\n";
    const char binary[] = "\0\r\003";
    char bytes[8];

    if (write(master, input, sizeof(input) - 1) != sizeof(input) - 1
        || read(slave, bytes, sizeof(bytes)) != 3 || memcmp(bytes, "ba\n", 3) != 0
        || read(master, bytes, sizeof(bytes)) != sizeof(echo) - 1
        || memcmp(bytes, echo, sizeof(echo) - 1) != 0 || tcdrain(slave) != 0) {
        return 23;
    }
    if (write(slave, "\n", 1) != 1 || read(master, bytes, sizeof(bytes)) != 2 || memcmp(bytes, "\r\n", 2) != 0
        || write(master, "\004", 1) != 1 || read(slave, bytes, sizeof(bytes)) != 0) {
        return 24;
    }
    settings->c_lflag &= ~ISIG;
    if (tcsetattr(slave, TCSANOW, settings) != 0 || write(master, "\003\n", 2) != 2
        || read(slave, bytes, sizeof(bytes)) != 2 || memcmp(bytes, "\003\n", 2) != 0
        || tcflush(slave, TCOFLUSH) != 0) {
        return 31;
    }
    cfmakeraw(settings);
    /* Timed PTY reads: VMIN=0/VTIME=1 overall timeout, SIGALRM EINTR, early arrival,
     * and VMIN=3/VTIME=1 interbyte timeout returning partial count. */
    struct timespec start;
    struct timespec stop;

    settings->c_cc[VMIN] = 0;
    settings->c_cc[VTIME] = 1;
    if (tcsetattr(slave, TCSANOW, settings) != 0 || clock_gettime(CLOCK_MONOTONIC, &start) != 0
        || read(slave, bytes, sizeof(bytes)) != 0 || clock_gettime(CLOCK_MONOTONIC, &stop) != 0
        || elapsed_ns(&start, &stop) < 100000000LL) {
        return 25;
    }
    settings->c_cc[VTIME] = 20;
    alarm_received = 0;
    if (tcsetattr(slave, TCSANOW, settings) != 0 || signal(SIGALRM, record_alarm) == SIG_ERR) {
        return 25;
    }
    (void)alarm(1);
    ssize_t timed_n = read(slave, bytes, sizeof(bytes));
    int timed_err = errno;
    (void)alarm(0);
    if (timed_n != -1 || timed_err != EINTR || alarm_received != SIGALRM) {
        return 25;
    }
    if (write(master, "q", 1) != 1 || read(slave, bytes, sizeof(bytes)) != 1 || bytes[0] != 'q') {
        return 25;
    }
    settings->c_cc[VMIN] = 3;
    settings->c_cc[VTIME] = 1;
    if (tcsetattr(slave, TCSANOW, settings) != 0 || write(master, "k", 1) != 1
        || clock_gettime(CLOCK_MONOTONIC, &start) != 0
        || read(slave, bytes, sizeof(bytes)) != 1 || bytes[0] != 'k'
        || clock_gettime(CLOCK_MONOTONIC, &stop) != 0
        || elapsed_ns(&start, &stop) < 100000000LL) {
        return 25;
    }
    settings->c_cc[VTIME] = 0;
    settings->c_cc[VMIN] = 4;
    if (tcsetattr(slave, TCSAFLUSH, settings) != 0 || fcntl(slave, F_SETFL, O_NONBLOCK) != 0
        || read(slave, bytes, sizeof(bytes)) != -1 || errno != EAGAIN
        || write(master, binary, sizeof(binary) - 1) != sizeof(binary) - 1
        || read(slave, bytes, sizeof(bytes)) != sizeof(binary) - 1 || memcmp(bytes, binary, sizeof(binary) - 1) != 0
        || write(slave, binary, sizeof(binary) - 1) != sizeof(binary) - 1
        || read(master, bytes, sizeof(bytes)) != sizeof(binary) - 1 || memcmp(bytes, binary, sizeof(binary) - 1) != 0
        || fcntl(slave, F_SETFL, 0) != 0) {
        return 26;
    }
    if (fcntl(master, F_SETFL, O_NONBLOCK) != 0 || write(master, "s", 1) != 1 || write(slave, "m", 1) != 1
        || tcflush(master, TCIFLUSH) != 0 || read(master, bytes, sizeof(bytes)) != -1 || errno != EAGAIN
        || read(slave, bytes, 1) != 1 || bytes[0] != 's') {
        return 32;
    }
    if (fcntl(slave, F_SETFL, O_NONBLOCK) != 0
        || write(master, "t", 1) != 1 || write(slave, "n", 1) != 1 || tcdrain(master) != 0
        || tcflush(master, TCOFLUSH) != 0
        || tcsetattr(master, TCSAFLUSH, settings) != 0 || read(master, bytes, sizeof(bytes)) != -1 || errno != EAGAIN
        || read(slave, bytes, 1) != 1 || bytes[0] != 't'
        || fcntl(master, F_SETFL, 0) != 0 || fcntl(slave, F_SETFL, 0) != 0) {
        return 33;
    }
    return 0;
}

static int pty_child_exchange(int master, int slave)
{
    /* One slave write exceeds the 512-byte master-side queue. */
    static char payload[600];
    char bytes[64];
    pid_t child = fork();
    int status;

    if (child == 0) {
        alarm_received = 0;
        if (close(master) != 0 || signal(SIGALRM, record_alarm) == SIG_ERR) {
            _exit(1);
        }
        (void)alarm(1);
        if (read(slave, bytes, sizeof(bytes)) != -1 || errno != EINTR || alarm_received != SIGALRM) {
            _exit(2);
        }
        memset(payload, 'p', sizeof(payload));
        payload[sizeof(payload) - 1] = 'q';
        if (write(slave, payload, sizeof(payload)) != sizeof(payload)) {
            _exit(3);
        }
        /* Normal exit releases the last subsidiary open description. */
        _exit(0);
    }
    if (child < 0 || close(slave) != 0) {
        return 27;
    }
    size_t received = 0;
    while (received < sizeof(payload)) {
        ssize_t count = read(master, bytes, sizeof(bytes));

        if (count <= 0 || (size_t)count > sizeof(payload) - received) {
            return 27;
        }
        for (size_t i = 0; i < (size_t)count; ++i) {
            char expected = received + i == sizeof(payload) - 1 ? 'q' : 'p';

            if (bytes[i] != expected) {
                return 27;
            }
        }
        received += (size_t)count;
    }
    if (read(master, bytes, sizeof(bytes)) != 0 || waitpid(child, &status, 0) != child
        || !WIFEXITED(status) || WEXITSTATUS(status) != 0
        || write(master, "x", 1) != -1 || errno != EIO) {
        return 27;
    }
    return 0;
}

static int check_pty(void)
{
    int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    char name[32];
    char byte;
    struct termios settings;

    if (master < 0 || fcntl(master, F_GETFD) != FD_CLOEXEC
        || ptsname_r(master, name, 2) != ERANGE || ptsname_r(master, name, sizeof(name)) != 0
        || strcmp(name, "/dev/pts/0") != 0 || grantpt(master) != 0
        || open(name, O_RDWR | O_NOCTTY) != -1 || errno != EACCES || unlockpt(master) != 0) {
        return 20;
    }
    int slave = open(name, O_RDWR | O_NOCTTY);
    if (slave < 0) {
        return 20;
    }
    int status = pty_controls(master, slave, name, &settings);
    if (status == 0) {
        status = pty_data(master, slave, &settings);
    }
    if (status == 0) {
        status = pty_child_exchange(master, slave);
    }
    if (status != 0) {
        return status;
    }
    slave = open(name, O_RDWR | O_NOCTTY);
    if (slave < 0 || tcgetattr(slave, &settings) != 0 || (settings.c_lflag & ICANON) == 0
        || close(master) != 0 || access(name, F_OK) != -1 || errno != ENOENT
        || read(slave, &byte, 1) != 0 || write(slave, "x", 1) != -1 || errno != EIO || close(slave) != 0) {
        return 28;
    }
    puts("MICROS_TERMIOS_PTY_PASS");
    return 0;
}

static volatile sig_atomic_t hangup_received;
static volatile sig_atomic_t interrupt_received;

static void record_hangup(int signo)
{
    hangup_received = signo;
}

static void record_interrupt(int signo)
{
    interrupt_received = signo;
}

static int wait_for_hangup(const sigset_t *original)
{
    while (hangup_received == 0) {
        if (sigsuspend(original) != -1 || errno != EINTR) {
            return 43;
        }
    }
    return hangup_received == SIGHUP ? 0 : 44;
}

static int pty_session_child(int master, int slave, int ready, int outcome, int close_manager)
{
    sigset_t blocked;
    sigset_t original;
    pid_t session = setsid();
    if (session != getpid() || open("/dev/tty", O_RDWR) != -1 || errno != ENXIO
        || ioctl(slave, TIOCSCTTY, 1) != -1 || errno != EINVAL
        || ioctl(master, TIOCSCTTY, 0) != -1 || errno != ENOTTY || close(master) != 0
        || ioctl(slave, TIOCSCTTY, 0) != 0) {
        return 40;
    }
    int tty = open("/dev/tty", O_RDWR | O_NOCTTY);
    char name[32];

    if (tty < 0 || !isatty(tty) || ttyname_r(tty, name, sizeof(name)) != 0 || strcmp(name, "/dev/pts/0") != 0
        || tcgetsid(tty) != session || tcgetpgrp(tty) != session || tcsetpgrp(tty, session) != 0
        || tcsetpgrp(tty, 1) != -1 || errno != EPERM || close(slave) != 0) {
        return 41;
    }
    struct sigaction action = {.sa_handler = record_hangup};
    if (sigemptyset(&action.sa_mask) != 0 || sigaction(SIGHUP, &action, NULL) != 0
        || signal(SIGINT, record_interrupt) == SIG_ERR
        || signal(SIGALRM, record_alarm) == SIG_ERR || sigemptyset(&blocked) != 0
        || sigaddset(&blocked, SIGHUP) != 0 || sigaddset(&blocked, SIGINT) != 0
        || sigprocmask(SIG_BLOCK, &blocked, &original) != 0) {
        return 42;
    }
    int acknowledged[2] = {-1, -1};
    if (close_manager && pipe(acknowledged) != 0) {
        return 45;
    }
    pid_t foreground = fork();
    if (foreground == 0) {
        char byte;
        int status = 0;

        if (close_manager) {
            sigset_t mask = original;
            if (sigaddset(&mask, SIGHUP) != 0) {
                status = 49;
            }
            while (status == 0 && interrupt_received == 0) {
                if (sigsuspend(&mask) != -1 || errno != EINTR) {
                    status = 49;
                    break;
                }
            }
            if (status == 0 && (interrupt_received != SIGINT || write(ready, "i", 1) != 1)) {
                status = 49;
            }
        }
        if (close(ready) != 0) {
            status = 45;
        }

        if (status == 0 && close_manager) {
            if (close(acknowledged[1]) != 0 || read(acknowledged[0], &byte, 1) != 1 || byte != 'h'
                || close(acknowledged[0]) != 0 || sigprocmask(SIG_SETMASK, &original, NULL) != 0 || hangup_received != 0
                || read(tty, &byte, 1) != 0 || open("/dev/tty", O_RDWR) != -1 || errno != ENXIO) {
                status = 44;
            }
        } else if (status == 0) {
            status = wait_for_hangup(&original);
            if (status == 0 && (open("/dev/tty", O_RDWR) != -1 || errno != ENXIO)) {
                status = 44;
            }
        }
        byte = (char)status;
        _exit(write(outcome, &byte, 1) == 1 ? status : 45);
    }
    if (foreground < 0 || (close_manager && close(acknowledged[0]) != 0)
        || close(outcome) != 0 || setpgid(foreground, foreground) != 0 || tcsetpgrp(tty, foreground) != 0
        || tcgetpgrp(tty) != foreground || write(ready, "r", 1) != 1 || close(ready) != 0) {
        return 46;
    }
    if (!close_manager) {
        return 0;
    }
    (void)alarm(2);
    int hangup = wait_for_hangup(&original);
    (void)alarm(0);
    if (hangup != 0) {
        return hangup;
    }
    char byte;
    if (sigprocmask(SIG_SETMASK, &original, NULL) != 0 || interrupt_received != 0
        || write(acknowledged[1], "h", 1) != 1 || close(acknowledged[1]) != 0
        || read(tty, &byte, 1) != 0 || open("/dev/tty", O_RDWR) != -1 || errno != ENXIO) {
        return 48;
    }
    int status;
    if (waitpid(foreground, &status, 0) != foreground || !WIFEXITED(status)) {
        return 47;
    }
    if (WEXITSTATUS(status) != 0) {
        return WEXITSTATUS(status);
    }
    if (close(tty) != 0) {
        return 48;
    }
    return 0;
}

static int check_pty_session(int close_manager)
{
    int ready[2];
    int outcome[2];
    int status;
    char byte;
    int master = posix_openpt(O_RDWR | O_NOCTTY);

    if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0 || pipe(ready) != 0 || pipe(outcome) != 0) {
        return 34;
    }
    int slave = open("/dev/pts/0", O_RDWR | O_NOCTTY);
    if (slave < 0 || ioctl(slave, TIOCSCTTY, 0) != -1 || errno != EPERM) {
        return 35;
    }
    pid_t child = fork();
    if (child == 0) {
        if (close(ready[0]) != 0 || close(outcome[0]) != 0) {
            _exit(45);
        }
        _exit(pty_session_child(master, slave, ready[1], outcome[1], close_manager));
    }
    if (child < 0 || close(ready[1]) != 0 || close(outcome[1]) != 0 || close(slave) != 0) {
        return 36;
    }
    ssize_t received = read(ready[0], &byte, 1);
    if (received != 1 || byte != 'r') {
        return 38;
    }
    if (close_manager && (write(master, "\003", 1) != 1 || read(ready[0], &byte, 1) != 1 || byte != 'i')) {
        return 49;
    }
    if (close(ready[0]) != 0 || (close_manager && close(master) != 0)
        || waitpid(child, &status, 0) != child || !WIFEXITED(status)) {
        return 37;
    }
    if (WEXITSTATUS(status) != 0) {
        return WEXITSTATUS(status);
    }
    if (read(outcome[0], &byte, 1) != 1 || byte != 0 || close(outcome[0]) != 0
        || (!close_manager && close(master) != 0)) {
        return 39;
    }
    return 0;
}

static int check_pty_job_flow_winch(void)
{
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    int ready[2];
    int go[2];
    char buf[8];
    struct termios t;

    if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0
        || pipe(ready) != 0 || pipe(go) != 0) {
        return 50;
    }
    int slave = open("/dev/pts/0", O_RDWR | O_NOCTTY);
    if (slave < 0 || tcgetattr(slave, &t) != 0) {
        return 51;
    }
    t.c_iflag |= IXON;
    t.c_lflag |= TOSTOP;
    if (tcsetattr(slave, TCSANOW, &t) != 0 || tcgetattr(slave, &t) != 0
        || (t.c_iflag & IXON) == 0 || (t.c_lflag & TOSTOP) == 0) {
        return 52;
    }
    /* PTY software flow control: TCOOFF/VSTART, VSTOP/TCOON, and tcsendbreak. */
    if (fcntl(master, F_SETFL, O_NONBLOCK) != 0
        || write(slave, "ab", 2) != 2 || tcflow(slave, TCOOFF) != 0
        || read(master, buf, sizeof(buf)) != -1 || errno != EAGAIN
        || write(master, "\021", 1) != 1 || read(master, buf, sizeof(buf)) != 2 || memcmp(buf, "ab", 2) != 0
        || write(slave, "cd", 2) != 2 || write(master, "\023", 1) != 1
        || read(master, buf, sizeof(buf)) != -1 || errno != EAGAIN
        || tcflow(slave, TCOON) != 0 || read(master, buf, sizeof(buf)) != 2 || memcmp(buf, "cd", 2) != 0
        || tcsendbreak(slave, 0) != 0 || fcntl(master, F_SETFL, 0) != 0) {
        return 53;
    }

    pid_t leader = fork();
    if (leader == 0) {
        int bg_go[2];
        int fg_go[2];
        int st;
        char ch;

        if (setsid() != getpid() || close(master) != 0 || close(ready[0]) != 0 || close(go[1]) != 0
            || ioctl(slave, TIOCSCTTY, 0) != 0 || pipe(bg_go) != 0 || pipe(fg_go) != 0) {
            _exit(54);
        }
        /* Non-orphaned background child: SIGTTIN stop, TOSTOP SIGTTOU stop, tcsetattr SIGTTOU stop,
         * and SIGTTOU SIG_IGN allow for write/tcsetattr/tcflow/tcsendbreak. */
        pid_t bg = fork();
        if (bg == 0) {
            struct termios ct;
            if (setpgid(0, 0) != 0 || close(bg_go[1]) != 0 || close(fg_go[0]) != 0 || close(fg_go[1]) != 0
                || close(ready[1]) != 0 || close(go[0]) != 0
                || read(bg_go[0], &ch, 1) != 1 || close(bg_go[0]) != 0 || tcgetattr(slave, &ct) != 0) {
                _exit(55);
            }
            if (read(slave, &ch, 1) != -1 || errno != EINTR) {
                _exit(56);
            }
            if (write(slave, "X", 1) != -1 || errno != EINTR) {
                _exit(57);
            }
            if (tcsetattr(slave, TCSANOW, &ct) != -1 || errno != EINTR) {
                _exit(58);
            }
            if (signal(SIGTTOU, SIG_IGN) == SIG_ERR
                || write(slave, "Z", 1) != 1
                || tcsetattr(slave, TCSANOW, &ct) != 0
                || tcflow(slave, TCOON) != 0
                || tcsendbreak(slave, 0) != 0) {
                _exit(59);
            }
            _exit(0);
        }
        if (bg < 0 || close(bg_go[0]) != 0 || setpgid(bg, bg) != 0
            || write(bg_go[1], "b", 1) != 1 || close(bg_go[1]) != 0) {
            _exit(60);
        }
        if (waitpid(bg, &st, WUNTRACED) != bg || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGTTIN
            || kill(-bg, SIGCONT) != 0) {
            _exit(61);
        }
        if (waitpid(bg, &st, WUNTRACED) != bg || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGTTOU
            || kill(-bg, SIGCONT) != 0) {
            _exit(62);
        }
        if (waitpid(bg, &st, WUNTRACED) != bg || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGTTOU
            || kill(-bg, SIGCONT) != 0) {
            _exit(63);
        }
        if (waitpid(bg, &st, 0) != bg || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            _exit(WIFEXITED(st) ? WEXITSTATUS(st) : 64);
        }

        /* PTY SIGWINCH: delivered once on change, not on identical tcsetwinsize. */
        sigset_t wmask, omask;
        struct sigaction wsa = {.sa_handler = record_winch};
        struct winsize rb = {0};

        winch_received = 0;
        if (sigemptyset(&wsa.sa_mask) != 0 || sigaction(SIGWINCH, &wsa, NULL) != 0
            || signal(SIGALRM, record_alarm) == SIG_ERR
            || sigemptyset(&wmask) != 0 || sigaddset(&wmask, SIGWINCH) != 0
            || sigprocmask(SIG_BLOCK, &wmask, &omask) != 0
            || write(ready[1], "r", 1) != 1
            || wait_for_winch(&omask, 1) != 0
            || sigprocmask(SIG_SETMASK, &omask, NULL) != 0
            || write(ready[1], "a", 1) != 1 || close(ready[1]) != 0
            || read(go[0], &ch, 1) != 1 || close(go[0]) != 0
            || kill(getpid(), 0) != 0 || winch_received != 1
            || tcgetwinsize(slave, &rb) != 0 || rb.ws_row != 33 || rb.ws_col != 99) {
            _exit(65);
        }

        /* Orphaned background group: leader's parent is in another session, so once fg_child
         * owns foreground, leader's pgrp is orphaned -> EIO on read, TOSTOP write, tcflush,
         * and allowed write + tcsetpgrp when SIGTTOU is ignored! */
        pid_t fg = fork();
        if (fg == 0) {
            if (setpgid(0, 0) != 0 || close(fg_go[1]) != 0 || read(fg_go[0], &ch, 1) != 1) {
                _exit(66);
            }
            _exit(0);
        }
        if (fg < 0 || close(fg_go[0]) != 0 || setpgid(fg, fg) != 0 || tcsetpgrp(slave, fg) != 0) {
            _exit(67);
        }
        if (read(slave, &ch, 1) != -1 || errno != EIO
            || write(slave, "O", 1) != -1 || errno != EIO
            || tcflush(slave, TCIFLUSH) != -1 || errno != EIO
            || signal(SIGTTOU, SIG_IGN) == SIG_ERR
            || write(slave, "I", 1) != 1
            || tcsetpgrp(slave, getpid()) != 0
            || write(fg_go[1], "q", 1) != 1 || close(fg_go[1]) != 0
            || waitpid(fg, &st, 0) != fg || !WIFEXITED(st) || WEXITSTATUS(st) != 0
            || close(slave) != 0) {
            _exit(68);
        }
        _exit(0);
    }
    if (leader < 0 || close(slave) != 0 || close(ready[1]) != 0 || close(go[0]) != 0) {
        return 69;
    }
    struct winsize resized = {.ws_row = 33, .ws_col = 99};
    int status;
    char ch;
    if (read(ready[0], &ch, 1) != 1 || ch != 'r'
        || tcsetwinsize(master, &resized) != 0
        || read(ready[0], &ch, 1) != 1 || ch != 'a' || close(ready[0]) != 0
        || tcsetwinsize(master, &resized) != 0
        || kill(leader, 0) != 0 || write(go[1], "w", 1) != 1 || close(go[1]) != 0
        || waitpid(leader, &status, 0) != leader || !WIFEXITED(status)) {
        return 70;
    }
    if (WEXITSTATUS(status) != 0) {
        return WEXITSTATUS(status);
    }
    if (read(master, buf, sizeof(buf)) != 2 || memcmp(buf, "ZI", 2) != 0 || close(master) != 0) {
        return 71;
    }
    puts("MICROS_TERMIOS_JOB_FLOW_PASS");
    return 0;
}

int main(void)
{
    struct termios original;
    int fd = open("/dev/console", O_RDWR);
    int status;

    if (fd < 0 || tcgetattr(fd, &original) != 0 || (original.c_lflag & (ICANON | ECHO)) != (ICANON | ECHO)) {
        return 1;
    }
    status = check_controls(fd);
    if (status == 0) {
        status = check_raw(fd, &original);
    }
    if (tcflush(fd, TCIFLUSH) != 0 || tcsetattr(fd, TCSAFLUSH, &original) != 0 || tcdrain(fd) != 0) {
        return 2;
    }
    if (status == 0) {
        static const char marker[] = "MICROS_TERMIOS_CANONICAL_INPUT\n";
        char bytes[8];

        if (write(STDOUT_FILENO, marker, sizeof(marker) - 1) != sizeof(marker) - 1
            || read(fd, bytes, 2) != 2 || memcmp(bytes, "ok", 2) != 0
            || read(fd, bytes, sizeof(bytes)) != 3 || memcmp(bytes, "yes", 3) != 0
            || read(fd, bytes, sizeof(bytes)) != 0) {
            status = 17;
        }
    }
    if (close(fd) != 0) {
        status = 18;
    }
    if (status == 0) {
        puts("\nMICROS_TERMIOS_CONSOLE_PASS");
        status = check_pty();
    }
    if (status == 0) {
        status = check_pty_session(1);
    }
    if (status == 0) {
        status = check_pty_session(0);
    }
    if (status == 0) {
        int tty = open("/dev/tty", O_RDWR);

        if (tty < 0 || tcgetsid(tty) != getsid(0) || close(tty) != 0) {
            status = 39;
        } else {
            puts("MICROS_TERMIOS_PTY_SESSION_PASS");
            status = check_pty_job_flow_winch();
        }
    }
    if (status != 0) {
        fprintf(stderr, "MICROS_TERMIOS_FAIL step=%d errno=%d\n", status, errno);
        return 1;
    }
    return 0;
}

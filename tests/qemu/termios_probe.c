#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t alarm_received;

static void record_alarm(int signo)
{
    alarm_received = signo;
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
    if (ioctl(fd, TIOCGWINSZ, &original) != 0 || original.ws_row != 24 || original.ws_col != 80
        || ioctl(fd, TIOCSWINSZ, &current) != 0 || ioctl(fd, TIOCGWINSZ, &current) != 0
        || current.ws_row != 45 || current.ws_col != 110 || current.ws_xpixel != 640 || current.ws_ypixel != 480
        || ioctl(fd, TIOCSWINSZ, &original) != 0) {
        return 2;
    }
    if (pipe(pipes) != 0) {
        return 3;
    }
    struct termios attributes;
    int status = (tcgetattr(pipes[0], &attributes) == -1 && errno == ENOTTY) ? 0 : 4;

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
    if (status != 0) {
        fprintf(stderr, "MICROS_TERMIOS_FAIL step=%d errno=%d\n", status, errno);
        return 1;
    }
    puts("\nMICROS_TERMIOS_CONSOLE_PASS");
    return 0;
}

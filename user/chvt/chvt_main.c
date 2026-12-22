#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    int fd;

    if (argc > 2) {
        (void)fprintf(stderr, "usage: chvt [1..4]\n");
        return 2;
    }
    fd = open("/dev/tty0", O_RDWR);
    if (fd < 0) {
        perror("chvt: /dev/tty0");
        return 1;
    }
    if (argc == 1) {
        struct vt_stat st;

        if (ioctl(fd, VT_GETSTATE, &st) != 0) {
            perror("chvt: VT_GETSTATE");
            (void)close(fd);
            return 1;
        }
        (void)close(fd);
        (void)printf("%u\n", (unsigned)st.v_active);
        return 0;
    }
    {
        char *end = NULL;
        long vt = strtol(argv[1], &end, 10);

        if (end == argv[1] || *end != '\0' || vt < 1L || vt > 4L) {
            (void)fprintf(stderr, "chvt: invalid VT number (expected 1..4)\n");
            (void)close(fd);
            return 2;
        }
        if (ioctl(fd, VT_ACTIVATE, (int)vt) != 0) {
            perror("chvt: VT_ACTIVATE");
            (void)close(fd);
            return 1;
        }
        (void)close(fd);
        return 0;
    }
}

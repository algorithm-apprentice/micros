#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "micros/input.h"

int main(int argc, char **argv)
{
    if (argc < 2) {
        (void)fprintf(stderr, "usage: fbinputprobe evname | evread N | fbpwrite OFF HEX32 | vtwait N | inputstats\n");
        return 2;
    }
    if (strcmp(argv[1], "evname") == 0) {
        char name[64];
        int fd = open("/dev/input/event0", O_RDONLY);

        if (fd < 0) {
            perror("evname: open");
            return 1;
        }
        memset(name, 0, sizeof(name));
        if (ioctl(fd, EVIOCGNAME_64, name) != 0) {
            perror("evname: ioctl");
            (void)close(fd);
            return 1;
        }
        (void)close(fd);
        (void)printf("EVNAME=%s\n", name);
        return 0;
    }
    if (strcmp(argv[1], "evread") == 0 && argc == 3) {
        int count = atoi(argv[2]);
        int fd = open("/dev/input/event0", O_RDONLY);

        if (fd < 0) {
            perror("evread: open");
            return 1;
        }
        for (int i = 0; i < count; ++i) {
            struct input_event ev;
            ssize_t n = read(fd, &ev, sizeof(ev));

            if (n != (ssize_t)sizeof(ev)) {
                perror("evread: read");
                (void)close(fd);
                return 1;
            }
            (void)printf("EV type=%u code=%u val=%d\n",
                         (unsigned)ev.type, (unsigned)ev.code, (int)ev.value);
        }
        (void)close(fd);
        return 0;
    }
    if (strcmp(argv[1], "fbpwrite") == 0 && argc == 4) {
        off_t off = (off_t)strtoull(argv[2], NULL, 0);
        uint32_t val = (uint32_t)strtoul(argv[3], NULL, 16);
        uint32_t back = 0U;
        int fd = open("/dev/fb0", O_RDWR);

        if (fd < 0) {
            perror("fbpwrite: open");
            return 1;
        }
        if (pwrite(fd, &val, sizeof(val), off) != (ssize_t)sizeof(val)) {
            perror("fbpwrite: pwrite");
            (void)close(fd);
            return 1;
        }
        if (pread(fd, &back, sizeof(back), off) != (ssize_t)sizeof(back)) {
            perror("fbpwrite: pread");
            (void)close(fd);
            return 1;
        }
        (void)close(fd);
        if (back != val) {
            (void)fprintf(stderr, "fbpwrite: mismatch got=0x%08x exp=0x%08x\n",
                          (unsigned)back, (unsigned)val);
            return 1;
        }
        (void)printf("FB_PWRITE_OK off=%llu val=0x%08x\n",
                     (unsigned long long)off, (unsigned)back);
        return 0;
    }
    if (strcmp(argv[1], "vtwait") == 0 && argc == 3) {
        int vt = atoi(argv[2]);
        int fd = open("/dev/tty0", O_RDWR);

        if (fd < 0) {
            perror("vtwait: open");
            return 1;
        }
        if (ioctl(fd, VT_WAITACTIVE, vt) != 0) {
            perror("vtwait: ioctl");
            (void)close(fd);
            return 1;
        }
        (void)close(fd);
        (void)printf("VT_WAIT_OK %d\n", vt);
        return 0;
    }
    if (strcmp(argv[1], "inputstats") == 0) {
        struct sockaddr_un sun;
        struct input_sock_req req;
        struct input_sock_resp resp;
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);

        if (fd < 0) {
            perror("inputstats: socket");
            return 1;
        }
        memset(&sun, 0, sizeof(sun));
        sun.sun_family = AF_UNIX;
        strncpy(sun.sun_path, INPUT_SOCKET_PATH, sizeof(sun.sun_path) - 1U);
        if (connect(fd, (const struct sockaddr *)&sun, (socklen_t)sizeof(sun)) != 0) {
            perror("inputstats: connect");
            (void)close(fd);
            return 1;
        }
        memset(&req, 0, sizeof(req));
        req.magic = INPUT_PROTO_MAGIC;
        req.version = INPUT_PROTO_VERSION;
        req.op = INPUT_SOCK_OP_STATS;
        if (send(fd, &req, sizeof(req), MSG_NOSIGNAL) != (ssize_t)sizeof(req)
            || recv(fd, &resp, sizeof(resp), 0) != (ssize_t)sizeof(resp)
            || resp.status != 0) {
            perror("inputstats: rpc");
            (void)close(fd);
            return 1;
        }
        (void)close(fd);
        (void)printf("INPUT_STATS dev=\"%s\" hw_events=%u vt_switches=%u lu_transfers=%u lu_rollbacks=%u\n",
                     resp.dev_name, (unsigned)resp.hw_events, (unsigned)resp.vt_switches,
                     (unsigned)resp.lu_transfers, (unsigned)resp.lu_rollbacks);
        return 0;
    }
    (void)fprintf(stderr, "fbinputprobe: invalid arguments\n");
    return 2;
}

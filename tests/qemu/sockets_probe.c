#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static void fail_line(int line, int err)
{
    char msg[64];
    size_t pos = 0;
    const char *p1 = "MICROS_SOCKETS_FAIL line=";
    const char *p2 = " errno=";
    char digits[12];
    int vals[2] = {line, err};

    for (size_t i = 0; p1[i] != '\0'; ++i) {
        msg[pos++] = p1[i];
    }
    for (int k = 0; k < 2; ++k) {
        if (k == 1) {
            for (size_t i = 0; p2[i] != '\0'; ++i) {
                msg[pos++] = p2[i];
            }
        }
        int v = vals[k];
        if (v < 0) {
            msg[pos++] = '-';
            v = -v;
        }
        size_t n = 0;
        do {
            digits[n++] = (char)('0' + (v % 10));
            v /= 10;
        } while (v != 0);
        while (n > 0) {
            msg[pos++] = digits[--n];
        }
    }
    msg[pos++] = '\n';
    (void)write(1, msg, pos);
    _exit(1);
}

static void check_at(int ok, int line)
{
    if (!ok) {
        fail_line(line, errno);
    }
}

#define CHECK(expr) check_at((expr) != 0, __LINE__)

static volatile sig_atomic_t got_sigpipe;
static volatile sig_atomic_t got_sigusr1;

static void sigpipe_handler(int sig)
{
    (void)sig;
    got_sigpipe = 1;
}

static void sigusr1_handler(int sig)
{
    (void)sig;
    got_sigusr1 = 1;
}

static uint8_t *big_tx;
static uint8_t *big_rx;
enum { BIG_STREAM_LEN = 3072 };

static int send_fd_with_byte(int sock, int fd_to_send, char tag)
{
    struct iovec iov = {.iov_base = &tag, .iov_len = 1};
    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } ctrl;
    struct msghdr msg;

    memset(&ctrl, 0, sizeof(ctrl));
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctrl.buf;
    msg.msg_controllen = (socklen_t)sizeof(ctrl.buf);
    struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);

    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = (socklen_t)CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &fd_to_send, sizeof(int));
    return (int)sendmsg(sock, &msg, 0);
}

static int recv_fd_with_byte(int sock, int flags, int *fd_out, char *tag_out, int *mflags_out)
{
    struct iovec iov = {.iov_base = tag_out, .iov_len = 1};
    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } ctrl;
    struct msghdr msg;

    memset(&ctrl, 0, sizeof(ctrl));
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (fd_out != NULL) {
        msg.msg_control = ctrl.buf;
        msg.msg_controllen = (socklen_t)sizeof(ctrl.buf);
    }
    ssize_t n = recvmsg(sock, &msg, flags);

    if (mflags_out != NULL) {
        *mflags_out = msg.msg_flags;
    }
    if (n <= 0) {
        return (int)n;
    }
    if (fd_out != NULL) {
        *fd_out = -1;
        struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);

        if (cm != NULL && cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS
            && cm->cmsg_len >= (socklen_t)CMSG_LEN(sizeof(int))) {
            memcpy(fd_out, CMSG_DATA(cm), sizeof(int));
        }
    }
    return (int)n;
}

static void test_unix_socketpair_and_scm_rights(void)
{
    int sv[2] = {-1, -1};
    struct stat st;
    char buf[32];

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(fstat(sv[0], &st) == 0 && S_ISSOCK(st.st_mode));
    CHECK(lseek(sv[0], 0, SEEK_CUR) == -1 && errno == ESPIPE);
    CHECK(sockatmark(sv[0]) == 0);

    /* writev + recv(MSG_PEEK) + recv(MSG_WAITALL) */
    struct iovec wv[2] = {
        {.iov_base = (void *)"hello ", .iov_len = 6},
        {.iov_base = (void *)"unix!", .iov_len = 5},
    };
    CHECK(writev(sv[0], wv, 2) == 11);
    memset(buf, 0, sizeof(buf));
    CHECK(recv(sv[1], buf, 5, MSG_PEEK) == 5 && memcmp(buf, "hello", 5) == 0);
    memset(buf, 0, sizeof(buf));
    CHECK(recv(sv[1], buf, 11, MSG_WAITALL) == 11 && memcmp(buf, "hello unix!", 11) == 0);

    /* B8: readv with 2 iovecs must not block on iov[1] after iov[0] fills; recvmsg MSG_WAITALL */
    CHECK(send(sv[0], "ABCD", 4, 0) == 4);
    char rv0[4] = {0};
    char rv1[4] = {0};
    struct iovec rviov[2] = {
        {.iov_base = rv0, .iov_len = 4},
        {.iov_base = rv1, .iov_len = 4},
    };
    CHECK(readv(sv[1], rviov, 2) == 4 && memcmp(rv0, "ABCD", 4) == 0);
    CHECK(send(sv[0], "123", 3, 0) == 3);
    CHECK(send(sv[0], "456", 3, 0) == 3);
    struct msghdr wmsg;
    memset(&wmsg, 0, sizeof(wmsg));
    rviov[0].iov_len = 3;
    rviov[1].iov_len = 3;
    wmsg.msg_iov = rviov;
    wmsg.msg_iovlen = 2;
    CHECK(recvmsg(sv[1], &wmsg, MSG_WAITALL) == 6
          && memcmp(rv0, "123", 3) == 0 && memcmp(rv1, "456", 3) == 0);
    /* F1: partial MSG_WAITALL|MSG_DONTWAIT with msg_control must zero msg_controllen */
    {
        char cbuf[CMSG_SPACE(sizeof(int))];
        memset(cbuf, 0x5A, sizeof(cbuf));
        CHECK(send(sv[0], "PQ", 2, 0) == 2);
        memset(&wmsg, 0, sizeof(wmsg));
        wmsg.msg_iov = rviov;
        wmsg.msg_iovlen = 2;
        wmsg.msg_control = cbuf;
        wmsg.msg_controllen = (socklen_t)sizeof(cbuf);
        CHECK(recvmsg(sv[1], &wmsg, MSG_WAITALL | MSG_DONTWAIT) == 2
              && memcmp(rv0, "PQ", 2) == 0 && wmsg.msg_controllen == 0);
    }

    /* B4: malformed cmsg_len > msg_controllen and overflowing iov_len sum -> EINVAL */
    {
        char bad_ctrl[CMSG_SPACE(sizeof(int))];
        struct msghdr bmsg;
        struct iovec biov[2] = {
            {.iov_base = rv0, .iov_len = (size_t)INT64_MAX},
            {.iov_base = rv1, .iov_len = 1},
        };
        memset(bad_ctrl, 0, sizeof(bad_ctrl));
        memset(&bmsg, 0, sizeof(bmsg));
        bmsg.msg_iov = biov;
        bmsg.msg_iovlen = 2;
        CHECK(sendmsg(sv[0], &bmsg, 0) == -1 && errno == EINVAL);
        CHECK(recvmsg(sv[1], &bmsg, 0) == -1 && errno == EINVAL);
        biov[0].iov_len = 1;
        bmsg.msg_iovlen = 1;
        bmsg.msg_control = bad_ctrl;
        bmsg.msg_controllen = (socklen_t)CMSG_LEN(0);
        struct cmsghdr *bcm = CMSG_FIRSTHDR(&bmsg);
        bcm->cmsg_level = SOL_SOCKET;
        bcm->cmsg_type = SCM_RIGHTS;
        bcm->cmsg_len = (socklen_t)CMSG_LEN(sizeof(int) * 4);
        CHECK(sendmsg(sv[0], &bmsg, 0) == -1 && errno == EINVAL);
    }

    /* B3: recvmsg with exact CMSG_LEN(sizeof(int)) control buffer must not overflow canary */
    {
        int pfd_b3[2] = {-1, -1};
        CHECK(pipe(pfd_b3) == 0);
        CHECK(send_fd_with_byte(sv[0], pfd_b3[0], 'B') == 1);
        union {
            unsigned char bytes[CMSG_SPACE(sizeof(int)) + 8];
            struct cmsghdr align;
        } exact_ctrl;
        memset(exact_ctrl.bytes, 0xA5, sizeof(exact_ctrl.bytes));
        char btag = 0;
        struct iovec biov = {.iov_base = &btag, .iov_len = 1};
        struct msghdr bmsg;
        memset(&bmsg, 0, sizeof(bmsg));
        bmsg.msg_iov = &biov;
        bmsg.msg_iovlen = 1;
        bmsg.msg_control = exact_ctrl.bytes;
        bmsg.msg_controllen = (socklen_t)CMSG_LEN(sizeof(int));
        CHECK(recvmsg(sv[1], &bmsg, 0) == 1 && btag == 'B'
              && bmsg.msg_controllen == (socklen_t)CMSG_LEN(sizeof(int)));
        for (size_t k = CMSG_LEN(sizeof(int)); k < sizeof(exact_ctrl.bytes); ++k) {
            CHECK(exact_ctrl.bytes[k] == 0xA5);
        }
        struct cmsghdr *cm = CMSG_FIRSTHDR(&bmsg);
        int got_fd = -1;
        CHECK(cm != NULL && cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS);
        memcpy(&got_fd, CMSG_DATA(cm), sizeof(int));
        CHECK(got_fd >= 0);
        close(got_fd);
        close(pfd_b3[0]);
        close(pfd_b3[1]);
    }

    /* SCM_RIGHTS FD passing across fork() + MSG_CMSG_CLOEXEC + MSG_CTRUNC */
    int pfd[2] = {-1, -1};
    CHECK(pipe(pfd) == 0);
    CHECK(write(pfd[1], "FD-PASS-OK", 10) == 10);

    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(sv[0]);
        close(pfd[0]);
        close(pfd[1]);
        int rfd = -1;
        char tag = 0;
        int mf = 0;
        char pbuf[16] = {0};

        CHECK(recv_fd_with_byte(sv[1], MSG_CMSG_CLOEXEC, &rfd, &tag, &mf) == 1);
        CHECK(tag == 'R' && rfd >= 0 && (mf & MSG_CTRUNC) == 0);
        CHECK((fcntl(rfd, F_GETFD) & FD_CLOEXEC) != 0);
        CHECK(read(rfd, pbuf, 10) == 10 && memcmp(pbuf, "FD-PASS-OK", 10) == 0);
        /* Send rfd back so parent can test MSG_CTRUNC (no control buffer). */
        CHECK(send_fd_with_byte(sv[1], rfd, 'T') == 1);
        close(rfd);
        close(sv[1]);
        _exit(0);
    }
    close(sv[1]);
    CHECK(send_fd_with_byte(sv[0], pfd[0], 'R') == 1);
    close(pfd[0]);
    close(pfd[1]);
    char back_tag = 0;
    int back_mf = 0;
    CHECK(recv_fd_with_byte(sv[0], 0, NULL, &back_tag, &back_mf) == 1);
    CHECK(back_tag == 'T' && (back_mf & MSG_CTRUNC) != 0);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* SIGPIPE check: MSG_NOSIGNAL suppresses; plain send and write raise SIGPIPE */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigpipe_handler;
    CHECK(sigaction(SIGPIPE, &sa, NULL) == 0);
    got_sigpipe = 0;
    CHECK(send(sv[0], "x", 1, MSG_NOSIGNAL) == -1 && errno == EPIPE && got_sigpipe == 0);
    CHECK(send(sv[0], "x", 1, 0) == -1 && errno == EPIPE && got_sigpipe == 1);
    got_sigpipe = 0;
    CHECK(write(sv[0], "x", 1) == -1 && errno == EPIPE && got_sigpipe == 1);
    sa.sa_handler = SIG_DFL;
    CHECK(sigaction(SIGPIPE, &sa, NULL) == 0);
    close(sv[0]);
}

static void test_unix_bound_and_dgram(void)
{
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un addr;
    struct stat st;

    CHECK(srv >= 0);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, "/u.sock");
    CHECK(bind(srv, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) == 0);
    CHECK(stat("/u.sock", &st) == 0 && S_ISSOCK(st.st_mode));
    CHECK(open("/u.sock", O_RDONLY) == -1 && errno == ENXIO);

    int dup_sock = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(dup_sock >= 0);
    CHECK(bind(dup_sock, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) == -1
          && errno == EADDRINUSE);
    close(dup_sock);

    struct sockaddr_un got;
    socklen_t gotlen = (socklen_t)sizeof(got);
    memset(&got, 0, sizeof(got));
    CHECK(getsockname(srv, (struct sockaddr *)&got, &gotlen) == 0
          && got.sun_family == AF_UNIX && strcmp(got.sun_path, "/u.sock") == 0);
    CHECK(listen(srv, 4) == 0);
    int acceptconn = 0;
    socklen_t aclen = (socklen_t)sizeof(acceptconn);
    CHECK(getsockopt(srv, SOL_SOCKET, SO_ACCEPTCONN, &acceptconn, &aclen) == 0 && acceptconn == 1);

    pid_t parent_pid = getpid();
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(srv);
        int cli = socket(AF_UNIX, SOCK_STREAM, 0);
        char buf[16] = {0};
        struct ucred cuc;
        socklen_t cuclen = (socklen_t)sizeof(cuc);

        CHECK(cli >= 0);
        CHECK(connect(cli, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) == 0);
        CHECK(getsockopt(cli, SOL_SOCKET, SO_PEERCRED, &cuc, &cuclen) == 0
              && cuc.pid == parent_pid && cuc.uid == geteuid() && cuc.gid == getegid());
        CHECK(send(cli, "ping", 4, 0) == 4);
        CHECK(shutdown(cli, SHUT_WR) == 0);
        CHECK(recv(cli, buf, 4, MSG_WAITALL) == 4 && memcmp(buf, "pong", 4) == 0);
        CHECK(recv(cli, buf, 4, 0) == 0);
        close(cli);
        _exit(0);
    }
    int acc = accept(srv, NULL, NULL);
    CHECK(acc >= 0);
    struct ucred uc;
    socklen_t uclen = (socklen_t)sizeof(uc);
    CHECK(getsockopt(acc, SOL_SOCKET, SO_PEERCRED, &uc, &uclen) == 0
          && uc.uid == geteuid() && uc.gid == getegid());
    char buf[16] = {0};
    CHECK(recv(acc, buf, 4, MSG_WAITALL) == 4 && memcmp(buf, "ping", 4) == 0);
    /* Peer shut down writes -> EOF while reverse channel still works! */
    CHECK(recv(acc, buf, 4, 0) == 0);
    CHECK(send(acc, "pong", 4, 0) == 4);
    close(acc);
    close(srv);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(unlink("/u.sock") == 0);

    /* AF_UNIX SOCK_DGRAM with MSG_TRUNC and EMSGSIZE */
    int d1 = socket(AF_UNIX, SOCK_DGRAM, 0);
    int d2 = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un daddr;

    CHECK(d1 >= 0 && d2 >= 0);
    memset(&daddr, 0, sizeof(daddr));
    daddr.sun_family = AF_UNIX;
    strcpy(daddr.sun_path, "/d.sock");
    CHECK(bind(d1, (struct sockaddr *)&daddr, (socklen_t)sizeof(daddr)) == 0);
    CHECK(sendto(d2, big_tx, 2500, 0, (struct sockaddr *)&daddr, (socklen_t)sizeof(daddr)) == -1
          && errno == EMSGSIZE);
    CHECK(sendto(d2, "dgram1234", 9, 0, (struct sockaddr *)&daddr, (socklen_t)sizeof(daddr)) == 9);
    memset(buf, 0, sizeof(buf));
    CHECK(recvfrom(d1, buf, 5, MSG_TRUNC, NULL, NULL) == 9 && memcmp(buf, "dgram", 5) == 0);
    close(d1);
    close(d2);
    CHECK(unlink("/d.sock") == 0);
}

static void test_inet_tcp_and_exec(void)
{
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    struct sockaddr_in sin;

    CHECK(srv >= 0);
    CHECK(setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, (socklen_t)sizeof(one)) == 0);
    CHECK(setsockopt(srv, IPPROTO_TCP, TCP_NODELAY, &one, (socklen_t)sizeof(one)) == 0);
    int nodelay = 0;
    socklen_t ndlen = (socklen_t)sizeof(nodelay);
    CHECK(getsockopt(srv, IPPROTO_TCP, TCP_NODELAY, &nodelay, &ndlen) == 0 && nodelay == 1);

    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = 0;
    CHECK(bind(srv, (struct sockaddr *)&sin, (socklen_t)sizeof(sin)) == 0);
    socklen_t slen = (socklen_t)sizeof(sin);
    CHECK(getsockname(srv, (struct sockaddr *)&sin, &slen) == 0
          && sin.sin_family == AF_INET && sin.sin_addr.s_addr == htonl(INADDR_LOOPBACK)
          && sin.sin_port != 0);
    CHECK(listen(srv, 4) == 0);

    /* Nonblocking TCP connect -> EINPROGRESS -> poll(POLLOUT) -> SO_ERROR == 0 */
    int nbc = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    CHECK(nbc >= 0);
    CHECK(connect(nbc, (struct sockaddr *)&sin, (socklen_t)sizeof(sin)) == -1
          && errno == EINPROGRESS);
    struct pollfd pfd = {.fd = nbc, .events = POLLOUT};
    CHECK(poll(&pfd, 1, 1000) == 1 && (pfd.revents & POLLOUT) != 0);
    int soerr = -1;
    socklen_t errlen = (socklen_t)sizeof(soerr);
    CHECK(getsockopt(nbc, SOL_SOCKET, SO_ERROR, &soerr, &errlen) == 0 && soerr == 0);
    struct sockaddr_in peer;
    socklen_t plen = (socklen_t)sizeof(peer);
    CHECK(getpeername(nbc, (struct sockaddr *)&peer, &plen) == 0 && peer.sin_port == sin.sin_port);

    struct sockaddr_in caddr;
    socklen_t clen = (socklen_t)sizeof(caddr);
    int acc = accept4(
        srv, (struct sockaddr *)&caddr, &clen, SOCK_CLOEXEC | SOCK_CLOFORK | SOCK_NONBLOCK
    );
    CHECK(acc >= 0 && fcntl(acc, F_GETFD) == (FD_CLOEXEC | FD_CLOFORK)
          && (fcntl(acc, F_GETFL) & O_NONBLOCK) != 0
          && caddr.sin_family == AF_INET && caddr.sin_port != 0);
    close(acc);
    close(nbc);

    /* 3 KiB multi-buffer stream over fork() */
    for (size_t i = 0; i < BIG_STREAM_LEN; ++i) {
        big_tx[i] = (uint8_t)((i * 37U + 13U) & 0xffU);
    }
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(srv);
        int cli = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(cli >= 0);
        CHECK(connect(cli, (struct sockaddr *)&sin, (socklen_t)sizeof(sin)) == 0);
        size_t sent = 0;
        while (sent < BIG_STREAM_LEN) {
            ssize_t n = send(cli, big_tx + sent, BIG_STREAM_LEN - sent, 0);
            CHECK(n > 0);
            sent += (size_t)n;
        }
        CHECK(shutdown(cli, SHUT_WR) == 0);
        char ack[4] = {0};
        CHECK(recv(cli, ack, 3, MSG_WAITALL) == 3 && memcmp(ack, "ACK", 3) == 0);
        close(cli);
        _exit(0);
    }
    acc = accept(srv, NULL, NULL);
    CHECK(acc >= 0);
    memset(big_rx, 0, BIG_STREAM_LEN);
    CHECK(recv(acc, big_rx, BIG_STREAM_LEN, MSG_WAITALL) == (ssize_t)BIG_STREAM_LEN);
    CHECK(memcmp(big_rx, big_tx, BIG_STREAM_LEN) == 0);
    CHECK(recv(acc, big_rx, 1, 0) == 0);
    CHECK(send(acc, "ACK", 3, 0) == 3);
    close(acc);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* ECONNRESET when peer closes with unread bytes */
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(srv);
        int cli = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(cli >= 0);
        CHECK(connect(cli, (struct sockaddr *)&sin, (socklen_t)sizeof(sin)) == 0);
        struct pollfd rp = {.fd = cli, .events = POLLIN};
        CHECK(poll(&rp, 1, 1000) == 1 && (rp.revents & POLLIN) != 0);
        /* Close WITHOUT reading queued bytes -> triggers TCP RST! */
        close(cli);
        _exit(0);
    }
    acc = accept(srv, NULL, NULL);
    CHECK(acc >= 0);
    CHECK(send(acc, "UNREAD", 6, 0) == 6);
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    char tmp[8];
    CHECK(recv(acc, tmp, sizeof(tmp), 0) == -1 && errno == ECONNRESET);
    close(acc);

    /* Surviving TCP socket fd across fork() + exec() */
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(srv);
        int cli = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(cli >= 0);
        CHECK(connect(cli, (struct sockaddr *)&sin, (socklen_t)sizeof(sin)) == 0);
        CHECK(dup2(cli, 1) == 1);
        close(cli);
        execl("/sbin/socktest", "socktest", "--exec-child", (char *)NULL);
        _exit(99);
    }
    acc = accept(srv, NULL, NULL);
    CHECK(acc >= 0);
    char ebuf[16] = {0};
    CHECK(recv(acc, ebuf, 12, MSG_WAITALL) == 12 && memcmp(ebuf, "EXEC-SOCK-OK", 12) == 0);
    close(acc);
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    close(srv);
}

static void test_inet_udp_and_netdb(void)
{
    /* arpa/inet.h + netdb.h */
    CHECK(ntohs(htons(0x1234)) == 0x1234);
    CHECK(ntohl(htonl(UINT32_C(0x7f000001))) == UINT32_C(0x7f000001));
    struct in_addr ia;
    char ipbuf[INET6_ADDRSTRLEN];
    CHECK(inet_pton(AF_INET, "127.0.0.1", &ia) == 1 && ia.s_addr == htonl(INADDR_LOOPBACK));
    CHECK(inet_ntop(AF_INET, &ia, ipbuf, sizeof(ipbuf)) != NULL && strcmp(ipbuf, "127.0.0.1") == 0);
    CHECK(inet_addr("127.0.0.1") == htonl(INADDR_LOOPBACK)
          && strcmp(inet_ntoa(ia), "127.0.0.1") == 0);
    struct in6_addr ia6;
    CHECK(inet_pton(AF_INET6, "::1", &ia6) == 1 && IN6_IS_ADDR_LOOPBACK(&ia6));
    CHECK(inet_ntop(AF_INET6, &ia6, ipbuf, sizeof(ipbuf)) != NULL && strcmp(ipbuf, "::1") == 0);

    struct addrinfo hints;
    struct addrinfo *ai = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_CANONNAME;
    CHECK(getaddrinfo("localhost", "http", &hints, &ai) == 0 && ai != NULL);
    struct sockaddr_in *asin = (struct sockaddr_in *)ai->ai_addr;
    CHECK(asin->sin_addr.s_addr == htonl(INADDR_LOOPBACK) && ntohs(asin->sin_port) == 80
          && ai->ai_canonname != NULL && strcmp(ai->ai_canonname, "localhost") == 0);

    char hbuf[32] = {0};
    char sbuf[16] = {0};
    CHECK(getnameinfo(ai->ai_addr, ai->ai_addrlen, hbuf, sizeof(hbuf), sbuf, sizeof(sbuf), 0) == 0
          && strcmp(hbuf, "localhost") == 0 && strcmp(sbuf, "http") == 0);
    CHECK(getnameinfo(ai->ai_addr, ai->ai_addrlen, hbuf, sizeof(hbuf), sbuf, sizeof(sbuf),
                      NI_NUMERICHOST | NI_NUMERICSERV) == 0
          && strcmp(hbuf, "127.0.0.1") == 0 && strcmp(sbuf, "80") == 0);
    CHECK(getnameinfo(ai->ai_addr, 0, hbuf, sizeof(hbuf), NULL, 0, 0) == EAI_FAIL);
    freeaddrinfo(ai);

    CHECK(getaddrinfo("no.such.host", "80", &hints, &ai) == EAI_NONAME);
    CHECK(gai_strerror(EAI_NONAME) != NULL && gai_strerror(EAI_NONAME)[0] != '\0');
    CHECK(getprotobyname("tcp") != NULL && getprotobyname("tcp")->p_proto == IPPROTO_TCP);
    CHECK(getservbyname("http", "tcp") != NULL && ntohs((uint16_t)getservbyname("http", "tcp")->s_port) == 80);
    CHECK(getservbyport(htons(80), "bogus") == NULL);

    /* UDP bind, sendto, recvfrom, connect filter, AF_UNSPEC disconnect, SO_RCVTIMEO */
    int u1 = socket(AF_INET, SOCK_DGRAM, 0);
    int u2 = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a1, a2, from;
    socklen_t len1 = (socklen_t)sizeof(a1);
    socklen_t len2 = (socklen_t)sizeof(a2);
    socklen_t flen = (socklen_t)sizeof(from);

    CHECK(u1 >= 0 && u2 >= 0);
    memset(&a1, 0, sizeof(a1));
    a1.sin_family = AF_INET;
    a1.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(u1, (struct sockaddr *)&a1, len1) == 0);
    CHECK(getsockname(u1, (struct sockaddr *)&a1, &len1) == 0 && a1.sin_port != 0);

    CHECK(sendto(u2, "udp-hello", 9, 0, (struct sockaddr *)&a1, len1) == 9);
    char ubuf[16] = {0};
    CHECK(recvfrom(u1, ubuf, sizeof(ubuf), 0, (struct sockaddr *)&from, &flen) == 9
          && memcmp(ubuf, "udp-hello", 9) == 0 && from.sin_port != 0);
    CHECK(getsockname(u2, (struct sockaddr *)&a2, &len2) == 0 && a2.sin_port == from.sin_port);

    /* Connected UDP + atomic writev datagram + AF_UNSPEC unconnect */
    CHECK(connect(u2, (struct sockaddr *)&a1, len1) == 0);
    struct iovec wiov[2] = {
        {.iov_base = (void *)"conn-", .iov_len = 5},
        {.iov_base = (void *)"udp", .iov_len = 3},
    };
    CHECK(writev(u2, wiov, 2) == 8);
    memset(ubuf, 0, sizeof(ubuf));
    CHECK(recv(u1, ubuf, sizeof(ubuf), 0) == 8 && memcmp(ubuf, "conn-udp", 8) == 0);
    struct sockaddr unspec = {.sa_family = AF_UNSPEC};
    CHECK(connect(u2, &unspec, (socklen_t)sizeof(unspec)) == 0);

    /* SO_RCVTIMEO expires cleanly with EAGAIN; M1: accept on DGRAM fails immediately */
    struct timeval tv = {.tv_sec = 0, .tv_usec = 30000};
    CHECK(setsockopt(u1, SOL_SOCKET, SO_RCVTIMEO, &tv, (socklen_t)sizeof(tv)) == 0);
    CHECK(accept(u1, NULL, NULL) == -1 && errno == EOPNOTSUPP);
    CHECK(recv(u1, ubuf, sizeof(ubuf), 0) == -1 && errno == EAGAIN);

    close(u1);
    close(u2);
}

struct mt_tcp_arg {
    int srv_fd;
    uint16_t port_nbo;
};

static void *mt_tcp_server(void *raw)
{
    struct mt_tcp_arg *arg = (struct mt_tcp_arg *)raw;
    int conn = accept(arg->srv_fd, NULL, NULL);
    char buf[32] = {0};

    if (conn < 0) {
        return (void *)(uintptr_t)1;
    }
    ssize_t n = recv(conn, buf, 11, MSG_WAITALL);

    if (n != 11 || memcmp(buf, "PTHREAD-TCP", 11) != 0) {
        close(conn);
        return (void *)(uintptr_t)2;
    }
    if (send(conn, "ECHO-TCP-OK", 11, 0) != 11) {
        close(conn);
        return (void *)(uintptr_t)3;
    }
    close(conn);
    return NULL;
}

static void test_poll_eintr_and_pthread_tcp(void)
{
    /* Mixed poll() and select() over pipe + AF_UNIX + AF_INET */
    int pfd[2] = {-1, -1};
    int sv[2] = {-1, -1};
    CHECK(pipe(pfd) == 0 && socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(send(sv[0], "S", 1, 0) == 1);

    struct pollfd pfds[2] = {
        {.fd = pfd[0], .events = POLLIN},
        {.fd = sv[1], .events = POLLIN},
    };
    CHECK(poll(pfds, 2, 500) == 1 && pfds[0].revents == 0 && (pfds[1].revents & POLLIN) != 0);

    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(pfd[0], &rfds);
    FD_SET(sv[1], &rfds);
    int maxfd = pfd[0] > sv[1] ? pfd[0] : sv[1];
    struct timeval tv = {.tv_sec = 0, .tv_usec = 50000};
    CHECK(select(maxfd + 1, &rfds, NULL, NULL, &tv) == 1
          && !FD_ISSET(pfd[0], &rfds) && FD_ISSET(sv[1], &rfds));
    char ch = 0;
    CHECK(recv(sv[1], &ch, 1, 0) == 1 && ch == 'S');
    close(pfd[0]);
    close(pfd[1]);
    close(sv[0]);
    close(sv[1]);

    /* Signal EINTR on blocked accept() */
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sin;
    socklen_t slen = (socklen_t)sizeof(sin);
    CHECK(srv >= 0);
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(bind(srv, (struct sockaddr *)&sin, slen) == 0);
    CHECK(getsockname(srv, (struct sockaddr *)&sin, &slen) == 0 && sin.sin_port != 0);
    CHECK(listen(srv, 4) == 0);

    /* Deterministic repeating ITIMER_REAL interrupts blocked accept() with EINTR */
    struct sigaction sa;
    struct itimerval itv;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigusr1_handler;
    CHECK(sigaction(SIGALRM, &sa, NULL) == 0);
    got_sigusr1 = 0;
    memset(&itv, 0, sizeof(itv));
    itv.it_value.tv_usec = 20000;
    itv.it_interval.tv_usec = 20000;
    CHECK(setitimer(ITIMER_REAL, &itv, NULL) == 0);
    CHECK(accept(srv, NULL, NULL) == -1 && errno == EINTR && got_sigusr1 >= 1);
    memset(&itv, 0, sizeof(itv));
    CHECK(setitimer(ITIMER_REAL, &itv, NULL) == 0);

    /* Multithreaded <pthread.h> TCP echo server + client in one process */
    struct mt_tcp_arg arg = {.srv_fd = srv, .port_nbo = sin.sin_port};
    pthread_t th;
    void *tret = (void *)(uintptr_t)99;
    CHECK(pthread_create(&th, NULL, mt_tcp_server, &arg) == 0);
    int cli = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(cli >= 0);
    CHECK(connect(cli, (struct sockaddr *)&sin, slen) == 0);
    CHECK(send(cli, "PTHREAD-TCP", 11, 0) == 11);
    char reply[16] = {0};
    CHECK(recv(cli, reply, 11, MSG_WAITALL) == 11 && memcmp(reply, "ECHO-TCP-OK", 11) == 0);
    close(cli);
    CHECK(pthread_join(th, &tret) == 0 && tret == NULL);
    close(srv);
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--exec-child") == 0) {
        if (write(1, "EXEC-SOCK-OK", 12) != 12) {
            return 2;
        }
        return 0;
    }
    big_tx = (uint8_t *)malloc(BIG_STREAM_LEN);
    big_rx = (uint8_t *)malloc(BIG_STREAM_LEN);
    CHECK(big_tx != NULL && big_rx != NULL);
    test_unix_socketpair_and_scm_rights();
    test_unix_bound_and_dgram();
    test_inet_tcp_and_exec();
    test_inet_udp_and_netdb();
    test_poll_eintr_and_pthread_tcp();
    free(big_tx);
    free(big_rx);
    (void)write(1, "MICROS_SOCKETS_PROBE_PASS\n", 26);
    return 0;
}

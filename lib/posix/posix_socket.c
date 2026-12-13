#include "lib/posix/posix_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>

#include "lib/runtime/memory.h"
#include "micros/grant.h"

static bool encode_sock_flags(int posix_flags, uint32_t *vfs_flags_out)
{
    int known = SOCK_NONBLOCK | SOCK_CLOEXEC | SOCK_CLOFORK;
    uint32_t out = 0;

    if ((posix_flags & ~known) != 0) {
        return false;
    }
    if ((posix_flags & SOCK_NONBLOCK) != 0) {
        out |= MICROS_VFS_SOCK_FLAG_NONBLOCK;
    }
    if ((posix_flags & SOCK_CLOEXEC) != 0) {
        out |= MICROS_VFS_SOCK_FLAG_CLOEXEC;
    }
    if ((posix_flags & SOCK_CLOFORK) != 0) {
        out |= MICROS_VFS_SOCK_FLAG_CLOFORK;
    }
    *vfs_flags_out = out;
    return true;
}

static int encode_sockaddr_to_wire(
    const struct sockaddr *addr,
    socklen_t addrlen,
    struct micros_vfs_socket_addr_wire *wire
)
{
    (void)micros_runtime_memset(wire, 0, sizeof(*wire));
    if (addr == NULL) {
        return EFAULT;
    }
    if (addrlen < sizeof(sa_family_t)) {
        return EINVAL;
    }
    sa_family_t fam = addr->sa_family;

    if (fam == AF_UNSPEC) {
        wire->family = MICROS_VFS_AF_UNSPEC;
        return 0;
    }
    if (fam == AF_UNIX) {
        size_t off = offsetof(struct sockaddr_un, sun_path);

        if ((size_t)addrlen <= off) {
            return EINVAL;
        }
        const struct sockaddr_un *un = (const struct sockaddr_un *)addr;
        size_t max_len = (size_t)addrlen - off;

        if (max_len > sizeof(un->sun_path)) {
            max_len = sizeof(un->sun_path);
        }
        size_t len = 0;

        while (len < max_len && un->sun_path[len] != '\0') {
            ++len;
        }
        if (len == 0 || len >= MICROS_VFS_SOCKET_UNIX_PATH_MAX) {
            return EINVAL;
        }
        wire->family = MICROS_VFS_AF_UNIX;
        wire->path_len = (uint32_t)len;
        (void)micros_runtime_memcpy(wire->path, un->sun_path, len);
        return 0;
    }
    if (fam == AF_INET) {
        if ((size_t)addrlen < sizeof(struct sockaddr_in)) {
            return EINVAL;
        }
        struct sockaddr_in sin;

        (void)micros_runtime_memcpy(&sin, addr, sizeof(sin));
        wire->family = MICROS_VFS_AF_INET;
        wire->port = sin.sin_port;
        wire->ipv4 = sin.sin_addr.s_addr;
        return 0;
    }
    if (fam == AF_INET6) {
        if ((size_t)addrlen < sizeof(struct sockaddr_in6)) {
            return EINVAL;
        }
        struct sockaddr_in6 sin6;

        (void)micros_runtime_memcpy(&sin6, addr, sizeof(sin6));
        wire->family = MICROS_VFS_AF_INET6;
        wire->port = sin6.sin6_port;
        wire->ipv4 = sin6.sin6_flowinfo;
        wire->reserved = sin6.sin6_scope_id;
        (void)micros_runtime_memcpy(wire->path, &sin6.sin6_addr, 16U);
        return 0;
    }
    return EAFNOSUPPORT;
}

static void decode_wire_to_sockaddr(
    const struct micros_vfs_socket_addr_wire *wire,
    struct sockaddr *addr,
    socklen_t *addrlen
)
{
    if (addr == NULL || addrlen == NULL) {
        return;
    }
    if (wire->family == MICROS_VFS_AF_INET) {
        struct sockaddr_in sin;

        (void)micros_runtime_memset(&sin, 0, sizeof(sin));
        sin.sin_family = AF_INET;
        sin.sin_port = wire->port;
        sin.sin_addr.s_addr = wire->ipv4;
        socklen_t copy = *addrlen < (socklen_t)sizeof(sin) ? *addrlen : (socklen_t)sizeof(sin);

        if (copy > 0) {
            (void)micros_runtime_memcpy(addr, &sin, copy);
        }
        *addrlen = (socklen_t)sizeof(sin);
        return;
    }
    if (wire->family == MICROS_VFS_AF_INET6) {
        struct sockaddr_in6 sin6;

        (void)micros_runtime_memset(&sin6, 0, sizeof(sin6));
        sin6.sin6_family = AF_INET6;
        sin6.sin6_port = wire->port;
        sin6.sin6_flowinfo = wire->ipv4;
        sin6.sin6_scope_id = wire->reserved;
        (void)micros_runtime_memcpy(&sin6.sin6_addr, wire->path, 16U);
        socklen_t copy = *addrlen < (socklen_t)sizeof(sin6) ? *addrlen : (socklen_t)sizeof(sin6);

        if (copy > 0) {
            (void)micros_runtime_memcpy(addr, &sin6, copy);
        }
        *addrlen = (socklen_t)sizeof(sin6);
        return;
    }
    if (wire->family == MICROS_VFS_AF_UNIX) {
        struct sockaddr_un un;
        size_t off = offsetof(struct sockaddr_un, sun_path);
        uint32_t plen = wire->path_len < MICROS_VFS_SOCKET_UNIX_PATH_MAX
            ? wire->path_len : (MICROS_VFS_SOCKET_UNIX_PATH_MAX - 1U);

        (void)micros_runtime_memset(&un, 0, sizeof(un));
        un.sun_family = AF_UNIX;
        if (plen > 0) {
            (void)micros_runtime_memcpy(un.sun_path, wire->path, plen);
            un.sun_path[plen] = '\0';
        }
        socklen_t actual = plen > 0 ? (socklen_t)(off + plen + 1U) : (socklen_t)off;
        socklen_t copy = *addrlen < actual ? *addrlen : actual;

        if (copy > 0) {
            (void)micros_runtime_memcpy(addr, &un, copy);
        }
        *addrlen = actual;
    }
}

static int sock_wait_for_io(int fd, bool for_write, int msg_flags)
{
    if ((msg_flags & MSG_DONTWAIT) != 0) {
        return 0;
    }
    int fl = fcntl(fd, F_GETFL);

    if (fl < 0 || (fl & O_NONBLOCK) != 0) {
        return 0;
    }
    struct timeval tv = {0};
    socklen_t tvlen = (socklen_t)sizeof(tv);

    if (getsockopt(fd, SOL_SOCKET, for_write ? SO_SNDTIMEO : SO_RCVTIMEO, &tv, &tvlen) == 0
        && (tv.tv_sec > 0 || tv.tv_usec > 0)) {
        int ms;

        if (tv.tv_sec > 2000000L) {
            ms = 2000000000;
        } else {
            ms = (int)(tv.tv_sec * 1000L + (tv.tv_usec + 999L) / 1000L);
            if (ms <= 0) {
                ms = 1;
            }
        }
        struct pollfd pfd = {
            .fd = fd,
            .events = (short)(for_write ? POLLOUT : POLLIN),
        };
        int pr = poll(&pfd, 1, ms);

        if (pr < 0) {
            return -1;
        }
        if (pr == 0) {
            return micros_posix_set_errno(EAGAIN);
        }
        return 0;
    }
    if (micros_posix_pthread_hooks != NULL) {
        return micros_posix_pthread_hooks->io_wait_hook(fd, for_write);
    }
    return 0;
}

int socket(int domain, int type, int protocol)
{
    int base_type = type & 0xff;
    uint32_t vfs_flags = 0;

    if (domain < 0 || protocol < 0 || protocol > 0xffff
        || !encode_sock_flags(type & ~0xff, &vfs_flags)) {
        return micros_posix_set_errno(EINVAL);
    }
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err = micros_application_socket_call(
        NULL, (uint32_t)domain, MICROS_VFS_SOCKET_CREATE,
        (uint32_t)base_type | vfs_flags | ((uint32_t)protocol << 16),
        0U, 0U, &res
    );

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return (int)res.descriptor;
}

int socketpair(int domain, int type, int protocol, int socket_vector[2])
{
    int base_type = type & 0xff;
    uint32_t vfs_flags = 0;

    if (socket_vector == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (domain < 0 || protocol < 0 || protocol > 0xffff
        || !encode_sock_flags(type & ~0xff, &vfs_flags)) {
        return micros_posix_set_errno(EINVAL);
    }
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err = micros_application_socket_call(
        NULL, (uint32_t)domain, MICROS_VFS_SOCKET_PAIR,
        (uint32_t)base_type | vfs_flags | ((uint32_t)protocol << 16),
        0U, 0U, &res
    );

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    socket_vector[0] = (int)res.descriptor;
    socket_vector[1] = (int)res.mode;
    return 0;
}

int bind(int sockfd, const struct sockaddr *address, socklen_t address_len)
{
    if (sockfd < 0 || sockfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    int slot = -1;
    struct micros_application_client *client = micros_posix_acquire_client(&slot);

    if (client == NULL) {
        return -1;
    }
    struct micros_vfs_socket_wire *wire = (struct micros_vfs_socket_wire *)client->page;

    (void)micros_runtime_memset(wire, 0, sizeof(*wire));
    int enc_err = encode_sockaddr_to_wire(address, address_len, &wire->addr);

    if (enc_err != 0) {
        micros_posix_release_client(slot);
        return micros_posix_set_errno(enc_err);
    }
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err = micros_application_socket_call(
        client, (uint32_t)sockfd, MICROS_VFS_SOCKET_BIND, 0U,
        MICROS_GRANT_PERMISSION_READ, sizeof(*wire), &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int listen(int sockfd, int backlog)
{
    if (sockfd < 0 || sockfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    uint32_t bl = backlog <= 0 ? 1U : (uint32_t)backlog;
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err = micros_application_socket_call(
        NULL, (uint32_t)sockfd, MICROS_VFS_SOCKET_LISTEN, bl, 0U, 0U, &res
    );

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int accept4(int sockfd, struct sockaddr *restrict address, socklen_t *restrict address_len, int flags)
{
    uint32_t vfs_flags = 0;

    if (sockfd < 0 || sockfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (!encode_sock_flags(flags, &vfs_flags)) {
        return micros_posix_set_errno(EINVAL);
    }
    if (address != NULL && address_len == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    int acceptconn = 0;
    socklen_t alen = (socklen_t)sizeof(acceptconn);

    if (getsockopt(sockfd, SOL_SOCKET, SO_ACCEPTCONN, &acceptconn, &alen) != 0) {
        return -1;
    }
    if (acceptconn != 0 && sock_wait_for_io(sockfd, false, 0) != 0) {
        return -1;
    }
    int slot = -1;
    struct micros_application_client *client = micros_posix_acquire_client(&slot);

    if (client == NULL) {
        return -1;
    }
    struct micros_vfs_socket_wire *wire = (struct micros_vfs_socket_wire *)client->page;

    (void)micros_runtime_memset(wire, 0, sizeof(*wire));
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err = micros_application_socket_call(
        client, (uint32_t)sockfd, MICROS_VFS_SOCKET_ACCEPT, vfs_flags,
        MICROS_GRANT_PERMISSION_WRITE, sizeof(*wire), &res
    );
    if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_OK
        && address != NULL && address_len != NULL) {
        decode_wire_to_sockaddr(&wire->addr, address, address_len);
    }
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return (int)res.descriptor;
}

int accept(int sockfd, struct sockaddr *restrict address, socklen_t *restrict address_len)
{
    return accept4(sockfd, address, address_len, 0);
}

int connect(int sockfd, const struct sockaddr *address, socklen_t address_len)
{
    if (sockfd < 0 || sockfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    int slot = -1;
    struct micros_application_client *client = micros_posix_acquire_client(&slot);

    if (client == NULL) {
        return -1;
    }
    struct micros_vfs_socket_wire *wire = (struct micros_vfs_socket_wire *)client->page;

    (void)micros_runtime_memset(wire, 0, sizeof(*wire));
    int enc_err = encode_sockaddr_to_wire(address, address_len, &wire->addr);

    if (enc_err != 0) {
        micros_posix_release_client(slot);
        return micros_posix_set_errno(enc_err);
    }
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err = micros_application_socket_call(
        client, (uint32_t)sockfd, MICROS_VFS_SOCKET_CONNECT, 0U,
        MICROS_GRANT_PERMISSION_READ, sizeof(*wire), &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

static uint32_t map_send_flags(int flags, bool *valid)
{
    int known = MSG_DONTWAIT | MSG_NOSIGNAL | MSG_EOR;
    uint32_t out = 0;

    if ((flags & ~known) != 0) {
        *valid = false;
        return 0;
    }
    if ((flags & MSG_DONTWAIT) != 0) {
        out |= MICROS_VFS_MSG_DONTWAIT;
    }
    if ((flags & MSG_NOSIGNAL) != 0) {
        out |= MICROS_VFS_MSG_NOSIGNAL;
    }
    if ((flags & MSG_EOR) != 0) {
        out |= MICROS_VFS_MSG_EOR;
    }
    *valid = true;
    return out;
}

static uint32_t map_recv_flags(int flags, bool *valid)
{
    int known = MSG_PEEK | MSG_TRUNC | MSG_DONTWAIT | MSG_WAITALL
        | MSG_CMSG_CLOEXEC | MSG_CMSG_CLOFORK;
    uint32_t out = 0;

    if ((flags & ~known) != 0) {
        *valid = false;
        return 0;
    }
    if ((flags & MSG_PEEK) != 0) {
        out |= MICROS_VFS_MSG_PEEK;
    }
    if ((flags & MSG_TRUNC) != 0) {
        out |= MICROS_VFS_MSG_TRUNC;
    }
    if ((flags & MSG_DONTWAIT) != 0) {
        out |= MICROS_VFS_MSG_DONTWAIT;
    }
    if ((flags & MSG_WAITALL) != 0) {
        out |= MICROS_VFS_MSG_WAITALL;
    }
    if ((flags & MSG_CMSG_CLOEXEC) != 0) {
        out |= MICROS_VFS_MSG_CMSG_CLOEXEC;
    }
    if ((flags & MSG_CMSG_CLOFORK) != 0) {
        out |= MICROS_VFS_MSG_CMSG_CLOFORK;
    }
    *valid = true;
    return out;
}

ssize_t sendmsg(int sockfd, const struct msghdr *message, int flags)
{
    bool ok = false;
    uint32_t vfs_flags = map_send_flags(flags, &ok);

    if (sockfd < 0 || sockfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (message == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (!ok || message->msg_iovlen < 0 || message->msg_iovlen > IOV_MAX) {
        return micros_posix_set_errno(EINVAL);
    }
    if (message->msg_iovlen > 0 && message->msg_iov == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    size_t total_len = 0;

    for (int i = 0; i < message->msg_iovlen; ++i) {
        if (message->msg_iov[i].iov_len > 0 && message->msg_iov[i].iov_base == NULL) {
            return micros_posix_set_errno(EFAULT);
        }
        if (message->msg_iov[i].iov_len > (size_t)INT64_MAX - total_len) {
            return micros_posix_set_errno(EINVAL);
        }
        total_len += message->msg_iov[i].iov_len;
    }
    if (total_len > MICROS_VFS_SOCKET_PAYLOAD_MAX) {
        int stype = 0;
        socklen_t slen = (socklen_t)sizeof(stype);

        if (getsockopt(sockfd, SOL_SOCKET, SO_TYPE, &stype, &slen) == 0 && stype == SOCK_DGRAM) {
            return micros_posix_set_errno(EMSGSIZE);
        }
    }
    if (sock_wait_for_io(sockfd, true, flags) != 0) {
        return -1;
    }
    int slot = -1;
    struct micros_application_client *client = micros_posix_acquire_client(&slot);

    if (client == NULL) {
        return -1;
    }
    struct micros_vfs_socket_wire *wire = (struct micros_vfs_socket_wire *)client->page;

    (void)micros_runtime_memset(wire, 0, sizeof(*wire));
    if (message->msg_name != NULL && message->msg_namelen > 0) {
        int enc_err = encode_sockaddr_to_wire(
            (const struct sockaddr *)message->msg_name, message->msg_namelen, &wire->addr
        );
        if (enc_err != 0) {
            micros_posix_release_client(slot);
            return micros_posix_set_errno(enc_err);
        }
    }
    /* Parse SCM_RIGHTS control messages if present. */
    if (message->msg_control != NULL && message->msg_controllen > 0) {
        const unsigned char *ctrl_base = (const unsigned char *)message->msg_control;
        const unsigned char *ctrl_end = ctrl_base + (size_t)message->msg_controllen;

        for (struct cmsghdr *cm = CMSG_FIRSTHDR(message);
             cm != NULL;
             cm = CMSG_NXTHDR(message, cm)) {
            const unsigned char *cm_ptr = (const unsigned char *)cm;

            if (cm_ptr < ctrl_base
                || (size_t)(ctrl_end - cm_ptr) < sizeof(struct cmsghdr)
                || (size_t)cm->cmsg_len < CMSG_LEN(0)
                || (size_t)cm->cmsg_len > (size_t)(ctrl_end - cm_ptr)) {
                micros_posix_release_client(slot);
                return micros_posix_set_errno(EINVAL);
            }
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
                size_t datalen = (size_t)cm->cmsg_len - CMSG_LEN(0);
                size_t n = datalen / sizeof(int);

                if (wire->fd_count + n > MICROS_VFS_SOCKET_SCM_RIGHTS_MAX) {
                    micros_posix_release_client(slot);
                    return micros_posix_set_errno(EMSGSIZE);
                }
                const unsigned char *p = CMSG_DATA(cm);

                for (size_t i = 0; i < n; ++i) {
                    int fd_val = -1;

                    (void)micros_runtime_memcpy(&fd_val, p + i * sizeof(int), sizeof(int));
                    wire->fds[wire->fd_count++] = (int32_t)fd_val;
                }
            }
        }
    }
    /* Gather payload bytes from iovec into client->page + 192. */
    uint8_t *dst = client->page + MICROS_VFS_SOCKET_WIRE_HEADER_SIZE;
    size_t copied = 0;

    for (int i = 0; i < message->msg_iovlen && copied < MICROS_VFS_SOCKET_PAYLOAD_MAX; ++i) {
        size_t take = message->msg_iov[i].iov_len;

        if (take > MICROS_VFS_SOCKET_PAYLOAD_MAX - copied) {
            take = MICROS_VFS_SOCKET_PAYLOAD_MAX - copied;
        }
        if (take > 0) {
            (void)micros_runtime_memcpy(dst + copied, message->msg_iov[i].iov_base, take);
            copied += take;
        }
    }
    wire->data_len = (uint32_t)copied;
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err = micros_application_socket_call(
        client, (uint32_t)sockfd, MICROS_VFS_SOCKET_SEND, vfs_flags,
        MICROS_GRANT_PERMISSION_READ, MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + copied, &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_BROKEN_PIPE
            && (flags & MSG_NOSIGNAL) == 0) {
            (void)raise(SIGPIPE);
        }
        return micros_posix_fail_vfs(err, res.result);
    }
    return (ssize_t)res.count;
}

ssize_t sendto(
    int sockfd, const void *message, size_t length, int flags,
    const struct sockaddr *dest_addr, socklen_t dest_len
)
{
    if (length > 0 && message == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    struct iovec iov = {
        .iov_base = (void *)(uintptr_t)message,
        .iov_len = length,
    };
    struct msghdr msg = {
        .msg_name = (void *)(uintptr_t)dest_addr,
        .msg_namelen = dest_len,
        .msg_iov = &iov,
        .msg_iovlen = 1,
    };
    return sendmsg(sockfd, &msg, flags);
}

ssize_t send(int sockfd, const void *buffer, size_t length, int flags)
{
    return sendto(sockfd, buffer, length, flags, NULL, 0);
}

static ssize_t recvmsg_once(
    int sockfd, struct msghdr *message, int flags, size_t max_bytes, size_t iov_skip
)
{
    bool ok = false;
    uint32_t vfs_flags = map_recv_flags(flags, &ok);

    if (!ok) {
        return micros_posix_set_errno(EINVAL);
    }
    if (sock_wait_for_io(sockfd, false, flags) != 0) {
        return -1;
    }
    uint32_t max_fds = 0;

    if (message->msg_control != NULL && (size_t)message->msg_controllen >= CMSG_LEN(sizeof(int))) {
        size_t avail = (size_t)message->msg_controllen - CMSG_LEN(0);

        max_fds = (uint32_t)(avail / sizeof(int));
        if (max_fds > MICROS_VFS_SOCKET_SCM_RIGHTS_MAX) {
            max_fds = MICROS_VFS_SOCKET_SCM_RIGHTS_MAX;
        }
    }
    size_t cap = max_bytes > MICROS_VFS_SOCKET_PAYLOAD_MAX
        ? MICROS_VFS_SOCKET_PAYLOAD_MAX : max_bytes;
    int slot = -1;
    struct micros_application_client *client = micros_posix_acquire_client(&slot);

    if (client == NULL) {
        return -1;
    }
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err = micros_application_socket_call(
        client, (uint32_t)sockfd, MICROS_VFS_SOCKET_RECV,
        vfs_flags | (max_fds << 16),
        MICROS_GRANT_PERMISSION_WRITE, MICROS_VFS_SOCKET_WIRE_HEADER_SIZE + cap, &res
    );

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        micros_posix_release_client(slot);
        return micros_posix_fail_vfs(err, res.result);
    }
    const struct micros_vfs_socket_wire *wire = (const struct micros_vfs_socket_wire *)client->page;
    const uint8_t *src = client->page + MICROS_VFS_SOCKET_WIRE_HEADER_SIZE;
    size_t copy_len = (size_t)res.count;

    if (copy_len > cap) {
        copy_len = cap;
    }
    size_t off = 0;
    size_t skip = iov_skip;

    for (int i = 0; i < message->msg_iovlen && off < copy_len; ++i) {
        size_t ilen = message->msg_iov[i].iov_len;

        if (skip >= ilen) {
            skip -= ilen;
            continue;
        }
        size_t chunk = ilen - skip;

        if (chunk > copy_len - off) {
            chunk = copy_len - off;
        }
        if (chunk > 0) {
            (void)micros_runtime_memcpy(
                (uint8_t *)message->msg_iov[i].iov_base + skip, src + off, chunk
            );
            off += chunk;
        }
        skip = 0;
    }
    if (message->msg_name != NULL && message->msg_namelen > 0) {
        socklen_t nlen = message->msg_namelen;

        decode_wire_to_sockaddr(&wire->addr, (struct sockaddr *)message->msg_name, &nlen);
        message->msg_namelen = nlen;
    }
    message->msg_flags = 0;
    if ((wire->flags & MICROS_VFS_MSG_TRUNC) != 0) {
        message->msg_flags |= MSG_TRUNC;
    }
    if ((wire->flags & MICROS_VFS_MSG_CTRUNC) != 0) {
        message->msg_flags |= MSG_CTRUNC;
    }
    if (message->msg_control != NULL) {
        if (wire->fd_count > 0) {
            struct cmsghdr *cm = (struct cmsghdr *)message->msg_control;
            size_t data_bytes = (size_t)wire->fd_count * sizeof(int);
            size_t write_len = CMSG_SPACE(data_bytes);

            if (write_len > (size_t)message->msg_controllen) {
                write_len = (size_t)message->msg_controllen;
            }
            (void)micros_runtime_memset(message->msg_control, 0, write_len);
            cm->cmsg_len = (socklen_t)CMSG_LEN(data_bytes);
            cm->cmsg_level = SOL_SOCKET;
            cm->cmsg_type = SCM_RIGHTS;
            unsigned char *p = CMSG_DATA(cm);

            for (uint32_t k = 0; k < wire->fd_count; ++k) {
                int fd_val = (int)wire->fds[k];

                (void)micros_runtime_memcpy(p + k * sizeof(int), &fd_val, sizeof(int));
            }
            message->msg_controllen = (socklen_t)write_len;
        } else {
            message->msg_controllen = 0;
        }
    }
    ssize_t ret = (ssize_t)res.count;
    micros_posix_release_client(slot);
    return ret;
}

ssize_t recvmsg(int sockfd, struct msghdr *message, int flags)
{
    if (sockfd < 0 || sockfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (message == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (message->msg_iovlen < 0 || message->msg_iovlen > IOV_MAX) {
        return micros_posix_set_errno(EINVAL);
    }
    if (message->msg_iovlen > 0 && message->msg_iov == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    size_t total = 0;

    for (int i = 0; i < message->msg_iovlen; ++i) {
        if (message->msg_iov[i].iov_len > 0 && message->msg_iov[i].iov_base == NULL) {
            return micros_posix_set_errno(EFAULT);
        }
        if (message->msg_iov[i].iov_len > (size_t)INT64_MAX - total) {
            return micros_posix_set_errno(EINVAL);
        }
        total += message->msg_iov[i].iov_len;
    }
    if ((flags & MSG_WAITALL) != 0 && (flags & MSG_PEEK) == 0 && total > 0) {
        int stype = 0;
        socklen_t slen = (socklen_t)sizeof(stype);

        if (getsockopt(sockfd, SOL_SOCKET, SO_TYPE, &stype, &slen) == 0 && stype == SOCK_STREAM) {
            size_t got = 0;
            bool got_ctrl = false;
            socklen_t orig_namelen = message->msg_namelen;
            socklen_t orig_ctrllen = message->msg_controllen;
            int acc_flags = 0;

            while (got < total) {
                struct msghdr step = *message;

                step.msg_namelen = orig_namelen;
                if (got_ctrl) {
                    step.msg_control = NULL;
                    step.msg_controllen = 0;
                } else {
                    step.msg_controllen = orig_ctrllen;
                }
                ssize_t n = recvmsg_once(sockfd, &step, flags, total - got, got);

                if (n < 0) {
                    if (got > 0) {
                        break;
                    }
                    return -1;
                }
                if (got == 0) {
                    message->msg_namelen = step.msg_namelen;
                }
                acc_flags |= step.msg_flags;
                if (!got_ctrl && step.msg_controllen > 0) {
                    message->msg_controllen = step.msg_controllen;
                    got_ctrl = true;
                }
                if (n == 0) {
                    break;
                }
                got += (size_t)n;
                if (got_ctrl) {
                    break;
                }
            }
            if (!got_ctrl && message->msg_control != NULL) {
                message->msg_controllen = 0;
            }
            message->msg_flags = acc_flags;
            return (ssize_t)got;
        }
    }
    return recvmsg_once(sockfd, message, flags, total, 0);
}

ssize_t recvfrom(
    int sockfd, void *restrict buffer, size_t length, int flags,
    struct sockaddr *restrict address, socklen_t *restrict address_len
)
{
    if (length > 0 && buffer == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (address != NULL && address_len == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    struct iovec iov = {.iov_base = buffer, .iov_len = length};
    struct msghdr msg = {
        .msg_name = address,
        .msg_namelen = address_len != NULL ? *address_len : 0,
        .msg_iov = &iov,
        .msg_iovlen = 1,
    };
    ssize_t n = recvmsg(sockfd, &msg, flags);

    if (n >= 0 && address_len != NULL) {
        *address_len = msg.msg_namelen;
    }
    return n;
}

ssize_t recv(int sockfd, void *buffer, size_t length, int flags)
{
    return recvfrom(sockfd, buffer, length, flags, NULL, NULL);
}

int shutdown(int sockfd, int how)
{
    if (sockfd < 0 || sockfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (how != SHUT_RD && how != SHUT_WR && how != SHUT_RDWR) {
        return micros_posix_set_errno(EINVAL);
    }
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err = micros_application_socket_call(
        NULL, (uint32_t)sockfd, MICROS_VFS_SOCKET_SHUTDOWN, (uint32_t)how, 0U, 0U, &res
    );

    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

static int sock_getname(
    int sockfd,
    enum micros_vfs_socket_command cmd,
    struct sockaddr *restrict address,
    socklen_t *restrict address_len
)
{
    if (sockfd < 0 || sockfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (address == NULL || address_len == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    int slot = -1;
    struct micros_application_client *client = micros_posix_acquire_client(&slot);

    if (client == NULL) {
        return -1;
    }
    struct micros_application_vfs_result res = {0};
    enum micros_application_client_error err = micros_application_socket_call(
        client, (uint32_t)sockfd, cmd, 0U,
        MICROS_GRANT_PERMISSION_WRITE, sizeof(struct micros_vfs_socket_wire), &res
    );
    if (err == MICROS_APPLICATION_CLIENT_OK && res.result == MICROS_VFS_RESULT_OK) {
        const struct micros_vfs_socket_wire *wire =
            (const struct micros_vfs_socket_wire *)client->page;
        decode_wire_to_sockaddr(&wire->addr, address, address_len);
    }
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int getsockname(int sockfd, struct sockaddr *restrict address, socklen_t *restrict address_len)
{
    return sock_getname(sockfd, MICROS_VFS_SOCKET_GETSOCKNAME, address, address_len);
}

int getpeername(int sockfd, struct sockaddr *restrict address, socklen_t *restrict address_len)
{
    return sock_getname(sockfd, MICROS_VFS_SOCKET_GETPEERNAME, address, address_len);
}

int getsockopt(
    int sockfd, int level, int option_name,
    void *restrict option_value, socklen_t *restrict option_len
)
{
    if (sockfd < 0 || sockfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (option_value == NULL || option_len == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (level < 0 || level > 0xffff || option_name < 0 || option_name > 0xffff) {
        return micros_posix_set_errno(ENOPROTOOPT);
    }
    int slot = -1;
    struct micros_application_client *client = micros_posix_acquire_client(&slot);

    if (client == NULL) {
        return -1;
    }
    struct micros_application_vfs_result res = {0};
    uint32_t arg = ((uint32_t)level << 16) | (uint32_t)option_name;
    enum micros_application_client_error err = micros_application_socket_call(
        client, (uint32_t)sockfd, MICROS_VFS_SOCKET_GETSOCKOPT, arg,
        MICROS_GRANT_PERMISSION_WRITE, sizeof(struct micros_vfs_socket_wire), &res
    );
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        micros_posix_release_client(slot);
        return micros_posix_fail_vfs(err, res.result);
    }
    const struct micros_vfs_socket_wire *wire = (const struct micros_vfs_socket_wire *)client->page;

    if (level == SOL_SOCKET && option_name == SO_LINGER) {
        struct linger lg = {.l_onoff = (int)wire->opt_val[0], .l_linger = (int)wire->opt_val[1]};
        socklen_t copy = *option_len < (socklen_t)sizeof(lg) ? *option_len : (socklen_t)sizeof(lg);

        (void)micros_runtime_memcpy(option_value, &lg, copy);
        *option_len = (socklen_t)sizeof(lg);
    } else if (level == SOL_SOCKET && (option_name == SO_RCVTIMEO || option_name == SO_SNDTIMEO)) {
        struct timeval tv = {
            .tv_sec = (time_t)((uint64_t)wire->opt_val[0] | ((uint64_t)wire->opt_val[1] << 32)),
            .tv_usec = (suseconds_t)((uint64_t)wire->opt_val[2] | ((uint64_t)wire->opt_val[3] << 32)),
        };
        socklen_t copy = *option_len < (socklen_t)sizeof(tv) ? *option_len : (socklen_t)sizeof(tv);

        (void)micros_runtime_memcpy(option_value, &tv, copy);
        *option_len = (socklen_t)sizeof(tv);
    } else if (level == SOL_SOCKET && option_name == SO_PEERCRED) {
        struct ucred uc = {
            .pid = (pid_t)((uint64_t)wire->opt_val[0] | ((uint64_t)wire->opt_val[1] << 32)),
            .uid = wire->opt_val[2],
            .gid = wire->opt_val[3],
        };
        socklen_t copy = *option_len < (socklen_t)sizeof(uc) ? *option_len : (socklen_t)sizeof(uc);

        (void)micros_runtime_memcpy(option_value, &uc, copy);
        *option_len = (socklen_t)sizeof(uc);
    } else {
        int val = (int)wire->opt_val[0];

        if (level == SOL_SOCKET && option_name == SO_ERROR && val < 0) {
            val = micros_posix_errno_from_vfs((enum micros_vfs_result)val);
        }
        socklen_t copy = *option_len < (socklen_t)sizeof(val) ? *option_len : (socklen_t)sizeof(val);

        (void)micros_runtime_memcpy(option_value, &val, copy);
        *option_len = (socklen_t)sizeof(val);
    }
    micros_posix_release_client(slot);
    return 0;
}

int setsockopt(
    int sockfd, int level, int option_name,
    const void *option_value, socklen_t option_len
)
{
    if (sockfd < 0 || sockfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return micros_posix_set_errno(EBADF);
    }
    if (option_value == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (level < 0 || level > 0xffff || option_name < 0 || option_name > 0xffff) {
        return micros_posix_set_errno(ENOPROTOOPT);
    }
    int slot = -1;
    struct micros_application_client *client = micros_posix_acquire_client(&slot);

    if (client == NULL) {
        return -1;
    }
    struct micros_vfs_socket_wire *wire = (struct micros_vfs_socket_wire *)client->page;

    (void)micros_runtime_memset(wire, 0, sizeof(*wire));
    if (level == SOL_SOCKET && option_name == SO_LINGER) {
        struct linger lg;

        if ((size_t)option_len < sizeof(lg)) {
            micros_posix_release_client(slot);
            return micros_posix_set_errno(EINVAL);
        }
        (void)micros_runtime_memcpy(&lg, option_value, sizeof(lg));
        wire->opt_val[0] = (uint32_t)lg.l_onoff;
        wire->opt_val[1] = (uint32_t)lg.l_linger;
    } else if (level == SOL_SOCKET && (option_name == SO_RCVTIMEO || option_name == SO_SNDTIMEO)) {
        struct timeval tv;

        if ((size_t)option_len < sizeof(tv)) {
            micros_posix_release_client(slot);
            return micros_posix_set_errno(EINVAL);
        }
        (void)micros_runtime_memcpy(&tv, option_value, sizeof(tv));
        if (tv.tv_sec < 0 || tv.tv_usec < 0 || tv.tv_usec >= 1000000L) {
            micros_posix_release_client(slot);
            return micros_posix_set_errno(EDOM);
        }
        uint64_t sec = (uint64_t)tv.tv_sec;
        uint64_t usec = (uint64_t)tv.tv_usec;

        wire->opt_val[0] = (uint32_t)sec;
        wire->opt_val[1] = (uint32_t)(sec >> 32);
        wire->opt_val[2] = (uint32_t)usec;
        wire->opt_val[3] = (uint32_t)(usec >> 32);
    } else {
        int val = 0;

        if ((size_t)option_len < sizeof(val)) {
            micros_posix_release_client(slot);
            return micros_posix_set_errno(EINVAL);
        }
        (void)micros_runtime_memcpy(&val, option_value, sizeof(val));
        wire->opt_val[0] = (uint32_t)val;
        wire->data_len = 4U;
    }
    struct micros_application_vfs_result res = {0};
    uint32_t arg = ((uint32_t)level << 16) | (uint32_t)option_name;
    enum micros_application_client_error err = micros_application_socket_call(
        client, (uint32_t)sockfd, MICROS_VFS_SOCKET_SETSOCKOPT, arg,
        MICROS_GRANT_PERMISSION_READ, sizeof(*wire), &res
    );
    micros_posix_release_client(slot);
    if (err != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK) {
        return micros_posix_fail_vfs(err, res.result);
    }
    return 0;
}

int sockatmark(int s)
{
    int stype = 0;
    socklen_t slen = (socklen_t)sizeof(stype);

    if (getsockopt(s, SOL_SOCKET, SO_TYPE, &stype, &slen) != 0) {
        return -1;
    }
    return 0;
}

ssize_t readv(int fd, const struct iovec *iov, int iovcnt)
{
    uint8_t small_buf[256];

    if (iovcnt <= 0 || iovcnt > IOV_MAX) {
        return micros_posix_set_errno(EINVAL);
    }
    if (iov == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    size_t total_req = 0;

    for (int i = 0; i < iovcnt; ++i) {
        if (iov[i].iov_len > 0 && iov[i].iov_base == NULL) {
            return micros_posix_set_errno(EFAULT);
        }
        if (iov[i].iov_len > (size_t)INT64_MAX - total_req) {
            return micros_posix_set_errno(EINVAL);
        }
        total_req += iov[i].iov_len;
    }
    if (total_req == 0) {
        return 0;
    }
    if (iovcnt == 1) {
        return read(fd, iov[0].iov_base, iov[0].iov_len);
    }
    size_t chunk = total_req > MICROS_VFS_TRANSFER_MAX ? MICROS_VFS_TRANSFER_MAX : total_req;
    uint8_t *buf = chunk <= sizeof(small_buf) ? small_buf : (uint8_t *)malloc(chunk);

    if (buf == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    ssize_t n = read(fd, buf, chunk);

    if (n > 0) {
        size_t copied = 0;
        size_t to_scatter = (size_t)n;

        for (int i = 0; i < iovcnt && copied < to_scatter; ++i) {
            size_t take = iov[i].iov_len;

            if (take > to_scatter - copied) {
                take = to_scatter - copied;
            }
            if (take > 0) {
                (void)micros_runtime_memcpy(iov[i].iov_base, buf + copied, take);
                copied += take;
            }
        }
    }
    if (buf != small_buf) {
        free(buf);
    }
    return n;
}

ssize_t writev(int fd, const struct iovec *iov, int iovcnt)
{
    uint8_t small_buf[256];

    if (iovcnt <= 0 || iovcnt > IOV_MAX) {
        return micros_posix_set_errno(EINVAL);
    }
    if (iov == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    size_t total_req = 0;

    for (int i = 0; i < iovcnt; ++i) {
        if (iov[i].iov_len > 0 && iov[i].iov_base == NULL) {
            return micros_posix_set_errno(EFAULT);
        }
        if (iov[i].iov_len > (size_t)INT64_MAX - total_req) {
            return micros_posix_set_errno(EINVAL);
        }
        total_req += iov[i].iov_len;
    }
    if (total_req == 0) {
        return 0;
    }
    if (iovcnt == 1) {
        return write(fd, iov[0].iov_base, iov[0].iov_len);
    }
    size_t chunk_cap = total_req > MICROS_VFS_TRANSFER_MAX ? MICROS_VFS_TRANSFER_MAX : total_req;
    uint8_t *buf = chunk_cap <= sizeof(small_buf) ? small_buf : (uint8_t *)malloc(chunk_cap);

    if (buf == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    ssize_t total_written = 0;
    int idx = 0;
    size_t elem_off = 0;

    while (idx < iovcnt) {
        size_t gathered = 0;

        while (idx < iovcnt && gathered < chunk_cap) {
            size_t avail = iov[idx].iov_len - elem_off;

            if (avail == 0) {
                ++idx;
                elem_off = 0;
                continue;
            }
            size_t take = avail > (chunk_cap - gathered) ? (chunk_cap - gathered) : avail;

            (void)micros_runtime_memcpy(
                buf + gathered, (const uint8_t *)iov[idx].iov_base + elem_off, take
            );
            gathered += take;
            elem_off += take;
            if (elem_off == iov[idx].iov_len) {
                ++idx;
                elem_off = 0;
            }
        }
        if (gathered == 0) {
            break;
        }
        ssize_t n = micros_posix_write_chunk(fd, buf, gathered, total_written == 0);

        if (n < 0) {
            if (buf != small_buf) {
                free(buf);
            }
            return total_written > 0 ? total_written : -1;
        }
        total_written += n;
        if ((size_t)n < gathered) {
            break;
        }
    }
    if (buf != small_buf) {
        free(buf);
    }
    return total_written;
}

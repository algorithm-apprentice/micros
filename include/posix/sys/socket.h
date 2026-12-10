#ifndef _MICROS_POSIX_SYS_SOCKET_H
#define _MICROS_POSIX_SYS_SOCKET_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/uio.h>

typedef uint32_t socklen_t;
typedef uint16_t sa_family_t;

struct sockaddr {
    sa_family_t sa_family;
    char sa_data[14];
};

struct sockaddr_storage {
    sa_family_t ss_family;
    char __ss_pad1[6];
    uint64_t __ss_align;
    char __ss_pad2[112];
};

struct msghdr {
    void *msg_name;
    socklen_t msg_namelen;
    struct iovec *msg_iov;
    int msg_iovlen;
    void *msg_control;
    socklen_t msg_controllen;
    int msg_flags;
};

struct cmsghdr {
    socklen_t cmsg_len;
    int cmsg_level;
    int cmsg_type;
};

struct linger {
    int l_onoff;
    int l_linger;
};

struct ucred {
    pid_t pid;
    uid_t uid;
    gid_t gid;
};

#define CMSG_ALIGN(len) (((size_t)(len) + sizeof(size_t) - 1U) & ~(sizeof(size_t) - 1U))
#define CMSG_SPACE(len) (CMSG_ALIGN(sizeof(struct cmsghdr)) + CMSG_ALIGN(len))
#define CMSG_LEN(len) (CMSG_ALIGN(sizeof(struct cmsghdr)) + (size_t)(len))
#define CMSG_DATA(cmsg) ((unsigned char *)(cmsg) + CMSG_ALIGN(sizeof(struct cmsghdr)))

static inline struct cmsghdr *__micros_cmsg_firsthdr(const struct msghdr *mhdr)
{
    if (mhdr == NULL || mhdr->msg_control == NULL
        || (size_t)mhdr->msg_controllen < sizeof(struct cmsghdr)) {
        return NULL;
    }
    return (struct cmsghdr *)mhdr->msg_control;
}

static inline struct cmsghdr *__micros_cmsg_nxthdr(
    const struct msghdr *mhdr, const struct cmsghdr *cmsg
)
{
    if (mhdr == NULL || mhdr->msg_control == NULL || cmsg == NULL) {
        return NULL;
    }
    if ((size_t)cmsg->cmsg_len < sizeof(struct cmsghdr)) {
        return NULL;
    }
    const unsigned char *base = (const unsigned char *)mhdr->msg_control;
    const unsigned char *end = base + (size_t)mhdr->msg_controllen;
    const unsigned char *cur = (const unsigned char *)cmsg;
    size_t step = CMSG_ALIGN(cmsg->cmsg_len);

    if (cur < base || cur >= end || step > (size_t)(end - cur)) {
        return NULL;
    }
    const unsigned char *next = cur + step;

    if ((size_t)(end - next) < sizeof(struct cmsghdr)) {
        return NULL;
    }
    return (struct cmsghdr *)(uintptr_t)next;
}

#define CMSG_FIRSTHDR(mhdr) __micros_cmsg_firsthdr(mhdr)
#define CMSG_NXTHDR(mhdr, cmsg) __micros_cmsg_nxthdr((mhdr), (cmsg))

#define SCM_RIGHTS 1

#define AF_UNSPEC 0
#define AF_UNIX 1
#define AF_LOCAL AF_UNIX
#define AF_INET 2
#define AF_INET6 10

#define PF_UNSPEC AF_UNSPEC
#define PF_UNIX AF_UNIX
#define PF_LOCAL AF_LOCAL
#define PF_INET AF_INET
#define PF_INET6 AF_INET6

#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_RAW 3
#define SOCK_SEQPACKET 5

#define SOCK_NONBLOCK 0x0800
#define SOCK_CLOFORK 0x40000
#define SOCK_CLOEXEC 0x80000

#define SOL_SOCKET 1

#define SO_REUSEADDR 2
#define SO_TYPE 3
#define SO_ERROR 4
#define SO_BROADCAST 6
#define SO_SNDBUF 7
#define SO_RCVBUF 8
#define SO_KEEPALIVE 9
#define SO_LINGER 13
#define SO_PEERCRED 17
#define SO_RCVTIMEO 20
#define SO_SNDTIMEO 21
#define SO_ACCEPTCONN 30
#define SO_PROTOCOL 38
#define SO_DOMAIN 39

#define MSG_OOB 0x0001
#define MSG_PEEK 0x0002
#define MSG_CTRUNC 0x0008
#define MSG_TRUNC 0x0020
#define MSG_DONTWAIT 0x0040
#define MSG_EOR 0x0080
#define MSG_WAITALL 0x0100
#define MSG_CMSG_CLOEXEC 0x0400
#define MSG_CMSG_CLOFORK 0x0800
#define MSG_NOSIGNAL 0x4000

#define SHUT_RD 0
#define SHUT_WR 1
#define SHUT_RDWR 2

#define SOMAXCONN 8

int socket(int domain, int type, int protocol);
int socketpair(int domain, int type, int protocol, int socket_vector[2]);
int bind(int socket, const struct sockaddr *address, socklen_t address_len);
int listen(int socket, int backlog);
int accept(int socket, struct sockaddr *restrict address, socklen_t *restrict address_len);
int accept4(int socket, struct sockaddr *restrict address, socklen_t *restrict address_len, int flags);
int connect(int socket, const struct sockaddr *address, socklen_t address_len);
ssize_t send(int socket, const void *buffer, size_t length, int flags);
ssize_t sendto(
    int socket, const void *message, size_t length, int flags,
    const struct sockaddr *dest_addr, socklen_t dest_len
);
ssize_t sendmsg(int socket, const struct msghdr *message, int flags);
ssize_t recv(int socket, void *buffer, size_t length, int flags);
ssize_t recvfrom(
    int socket, void *restrict buffer, size_t length, int flags,
    struct sockaddr *restrict address, socklen_t *restrict address_len
);
ssize_t recvmsg(int socket, struct msghdr *message, int flags);
int shutdown(int socket, int how);
int getsockname(int socket, struct sockaddr *restrict address, socklen_t *restrict address_len);
int getpeername(int socket, struct sockaddr *restrict address, socklen_t *restrict address_len);
int getsockopt(
    int socket, int level, int option_name,
    void *restrict option_value, socklen_t *restrict option_len
);
int setsockopt(
    int socket, int level, int option_name,
    const void *option_value, socklen_t option_len
);
int sockatmark(int s);

#endif

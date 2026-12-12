#ifndef MICROS_USER_POSIX_SSH_SFTP_H
#define MICROS_USER_POSIX_SSH_SFTP_H

#include "user/posix_ssh/ssh_proto.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    SFTP_VERSION = 3,

    SSH_FXP_INIT = 1,
    SSH_FXP_VERSION = 2,
    SSH_FXP_OPEN = 3,
    SSH_FXP_CLOSE = 4,
    SSH_FXP_READ = 5,
    SSH_FXP_WRITE = 6,
    SSH_FXP_LSTAT = 7,
    SSH_FXP_FSTAT = 8,
    SSH_FXP_SETSTAT = 9,
    SSH_FXP_FSETSTAT = 10,
    SSH_FXP_OPENDIR = 11,
    SSH_FXP_READDIR = 12,
    SSH_FXP_REMOVE = 13,
    SSH_FXP_MKDIR = 14,
    SSH_FXP_RMDIR = 15,
    SSH_FXP_REALPATH = 16,
    SSH_FXP_STAT = 17,
    SSH_FXP_RENAME = 18,
    SSH_FXP_READLINK = 19,
    SSH_FXP_SYMLINK = 20,

    SSH_FXP_STATUS = 101,
    SSH_FXP_HANDLE = 102,
    SSH_FXP_DATA = 103,
    SSH_FXP_NAME = 104,
    SSH_FXP_ATTRS = 105,

    SSH_FILEXFER_ATTR_SIZE = 0x00000001U,
    SSH_FILEXFER_ATTR_UIDGID = 0x00000002U,
    SSH_FILEXFER_ATTR_PERMISSIONS = 0x00000004U,
    SSH_FILEXFER_ATTR_ACMODTIME = 0x00000008U,

    SSH_FXF_READ = 0x00000001U,
    SSH_FXF_WRITE = 0x00000002U,
    SSH_FXF_APPEND = 0x00000004U,
    SSH_FXF_CREAT = 0x00000008U,
    SSH_FXF_TRUNC = 0x00000010U,
    SSH_FXF_EXCL = 0x00000020U,

    SSH_FX_OK = 0,
    SSH_FX_EOF = 1,
    SSH_FX_NO_SUCH_FILE = 2,
    SSH_FX_PERMISSION_DENIED = 3,
    SSH_FX_FAILURE = 4,
    SSH_FX_BAD_MESSAGE = 5,
    SSH_FX_OP_UNSUPPORTED = 8,

    SFTP_MAX_PACKET = 65536,
    SFTP_SERVER_MAX_IO = 32768,
    SFTP_CLIENT_CHUNK = 16384,
    SFTP_MAX_HANDLES = 32,
};

#define SSH_FILEXFER_ATTR_EXTENDED UINT32_C(0x80000000)

struct sftp_attrs {
    uint32_t flags;
    uint64_t size;
    uint32_t uid;
    uint32_t gid;
    uint32_t perm;
    uint32_t atime;
    uint32_t mtime;
};

/* Shared SSH-2 client connection options (used by ssh, sftp, and scp) */
enum {
    SSH_STRICT_NO = 0,
    SSH_STRICT_ACCEPT_NEW = 1,
    SSH_STRICT_YES = 2,
};

struct ssh_client_opts {
    uint32_t port;
    uint32_t timeout_s;
    int family;
    int strict_mode;
    bool allow_password;
    bool batch_mode;
    bool quiet;
    bool verbose;
    const char *opt_user;
    const char *keyfile;
    const char *kh_path;
};

void ssh_client_opts_init(struct ssh_client_opts *o);
bool ssh_client_parse_opt_o(const char *prog, const char *opt, struct ssh_client_opts *o);
bool ssh_client_connect_and_auth(
    const char *prog,
    const struct ssh_client_opts *o,
    const char *user_host,
    struct ssh_conn **conn_out,
    int *sock_out
);

/* SFTP wire encoding helpers */
void sftp_put_u64(struct ssh_buf *b, uint64_t v);
bool sftp_get_u64(struct ssh_buf *b, uint64_t *out);
void sftp_encode_attrs(struct ssh_buf *b, const struct sftp_attrs *a);
bool sftp_decode_attrs(struct ssh_buf *b, struct sftp_attrs *a);
bool sftp_remote_name_is_safe(const char *name);

/* Server entry point (called inside privilege-dropped sshd child) */
int ssh_sftp_server_run(int in_fd, int out_fd);

/* Multi-call client entry points */
int ssh_cmd_sftp(int argc, char **argv);
int ssh_cmd_scp(int argc, char **argv);

#endif

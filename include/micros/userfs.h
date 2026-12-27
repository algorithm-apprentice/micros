#ifndef MICROS_USERFS_H
#define MICROS_USERFS_H

#include <stddef.h>
#include <stdint.h>

/*
 * Acyclic VFS <-> User-Space Filesystem Server Bridge ABI (Milestone 24.3, ADR-0273).
 * Dynamic RS-supervised FS daemons (/sbin/iso9660d, /sbin/memfsd, /sbin/ext2fsd)
 * open root-only /proc/fs_driver, register (fs_type, tag), poll for parked client
 * requests, and write responses back without VFS ever blocking on a dynamic server.
 */

#define USERFS_DRIVER_PROC_PATH "/proc/fs_driver"

#define ISO9660_SOCKET_PATH "/var/run/iso9660.sock"
#define MEMFS_SOCKET_PATH   "/var/run/memfs.sock"
#define EXT2FS_SOCKET_PATH  "/var/run/ext2fs.sock"
#define VFAT_SOCKET_PATH    "/var/run/vfat.sock"
#define P9FS_SOCKET_PATH    "/var/run/p9fs.sock"

enum {
    USERFS_PROTO_MAGIC = 0x55465331U, /* 'UFS1' */
    USERFS_PROTO_VERSION = 1U,
    USERFS_SLOT_MAX = 6U,
    USERFS_SLOT_INFLIGHT_MAX = 4U,
    USERFS_SLOT_QUEUE_MAX = 8U,
    USERFS_TXN_POOL_CAP = 24U,
    USERFS_TXN_NONE = 0xffffU,
    USERFS_TYPE_MAX = 16U,
    USERFS_TAG_MAX = 32U,
    USERFS_PATH_MAX = 264U,
    USERFS_DATA_MAX = 2048U,
    USERFS_DIRENT_NAME_MAX = 256U,
    USERFS_DIRENT_SIZE = 280U,
};

enum userfs_op {
    USERFS_OP_NONE = 0U,
    /* Driver -> VFS control ops written to /proc/fs_driver */
    USERFS_DRV_OP_REGISTER = 1U,
    USERFS_DRV_OP_DETACH_LU = 2U,

    /* VFS -> Driver filesystem ops read from /proc/fs_driver & answered via write */
    USERFS_OP_STAT = 10U,      /* path, flags(bit0=nofollow) -> stat fields */
    USERFS_OP_OPEN = 11U,      /* path, open_flags, mode, uid, gid -> node_id + stat */
    USERFS_OP_READ = 12U,      /* node_id, offset, length -> data[0..length] */
    USERFS_OP_WRITE = 13U,     /* node_id, offset, length, data -> length, size */
    USERFS_OP_GETDENTS = 14U,  /* node_id, offset(cursor), length -> packed userfs_dirent[] + next_cursor */
    USERFS_OP_MKDIR = 15U,     /* path, mode, uid, gid -> node_id + stat */
    USERFS_OP_UNLINK = 16U,    /* path -> status */
    USERFS_OP_RMDIR = 17U,     /* path -> status */
    USERFS_OP_RENAME = 18U,    /* path=old, path2=new -> status */
    USERFS_OP_SYMLINK = 19U,   /* path=link_path, path2=target, uid, gid -> node_id + stat */
    USERFS_OP_READLINK = 20U,  /* path -> data[0..length] */
    USERFS_OP_LINK = 21U,      /* path=target_path, path2=link_path -> status */
    USERFS_OP_TRUNCATE = 22U,  /* node_id (if !=0) or path, offset=new_size -> node_id, size */
    USERFS_OP_SETATTR = 23U,   /* node_id (if !=0) or path, flags=mask, mode, uid, gid, atime, mtime -> stat */
    USERFS_OP_STATVFS = 24U,   /* -> statvfs fields */
    USERFS_OP_FSYNC = 25U,     /* node_id -> status */
    USERFS_OP_FSTAT = 26U,     /* node_id -> stat fields */
    USERFS_OP_MKFIFO = 27U,    /* path, mode, uid, gid -> node_id + stat */
};

/* Standard negative errno status codes in struct userfs_resp.status */
enum userfs_status {
    USERFS_OK = 0,
    USERFS_ERR_PERM = -1,       /* EPERM */
    USERFS_ERR_NOENT = -2,      /* ENOENT */
    USERFS_ERR_IO = -5,         /* EIO */
    USERFS_ERR_ACCESS = -13,    /* EACCES */
    USERFS_ERR_EXIST = -17,     /* EEXIST */
    USERFS_ERR_XDEV = -18,      /* EXDEV */
    USERFS_ERR_NOTDIR = -20,    /* ENOTDIR */
    USERFS_ERR_ISDIR = -21,     /* EISDIR */
    USERFS_ERR_INVAL = -22,     /* EINVAL */
    USERFS_ERR_NOSPC = -28,     /* ENOSPC */
    USERFS_ERR_ROFS = -30,      /* EROFS */
    USERFS_ERR_RANGE = -34,     /* ERANGE / ENAMETOOLONG */
    USERFS_ERR_NOTEMPTY = -39,  /* ENOTEMPTY */
    USERFS_ERR_LOOP = -40,      /* ELOOP */
    USERFS_ERR_NOSYS = -38,     /* ENOSYS */
};

/* Flags in userfs_req.flags / userfs_resp.flags */
#define USERFS_FLAG_NOFOLLOW  UINT32_C(0x00000001)
#define USERFS_FLAG_READONLY  UINT32_C(0x00000002)
#define USERFS_FLAG_CREATED   UINT32_C(0x00000004)

/* Open flags in userfs_req.open_flags (must match VFS_OPEN_* in micros/vfs.h) */
#define USERFS_OPEN_READ      UINT32_C(0x00000001)
#define USERFS_OPEN_WRITE     UINT32_C(0x00000002)
#define USERFS_OPEN_CREATE    UINT32_C(0x00000004)
#define USERFS_OPEN_EXCLUSIVE UINT32_C(0x00000008)
#define USERFS_OPEN_DIRECTORY UINT32_C(0x00000010)
#define USERFS_OPEN_TRUNC     UINT32_C(0x00000040)

/* Setattr mask bits in userfs_req.flags (strictly disjoint from USERFS_FLAG_*) */
#define USERFS_SETATTR_MODE   UINT32_C(0x00000100)
#define USERFS_SETATTR_UID    UINT32_C(0x00000200)
#define USERFS_SETATTR_GID    UINT32_C(0x00000400)
#define USERFS_SETATTR_ATIME  UINT32_C(0x00000800)
#define USERFS_SETATTR_MTIME  UINT32_C(0x00001000)

_Static_assert(
    ((USERFS_FLAG_NOFOLLOW | USERFS_FLAG_READONLY | USERFS_FLAG_CREATED)
     & (USERFS_SETATTR_MODE | USERFS_SETATTR_UID | USERFS_SETATTR_GID
        | USERFS_SETATTR_ATIME | USERFS_SETATTR_MTIME)) == 0U,
    "USERFS_FLAG_* and USERFS_SETATTR_* must not overlap"
);

struct userfs_dirent {
    uint64_t node_id;
    uint32_t mode;
    uint32_t name_len;
    uint32_t next_cursor;
    char name[USERFS_DIRENT_NAME_MAX];
};

_Static_assert(sizeof(struct userfs_dirent) == USERFS_DIRENT_SIZE, "userfs_dirent is 280 B");

struct userfs_req {
    uint32_t magic;
    uint32_t version;
    uint32_t req_id;
    uint32_t op;
    uint32_t flags;
    uint32_t open_flags;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t length;
    uint64_t node_id;
    uint64_t offset;
    int64_t atime_sec;
    int64_t mtime_sec;
    char path[USERFS_PATH_MAX];
    char path2[USERFS_PATH_MAX];
    uint8_t data[USERFS_DATA_MAX];
};

struct userfs_resp {
    uint32_t magic;
    uint32_t version;
    uint32_t req_id;
    uint32_t op;
    int32_t status;
    uint32_t flags; /* e.g., USERFS_FLAG_READONLY on REGISTER */
    uint64_t node_id;
    uint64_t size;
    uint32_t mode;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    uint32_t length;
    uint32_t next_cursor;
    int64_t atime_sec;
    int64_t mtime_sec;
    int64_t ctime_sec;
    /* STATVFS fields */
    uint64_t f_bsize;
    uint64_t f_blocks;
    uint64_t f_bfree;
    uint64_t f_bavail;
    uint64_t f_files;
    uint64_t f_ffree;
    uint32_t f_namemax;
    uint32_t max_inflight; /* REGISTER: optional dispatch window [0->1, 1..USERFS_SLOT_INFLIGHT_MAX] */
    /* REGISTER fields */
    char fs_type[USERFS_TYPE_MAX];
    char tag[USERFS_TAG_MAX];
    /* Payload bytes for READ, GETDENTS, READLINK */
    uint8_t data[USERFS_DATA_MAX];
};

_Static_assert(sizeof(struct userfs_req) <= 3072U, "userfs_req fits in VFS client_page (4096 B)");
_Static_assert(sizeof(struct userfs_resp) <= 3072U, "userfs_resp fits in VFS client_page (4096 B)");

/* Control socket stats protocol shared by iso9660d, memfsd, ext2fsd */
enum {
    USERFS_SOCK_OP_STATS = 1U,
};

struct userfs_sock_req {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    uint32_t flags;
};

struct userfs_sock_resp {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    int32_t status;
    uint32_t fs_ops;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
    uint32_t flags;
    char fs_type[USERFS_TYPE_MAX];
    char tag[USERFS_TAG_MAX];
};

/* SEF Live Update header for stateless/disk-backed FS daemons (iso9660d, ext2fsd) */
enum {
    USERFS_LU_MAGIC = 0x55464c55U, /* 'UFLU' */
    USERFS_LU_VERSION = 1U,
};

struct userfs_lu_state {
    uint32_t magic;
    uint32_t version;
    uint32_t fs_ops;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
    uint32_t batch_max;
};

#endif

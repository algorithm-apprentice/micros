#ifndef MICROS_P9_WIRE_H
#define MICROS_P9_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    MICROS_P9_HEADER_SIZE = 7,
    MICROS_P9_QID_SIZE = 13,
    MICROS_P9_MAX_WELEM = 16,
    MICROS_P9_NOTAG = 0xffff,
};

#define MICROS_P9_NOFID UINT32_C(0xffffffff)

enum micros_p9_opcode {
    MICROS_P9_TLERROR = 6,
    MICROS_P9_RLERROR = 7,
    MICROS_P9_TSTATFS = 8,
    MICROS_P9_RSTATFS = 9,
    MICROS_P9_TLOPEN = 12,
    MICROS_P9_RLOPEN = 13,
    MICROS_P9_TLCREATE = 14,
    MICROS_P9_RLCREATE = 15,
    MICROS_P9_TSYMLINK = 16,
    MICROS_P9_RSYMLINK = 17,
    MICROS_P9_TREADLINK = 22,
    MICROS_P9_RREADLINK = 23,
    MICROS_P9_TGETATTR = 24,
    MICROS_P9_RGETATTR = 25,
    MICROS_P9_TSETATTR = 26,
    MICROS_P9_RSETATTR = 27,
    MICROS_P9_TREADDIR = 40,
    MICROS_P9_RREADDIR = 41,
    MICROS_P9_TFSYNC = 50,
    MICROS_P9_RFSYNC = 51,
    MICROS_P9_TLINK = 70,
    MICROS_P9_RLINK = 71,
    MICROS_P9_TMKDIR = 72,
    MICROS_P9_RMKDIR = 73,
    MICROS_P9_TRENAMEAT = 74,
    MICROS_P9_RRENAMEAT = 75,
    MICROS_P9_TUNLINKAT = 76,
    MICROS_P9_RUNLINKAT = 77,
    MICROS_P9_TVERSION = 100,
    MICROS_P9_RVERSION = 101,
    MICROS_P9_TATTACH = 104,
    MICROS_P9_RATTACH = 105,
    MICROS_P9_TWALK = 110,
    MICROS_P9_RWALK = 111,
    MICROS_P9_TREAD = 116,
    MICROS_P9_RREAD = 117,
    MICROS_P9_TWRITE = 118,
    MICROS_P9_RWRITE = 119,
    MICROS_P9_TCLUNK = 120,
    MICROS_P9_RCLUNK = 121,
};

#define MICROS_P9_QTDIR UINT8_C(0x80)
#define MICROS_P9_QTSYMLINK UINT8_C(0x02)
#define MICROS_P9_QTFILE UINT8_C(0x00)

/* 9P2000.L Linux O_* open flags (wire constants, independent of micros VFS flags) */
#define MICROS_P9_O_RDONLY UINT32_C(00000000)
#define MICROS_P9_O_WRONLY UINT32_C(00000001)
#define MICROS_P9_O_RDWR UINT32_C(00000002)
#define MICROS_P9_O_DIRECTORY UINT32_C(00200000)

/* 9P2000.L Tgetattr request_mask bits */
#define MICROS_P9_GETATTR_MODE UINT64_C(0x00000001)
#define MICROS_P9_GETATTR_NLINK UINT64_C(0x00000002)
#define MICROS_P9_GETATTR_UID UINT64_C(0x00000004)
#define MICROS_P9_GETATTR_GID UINT64_C(0x00000008)
#define MICROS_P9_GETATTR_RDEV UINT64_C(0x00000010)
#define MICROS_P9_GETATTR_ATIME UINT64_C(0x00000020)
#define MICROS_P9_GETATTR_MTIME UINT64_C(0x00000040)
#define MICROS_P9_GETATTR_CTIME UINT64_C(0x00000080)
#define MICROS_P9_GETATTR_INO UINT64_C(0x00000100)
#define MICROS_P9_GETATTR_SIZE UINT64_C(0x00000200)
#define MICROS_P9_GETATTR_BLOCKS UINT64_C(0x00000400)
#define MICROS_P9_GETATTR_BASIC UINT64_C(0x000007ff)

/* 9P2000.L Tsetattr valid bits */
#define MICROS_P9_SETATTR_MODE UINT32_C(0x00000001)
#define MICROS_P9_SETATTR_UID UINT32_C(0x00000002)
#define MICROS_P9_SETATTR_GID UINT32_C(0x00000004)
#define MICROS_P9_SETATTR_SIZE UINT32_C(0x00000008)
#define MICROS_P9_SETATTR_ATIME UINT32_C(0x00000010)
#define MICROS_P9_SETATTR_MTIME UINT32_C(0x00000020)
#define MICROS_P9_SETATTR_CTIME UINT32_C(0x00000040)
#define MICROS_P9_SETATTR_ATIME_SET UINT32_C(0x00000080)
#define MICROS_P9_SETATTR_MTIME_SET UINT32_C(0x00000100)

/* 9P2000.L Tunlinkat flags */
#define MICROS_P9_AT_REMOVEDIR UINT32_C(0x200)

/* 9P2000.L Rreaddir entry d_type values */
enum {
    MICROS_P9_DT_UNKNOWN = 0,
    MICROS_P9_DT_FIFO = 1,
    MICROS_P9_DT_CHR = 2,
    MICROS_P9_DT_DIR = 4,
    MICROS_P9_DT_BLK = 6,
    MICROS_P9_DT_REG = 8,
    MICROS_P9_DT_LNK = 10,
    MICROS_P9_DT_SOCK = 12,
};

/* Common Linux errno values returned in Rlerror */
enum {
    MICROS_P9_EPERM = 1,
    MICROS_P9_ENOENT = 2,
    MICROS_P9_EIO = 5,
    MICROS_P9_EBADF = 9,
    MICROS_P9_ENOMEM = 12,
    MICROS_P9_EACCES = 13,
    MICROS_P9_EBUSY = 16,
    MICROS_P9_EEXIST = 17,
    MICROS_P9_EXDEV = 18,
    MICROS_P9_ENODEV = 19,
    MICROS_P9_ENOTDIR = 20,
    MICROS_P9_EISDIR = 21,
    MICROS_P9_EINVAL = 22,
    MICROS_P9_ENOSPC = 28,
    MICROS_P9_EROFS = 30,
    MICROS_P9_EMLINK = 31,
    MICROS_P9_ERANGE = 34,
    MICROS_P9_ENAMETOOLONG = 36,
    MICROS_P9_ENOTEMPTY = 39,
    MICROS_P9_ELOOP = 40,
    MICROS_P9_EOPNOTSUPP = 95,
    MICROS_P9_ESTALE = 116,
};

enum micros_p9_decode_status {
    MICROS_P9_DECODE_OK = 0,
    MICROS_P9_DECODE_RLERROR = 1,
    MICROS_P9_DECODE_MALFORMED = 2,
};

struct micros_p9_qid {
    uint8_t type;
    uint32_t version;
    uint64_t path;
};

struct micros_p9_getattr {
    uint64_t valid;
    struct micros_p9_qid qid;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint64_t nlink;
    uint64_t rdev;
    uint64_t size;
    uint64_t blksize;
    uint64_t blocks;
    uint64_t atime_sec;
    uint64_t atime_nsec;
    uint64_t mtime_sec;
    uint64_t mtime_nsec;
    uint64_t ctime_sec;
    uint64_t ctime_nsec;
};

struct micros_p9_setattr {
    uint32_t valid;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint64_t size;
    uint64_t atime_sec;
    uint64_t atime_nsec;
    uint64_t mtime_sec;
    uint64_t mtime_nsec;
};

struct micros_p9_statfs {
    uint32_t type;
    uint32_t bsize;
    uint64_t blocks;
    uint64_t bfree;
    uint64_t bavail;
    uint64_t files;
    uint64_t ffree;
    uint64_t fsid;
    uint32_t namelen;
};

struct micros_p9_dirent_view {
    struct micros_p9_qid qid;
    uint64_t offset;
    uint8_t type;
    const uint8_t *name;
    uint16_t name_len;
};

struct micros_p9_str_slice {
    const uint8_t *data;
    uint16_t len;
};

/* Request encoders: return encoded length in bytes, or 0 on overflow/invalid input. */
uint32_t micros_p9_encode_tversion(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t msize, const char *version
);
uint32_t micros_p9_encode_tattach(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t afid,
    const char *uname, const char *aname, uint32_t n_uname
);
uint32_t micros_p9_encode_twalk(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t newfid,
    const struct micros_p9_str_slice *names, uint16_t nwname
);
uint32_t micros_p9_encode_tlopen(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t flags
);
uint32_t micros_p9_encode_tlcreate(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid,
    const uint8_t *name, uint16_t name_len, uint32_t flags, uint32_t mode, uint32_t gid
);
uint32_t micros_p9_encode_tmkdir(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dfid,
    const uint8_t *name, uint16_t name_len, uint32_t mode, uint32_t gid
);
uint32_t micros_p9_encode_tsymlink(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dfid,
    const uint8_t *name, uint16_t name_len,
    const uint8_t *target, uint16_t target_len, uint32_t gid
);
uint32_t micros_p9_encode_treadlink(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid
);
uint32_t micros_p9_encode_tlink(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dfid, uint32_t fid,
    const uint8_t *name, uint16_t name_len
);
uint32_t micros_p9_encode_tgetattr(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t request_mask
);
uint32_t micros_p9_encode_tsetattr(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid,
    const struct micros_p9_setattr *attr
);
uint32_t micros_p9_encode_tstatfs(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid
);
uint32_t micros_p9_encode_tread(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t offset, uint32_t count
);
uint32_t micros_p9_encode_twrite(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t offset,
    const uint8_t *data, uint32_t count
);
uint32_t micros_p9_encode_treaddir(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t offset, uint32_t count
);
uint32_t micros_p9_encode_tfsync(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t datasync
);
uint32_t micros_p9_encode_tunlinkat(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dirfd,
    const uint8_t *name, uint16_t name_len, uint32_t flags
);
uint32_t micros_p9_encode_trenameat(
    uint8_t *buf, uint32_t cap, uint16_t tag,
    uint32_t olddirfid, const uint8_t *oldname, uint16_t oldname_len,
    uint32_t newdirfid, const uint8_t *newname, uint16_t newname_len
);
uint32_t micros_p9_encode_tclunk(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid
);

/* Reply decoders: check framing, tag, Rlerror, and exact payload bounds. */
enum micros_p9_decode_status micros_p9_decode_rversion(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    uint32_t *msize_out, const uint8_t **version_out, uint16_t *version_len_out,
    uint32_t *ecode_out
);
enum micros_p9_decode_status micros_p9_decode_rqid(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    struct micros_p9_qid *qid_out, uint32_t *ecode_out
);
enum micros_p9_decode_status micros_p9_decode_rwalk(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    struct micros_p9_qid *qids_out, uint16_t max_qids, uint16_t *nwqid_out,
    uint32_t *ecode_out
);
enum micros_p9_decode_status micros_p9_decode_rlopen_or_lcreate(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    struct micros_p9_qid *qid_out, uint32_t *iounit_out, uint32_t *ecode_out
);
enum micros_p9_decode_status micros_p9_decode_rreadlink(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    const uint8_t **target_out, uint16_t *target_len_out, uint32_t *ecode_out
);
enum micros_p9_decode_status micros_p9_decode_rgetattr(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    struct micros_p9_getattr *out, uint32_t *ecode_out
);
enum micros_p9_decode_status micros_p9_decode_rstatfs(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    struct micros_p9_statfs *out, uint32_t *ecode_out
);
enum micros_p9_decode_status micros_p9_decode_rread_or_rreaddir(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    const uint8_t **data_out, uint32_t *count_out, uint32_t *ecode_out
);
enum micros_p9_decode_status micros_p9_decode_rwrite(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    uint32_t *count_out, uint32_t *ecode_out
);
enum micros_p9_decode_status micros_p9_decode_empty_reply(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    uint32_t *ecode_out
);

/* Iterate packed Rreaddir data payload; sets *cursor to next entry offset. */
bool micros_p9_readdir_next(
    const uint8_t *data, uint32_t data_len, uint32_t *cursor,
    struct micros_p9_dirent_view *entry_out
);

#endif

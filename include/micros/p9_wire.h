#ifndef P9_WIRE_H
#define P9_WIRE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    P9_HEADER_SIZE = 7,
    P9_QID_SIZE = 13,
    P9_MAX_WELEM = 16,
    P9_NOTAG = 0xffff,
};

#define P9_NOFID UINT32_C(0xffffffff)

enum p9_opcode {
    P9_TLERROR = 6,
    P9_RLERROR = 7,
    P9_TSTATFS = 8,
    P9_RSTATFS = 9,
    P9_TLOPEN = 12,
    P9_RLOPEN = 13,
    P9_TLCREATE = 14,
    P9_RLCREATE = 15,
    P9_TSYMLINK = 16,
    P9_RSYMLINK = 17,
    P9_TREADLINK = 22,
    P9_RREADLINK = 23,
    P9_TGETATTR = 24,
    P9_RGETATTR = 25,
    P9_TSETATTR = 26,
    P9_RSETATTR = 27,
    P9_TREADDIR = 40,
    P9_RREADDIR = 41,
    P9_TFSYNC = 50,
    P9_RFSYNC = 51,
    P9_TLINK = 70,
    P9_RLINK = 71,
    P9_TMKDIR = 72,
    P9_RMKDIR = 73,
    P9_TRENAMEAT = 74,
    P9_RRENAMEAT = 75,
    P9_TUNLINKAT = 76,
    P9_RUNLINKAT = 77,
    P9_TVERSION = 100,
    P9_RVERSION = 101,
    P9_TATTACH = 104,
    P9_RATTACH = 105,
    P9_TWALK = 110,
    P9_RWALK = 111,
    P9_TREAD = 116,
    P9_RREAD = 117,
    P9_TWRITE = 118,
    P9_RWRITE = 119,
    P9_TCLUNK = 120,
    P9_RCLUNK = 121,
};

#define P9_QTDIR UINT8_C(0x80)
#define P9_QTSYMLINK UINT8_C(0x02)
#define P9_QTFILE UINT8_C(0x00)

/* 9P2000.L Linux O_* open flags (wire constants, independent of micros VFS flags) */
#define P9_O_RDONLY UINT32_C(00000000)
#define P9_O_WRONLY UINT32_C(00000001)
#define P9_O_RDWR UINT32_C(00000002)
#define P9_O_DIRECTORY UINT32_C(00200000)

/* 9P2000.L Tgetattr request_mask bits */
#define P9_GETATTR_MODE UINT64_C(0x00000001)
#define P9_GETATTR_NLINK UINT64_C(0x00000002)
#define P9_GETATTR_UID UINT64_C(0x00000004)
#define P9_GETATTR_GID UINT64_C(0x00000008)
#define P9_GETATTR_RDEV UINT64_C(0x00000010)
#define P9_GETATTR_ATIME UINT64_C(0x00000020)
#define P9_GETATTR_MTIME UINT64_C(0x00000040)
#define P9_GETATTR_CTIME UINT64_C(0x00000080)
#define P9_GETATTR_INO UINT64_C(0x00000100)
#define P9_GETATTR_SIZE UINT64_C(0x00000200)
#define P9_GETATTR_BLOCKS UINT64_C(0x00000400)
#define P9_GETATTR_BASIC UINT64_C(0x000007ff)

/* 9P2000.L Tsetattr valid bits */
#define P9_SETATTR_MODE UINT32_C(0x00000001)
#define P9_SETATTR_UID UINT32_C(0x00000002)
#define P9_SETATTR_GID UINT32_C(0x00000004)
#define P9_SETATTR_SIZE UINT32_C(0x00000008)
#define P9_SETATTR_ATIME UINT32_C(0x00000010)
#define P9_SETATTR_MTIME UINT32_C(0x00000020)
#define P9_SETATTR_CTIME UINT32_C(0x00000040)
#define P9_SETATTR_ATIME_SET UINT32_C(0x00000080)
#define P9_SETATTR_MTIME_SET UINT32_C(0x00000100)

/* 9P2000.L Tunlinkat flags */
#define P9_AT_REMOVEDIR UINT32_C(0x200)

/* 9P2000.L Rreaddir entry d_type values */
enum {
    P9_DT_UNKNOWN = 0,
    P9_DT_FIFO = 1,
    P9_DT_CHR = 2,
    P9_DT_DIR = 4,
    P9_DT_BLK = 6,
    P9_DT_REG = 8,
    P9_DT_LNK = 10,
    P9_DT_SOCK = 12,
};

/* Common Linux errno values returned in Rlerror */
enum {
    P9_EPERM = 1,
    P9_ENOENT = 2,
    P9_EIO = 5,
    P9_EBADF = 9,
    P9_ENOMEM = 12,
    P9_EACCES = 13,
    P9_EBUSY = 16,
    P9_EEXIST = 17,
    P9_EXDEV = 18,
    P9_ENODEV = 19,
    P9_ENOTDIR = 20,
    P9_EISDIR = 21,
    P9_EINVAL = 22,
    P9_ENOSPC = 28,
    P9_EROFS = 30,
    P9_EMLINK = 31,
    P9_ERANGE = 34,
    P9_ENAMETOOLONG = 36,
    P9_ENOTEMPTY = 39,
    P9_ELOOP = 40,
    P9_EOPNOTSUPP = 95,
    P9_ESTALE = 116,
};

enum p9_decode_status {
    P9_DECODE_OK = 0,
    P9_DECODE_RLERROR = 1,
    P9_DECODE_MALFORMED = 2,
};

struct p9_qid {
    uint8_t type;
    uint32_t version;
    uint64_t path;
};

struct p9_getattr {
    uint64_t valid;
    struct p9_qid qid;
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

struct p9_setattr {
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

struct p9_statfs {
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

struct p9_dirent_view {
    struct p9_qid qid;
    uint64_t offset;
    uint8_t type;
    const uint8_t *name;
    uint16_t name_len;
};

struct p9_str_slice {
    const uint8_t *data;
    uint16_t len;
};

/* Request encoders: return encoded length in bytes, or 0 on overflow/invalid input. */
uint32_t p9_encode_tversion(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t msize, const char *version
);
uint32_t p9_encode_tattach(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t afid,
    const char *uname, const char *aname, uint32_t n_uname
);
uint32_t p9_encode_twalk(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t newfid,
    const struct p9_str_slice *names, uint16_t nwname
);
uint32_t p9_encode_tlopen(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t flags
);
uint32_t p9_encode_tlcreate(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid,
    const uint8_t *name, uint16_t name_len, uint32_t flags, uint32_t mode, uint32_t gid
);
uint32_t p9_encode_tmkdir(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dfid,
    const uint8_t *name, uint16_t name_len, uint32_t mode, uint32_t gid
);
uint32_t p9_encode_tsymlink(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dfid,
    const uint8_t *name, uint16_t name_len,
    const uint8_t *target, uint16_t target_len, uint32_t gid
);
uint32_t p9_encode_treadlink(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid
);
uint32_t p9_encode_tlink(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dfid, uint32_t fid,
    const uint8_t *name, uint16_t name_len
);
uint32_t p9_encode_tgetattr(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t request_mask
);
uint32_t p9_encode_tsetattr(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid,
    const struct p9_setattr *attr
);
uint32_t p9_encode_tstatfs(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid
);
uint32_t p9_encode_tread(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t offset, uint32_t count
);
uint32_t p9_encode_twrite(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t offset,
    const uint8_t *data, uint32_t count
);
uint32_t p9_encode_treaddir(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint64_t offset, uint32_t count
);
uint32_t p9_encode_tfsync(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid, uint32_t datasync
);
uint32_t p9_encode_tunlinkat(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t dirfd,
    const uint8_t *name, uint16_t name_len, uint32_t flags
);
uint32_t p9_encode_trenameat(
    uint8_t *buf, uint32_t cap, uint16_t tag,
    uint32_t olddirfid, const uint8_t *oldname, uint16_t oldname_len,
    uint32_t newdirfid, const uint8_t *newname, uint16_t newname_len
);
uint32_t p9_encode_tclunk(
    uint8_t *buf, uint32_t cap, uint16_t tag, uint32_t fid
);

/* Reply decoders: check framing, tag, Rlerror, and exact payload bounds. */
enum p9_decode_status p9_decode_rversion(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    uint32_t *msize_out, const uint8_t **version_out, uint16_t *version_len_out,
    uint32_t *ecode_out
);
enum p9_decode_status p9_decode_rqid(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    struct p9_qid *qid_out, uint32_t *ecode_out
);
enum p9_decode_status p9_decode_rwalk(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    struct p9_qid *qids_out, uint16_t max_qids, uint16_t *nwqid_out,
    uint32_t *ecode_out
);
enum p9_decode_status p9_decode_rlopen_or_lcreate(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    struct p9_qid *qid_out, uint32_t *iounit_out, uint32_t *ecode_out
);
enum p9_decode_status p9_decode_rreadlink(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    const uint8_t **target_out, uint16_t *target_len_out, uint32_t *ecode_out
);
enum p9_decode_status p9_decode_rgetattr(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    struct p9_getattr *out, uint32_t *ecode_out
);
enum p9_decode_status p9_decode_rstatfs(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    struct p9_statfs *out, uint32_t *ecode_out
);
enum p9_decode_status p9_decode_rread_or_rreaddir(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    const uint8_t **data_out, uint32_t *count_out, uint32_t *ecode_out
);
enum p9_decode_status p9_decode_rwrite(
    const uint8_t *buf, uint32_t len, uint16_t expected_tag,
    uint32_t *count_out, uint32_t *ecode_out
);
enum p9_decode_status p9_decode_empty_reply(
    const uint8_t *buf, uint32_t len, uint8_t expected_type, uint16_t expected_tag,
    uint32_t *ecode_out
);

/* Iterate packed Rreaddir data payload; sets *cursor to next entry offset. */
bool p9_readdir_next(
    const uint8_t *data, uint32_t data_len, uint32_t *cursor,
    struct p9_dirent_view *entry_out
);

#endif

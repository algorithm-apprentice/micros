#ifndef MFS_H
#define MFS_H

#include <stddef.h>
#include <stdint.h>

enum {
    MFS_PROTOCOL_VERSION = 1,
    MFS_ONDISK_VERSION = 2,
    MFS_BLOCK_SIZE = 4096,
    MFS_INODE_CAPACITY = 1024,
    MFS_ROOT_INODE = 1,
    MFS_SUPERBLOCK_BLOCK = 0,
    MFS_IMAP_BLOCK = 1,
    MFS_ZMAP_BLOCK = 2,
    MFS_INODE_TABLE_BLOCK = 3,
    MFS_INODE_TABLE_BLOCKS = 32,
    MFS_FIRST_DATA_BLOCK = 35,
    MFS_MIN_TOTAL_BLOCKS = 64,
    MFS_MAX_TOTAL_BLOCKS = 32768,
    MFS_JOURNAL_SLOTS = 12,
    MFS_JOURNAL_BLOCKS = MFS_JOURNAL_SLOTS + 1,
    MFS_DIRECT_BLOCKS = 8,
    MFS_INDIRECT_ENTRIES = 1024,
    MFS_SINGLE_INDIRECT_END =
        MFS_DIRECT_BLOCKS + MFS_INDIRECT_ENTRIES,
    MFS_FILE_BLOCKS_MAX = MFS_MAX_TOTAL_BLOCKS,
    MICROS_MFS_FILE_SIZE_MAX = MFS_FILE_BLOCKS_MAX * MFS_BLOCK_SIZE,
    MFS_DIRENT_SIZE = 64,
    MFS_DIRENT_EXT_SIZE = 72,
    MFS_DIRENT_EXT256_SIZE = 272,
    MFS_DIRENTS_PER_BLOCK = 64,
    MFS_DIRECTORY_BLOCKS_MAX = 32,
    MFS_DIRECTORY_SLOTS_MAX = MFS_DIRECTORY_BLOCKS_MAX * MFS_DIRENTS_PER_BLOCK,
    MICROS_MFS_NAME_MAX = 56,
    MFS_EXT2_NAME_MAX = 255,
    MFS_EXT2_MAX_TOTAL_BLOCKS = 2097152, /* 8 GiB at 4 KiB blocks */
    MICROS_MFS_SYMLINK_MAX = 256,
    MFS_TRANSFER_MAX = 4096,
    MFS_LOCK_CAPACITY = 128,
    MFS_DATA_CACHE_SLOTS = 64,
    MFS_RESIDENT_PAGE_LIMIT = 192,
    MFS_FSID = 7,
    MFS_EXT2_FSID = 8,
};

#define MFS_EXT2_CURSOR_END UINT32_C(0xffffffff)

#define MFS_MAGIC UINT32_C(0x3153464d)
#define MICROS_MFS_FNV_OFFSET UINT64_C(14695981039346656037)
#define MICROS_MFS_FNV_PRIME UINT64_C(1099511628211)

enum mfs_mount_state {
    MICROS_MFS_STATE_CLEAN = 1,
    MICROS_MFS_STATE_DIRTY = 2,
};

#define MICROS_MFS_MODE_TYPE_MASK UINT32_C(0x0000f000)
#define MICROS_MFS_MODE_FIFO UINT32_C(0x00001000)
#define MFS_MODE_DIRECTORY UINT32_C(0x00004000)
#define MFS_MODE_REGULAR UINT32_C(0x00008000)
#define MICROS_MFS_MODE_SYMLINK UINT32_C(0x0000a000)
#define MFS_MODE_SOCKET UINT32_C(0x0000c000)
#define MFS_MODE_PERMISSIONS UINT32_C(0x00000fff)

enum micros_mfs_dirent_type {
    MICROS_MFS_DTYPE_UNKNOWN = 0,
    MICROS_MFS_DTYPE_REG = 1,
    MICROS_MFS_DTYPE_DIR = 2,
    MICROS_MFS_DTYPE_SYMLINK = 3,
    MICROS_MFS_DTYPE_FIFO = 4,
    MICROS_MFS_DTYPE_SOCK = 5,
};

#define MFS_SETATTR_MODE UINT32_C(0x00000001)
#define MFS_SETATTR_UID UINT32_C(0x00000002)
#define MFS_SETATTR_GID UINT32_C(0x00000004)
#define MFS_SETATTR_ATIME UINT32_C(0x00000008)
#define MFS_SETATTR_MTIME UINT32_C(0x00000010)
#define MFS_SETATTR_CTIME UINT32_C(0x00000020)
#define MFS_SETATTR_ALL_MASK UINT32_C(0x0000001f)
#define MFS_SETATTR_DEFINED_MASK UINT32_C(0x0000003f)

enum mfs_lock_op {
    MFS_LOCK_OP_SETLK = 1,
    MFS_LOCK_OP_GETLK = 2,
};

enum mfs_lock_type {
    MFS_LOCK_UNLCK = 0,
    MFS_LOCK_RDLCK = 1,
    MFS_LOCK_WRLCK = 2,
};

#define MFS_MOUNT_FLAG_RECOVERED UINT32_C(0x00000001)
#define MFS_MOUNT_FLAG_EXT2 UINT32_C(0x00000002)
#define MFS_MOUNT_REQ_LIVE_RECOVERY UINT32_C(0x00000001)
#define MFS_GETDENTS_FLAG_EXT UINT32_C(0x00000001)
#define MFS_GETDENTS_FLAG_EXT256 UINT32_C(0x00000002)

/* On-disk superblock header (padded to 4096 bytes, checksum at [4088..4095]) */
struct mfs_superblock {
    uint32_t magic;
    uint32_t version;
    uint32_t block_size;
    uint32_t total_blocks;
    uint32_t inode_count;
    uint32_t imap_block;
    uint32_t zmap_block;
    uint32_t inode_table_block;
    uint32_t first_data_block;
    uint32_t mount_state;
    uint64_t mount_generation;
    uint64_t commit_seq;
    uint8_t reserved[4032];
    uint64_t checksum;
};

_Static_assert(
    sizeof(struct mfs_superblock) == MFS_BLOCK_SIZE,
    "micros_mfs_superblock must be exactly 4096 bytes"
);
_Static_assert(
    offsetof(struct mfs_superblock, checksum) == 4088,
    "micros_mfs_superblock checksum must be at offset 4088"
);

/* On-disk 128-byte POSIX inode */
struct mfs_disk_inode {
    uint32_t mode;
    uint32_t generation;
    uint32_t uid;
    uint32_t gid;
    uint32_t nlink;
    uint32_t flags;
    uint64_t size;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
    uint32_t direct[MFS_DIRECT_BLOCKS];
    uint32_t indirect;
    uint32_t dindirect;
    uint32_t reserved[8];
};

_Static_assert(
    sizeof(struct mfs_disk_inode) == 128,
    "micros_mfs_disk_inode must be exactly 128 bytes"
);

/* On-disk 64-byte directory entry (also returned by GETDENTS when flags == 0) */
struct mfs_dirent {
    uint32_t inode;
    uint16_t name_len;
    uint16_t file_type;
    char name[MICROS_MFS_NAME_MAX];
};

_Static_assert(
    sizeof(struct mfs_dirent) == MFS_DIRENT_SIZE,
    "micros_mfs_dirent must be exactly 64 bytes"
);

/* Extended 72-byte directory entry returned by GETDENTS with MICROS_MFS_GETDENTS_FLAG_EXT */
struct mfs_dirent_ext {
    uint32_t inode;
    uint32_t generation;
    uint16_t name_len;
    uint16_t file_type;
    uint32_t reserved;
    char name[MICROS_MFS_NAME_MAX];
};

_Static_assert(
    sizeof(struct mfs_dirent_ext) == MFS_DIRENT_EXT_SIZE,
    "micros_mfs_dirent_ext must be exactly 72 bytes"
);

/* Extended 272-byte directory entry returned by GETDENTS with MFS_GETDENTS_FLAG_EXT256 (ext2 root) */
struct mfs_dirent_ext256 {
    uint32_t inode;
    uint32_t generation;
    uint16_t name_len;
    uint16_t file_type;
    uint32_t reserved;
    char name[256];
};

_Static_assert(
    sizeof(struct mfs_dirent_ext256) == MFS_DIRENT_EXT256_SIZE,
    "mfs_dirent_ext256 must be exactly 272 bytes"
);

/* 80-byte POSIX stat payload returned by MICROS_MFS_MESSAGE_STAT */
struct micros_mfs_stat {
    uint32_t ino;
    uint32_t generation;
    uint32_t mode;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    uint64_t size;
    uint64_t blocks;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
    uint64_t reserved[2];
};

_Static_assert(
    sizeof(struct micros_mfs_stat) == 80,
    "micros_mfs_stat must be exactly 80 bytes"
);

/* IPC message namespace (0x000a0001..0x000a0016) */
#define MFS_MESSAGE_MKFS UINT32_C(0x000a0001)
#define MFS_MESSAGE_MOUNT UINT32_C(0x000a0002)
#define MFS_MESSAGE_UNMOUNT UINT32_C(0x000a0003)
#define MFS_MESSAGE_LOOKUP UINT32_C(0x000a0004)
#define MFS_MESSAGE_CREATE UINT32_C(0x000a0005)
#define MFS_MESSAGE_MKDIR UINT32_C(0x000a0006)
#define MFS_MESSAGE_SYMLINK UINT32_C(0x000a0007)
#define MFS_MESSAGE_READLINK UINT32_C(0x000a0008)
#define MFS_MESSAGE_LINK UINT32_C(0x000a0009)
#define MFS_MESSAGE_UNLINK UINT32_C(0x000a000a)
#define MFS_MESSAGE_RMDIR UINT32_C(0x000a000b)
#define MFS_MESSAGE_RENAME UINT32_C(0x000a000c)
#define MFS_MESSAGE_READ UINT32_C(0x000a000d)
#define MFS_MESSAGE_WRITE UINT32_C(0x000a000e)
#define MFS_MESSAGE_TRUNCATE UINT32_C(0x000a000f)
#define MFS_MESSAGE_STAT UINT32_C(0x000a0010)
#define MFS_MESSAGE_SETATTR UINT32_C(0x000a0011)
#define MFS_MESSAGE_GETDENTS UINT32_C(0x000a0012)
#define MFS_MESSAGE_LOCK UINT32_C(0x000a0013)
#define MFS_MESSAGE_FSYNC UINT32_C(0x000a0014)
#define MFS_MESSAGE_PUTNODE UINT32_C(0x000a0015)
#define MFS_MESSAGE_RESULT UINT32_C(0x000a0016)
#define MFS_MESSAGE_MKFIFO UINT32_C(0x000a0017)
#define MFS_MESSAGE_MKSOCK UINT32_C(0x000a0018)
#define MFS_MESSAGE_STATVFS UINT32_C(0x000a0019)
#define MFS_MESSAGE_SWAP_MAP UINT32_C(0x000a001a)
#define MFS_MESSAGE_SWAP_UNPIN UINT32_C(0x000a001b)
#define MFS_MESSAGE_REOPEN UINT32_C(0x000a001c)
#define MFS_MESSAGE_REPIN_SWAP UINT32_C(0x000a001d)
#define MFS_MESSAGE_INJECT_FAULT UINT32_C(0x000a001e)
#define MFS_MESSAGE_INJECT_BLK_FAULT UINT32_C(0x000a001f)
#define MFS_MESSAGE_ASYNC_RESULT UINT32_C(0x000a0020)
#define MFS_SWAP_MAP_MAX_CHUNK UINT32_C(1024)

enum mfs_result {
    MFS_RESULT_OK = 0,
    MFS_RESULT_BAD_TYPE = -1,
    MFS_RESULT_BAD_VERSION = -2,
    MFS_RESULT_MALFORMED = -3,
    MFS_RESULT_STATE = -4,
    MFS_RESULT_NODE = -5,
    MFS_RESULT_NOT_FOUND = -6,
    MFS_RESULT_EXISTS = -7,
    MFS_RESULT_NOT_DIRECTORY = -8,
    MFS_RESULT_IS_DIRECTORY = -9,
    MFS_RESULT_NOT_EMPTY = -10,
    MFS_RESULT_NO_SPACE = -11,
    MFS_RESULT_GRANT = -12,
    MFS_RESULT_RANGE = -13,
    MFS_RESULT_IO = -14,
    MFS_RESULT_CORRUPT = -15,
    MFS_RESULT_BUSY = -16,
    MFS_RESULT_LOCKED = -17,
    MFS_RESULT_INVALID_OP = -18,
    MFS_RESULT_CALLER = -19,
};

#endif

#ifndef MICROS_VFS_H
#define MICROS_VFS_H

#include <stddef.h>
#include <stdint.h>

/* Also legal in directory records when the root filesystem supports symlinks. */
#define MICROS_VFS_MODE_SYMLINK UINT32_C(0x0000a000)

enum {
    MICROS_VFS_PROTOCOL_VERSION = 1,
    MICROS_VFS_TRANSFER_MAX = 4096,
    MICROS_VFS_PATH_MAX = 4096,
    MICROS_VFS_NAME_MAX = 60,
    MICROS_VFS_DIRECTORY_RECORD_SIZE = 80,
    MICROS_VFS_RESIDENT_PAGE_LIMIT = 80,
    MICROS_VFS_SERVICE_ID = 6,
    MICROS_VFS_PROCESS_SLOT = 5,
};

#define MICROS_VFS_ACCESS_READ UINT32_C(0x00000001)
#define MICROS_VFS_ACCESS_WRITE UINT32_C(0x00000002)
#define MICROS_VFS_ACCESS_DEFINED_MASK \
    (MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE)

#define MICROS_VFS_OPEN_READ UINT32_C(0x00000001)
#define MICROS_VFS_OPEN_WRITE UINT32_C(0x00000002)
#define MICROS_VFS_OPEN_CREATE UINT32_C(0x00000004)
#define MICROS_VFS_OPEN_EXCLUSIVE UINT32_C(0x00000008)
#define MICROS_VFS_OPEN_DIRECTORY UINT32_C(0x00000010)
#define MICROS_VFS_OPEN_DEFINED_MASK \
    ( \
        MICROS_VFS_OPEN_READ \
        | MICROS_VFS_OPEN_WRITE \
        | MICROS_VFS_OPEN_CREATE \
        | MICROS_VFS_OPEN_EXCLUSIVE \
        | MICROS_VFS_OPEN_DIRECTORY \
    )

#define MICROS_VFS_MESSAGE_OPEN UINT32_C(0x00040001)
#define MICROS_VFS_MESSAGE_CLOSE UINT32_C(0x00040002)
#define MICROS_VFS_MESSAGE_READ UINT32_C(0x00040003)
#define MICROS_VFS_MESSAGE_WRITE UINT32_C(0x00040004)
#define MICROS_VFS_MESSAGE_GETDENTS UINT32_C(0x00040005)
#define MICROS_VFS_MESSAGE_MKDIR UINT32_C(0x00040006)
#define MICROS_VFS_MESSAGE_CHDIR UINT32_C(0x00040007)
#define MICROS_VFS_MESSAGE_RESULT UINT32_C(0x00040008)
#define MICROS_VFS_MESSAGE_PM_CONTROL UINT32_C(0x00040009)
#define MICROS_VFS_MESSAGE_PM_CONTROL_RESULT UINT32_C(0x0004000a)
#define MICROS_VFS_MESSAGE_MAP_FILE UINT32_C(0x0004000b)
#define MICROS_VFS_MESSAGE_UNMAP_FILE UINT32_C(0x0004000c)

enum micros_vfs_result {
    MICROS_VFS_RESULT_IO = -16,
    MICROS_VFS_RESULT_RANGE = -15,
    MICROS_VFS_RESULT_GRANT = -14,
    MICROS_VFS_RESULT_NO_SPACE = -13,
    MICROS_VFS_RESULT_IS_DIRECTORY = -12,
    MICROS_VFS_RESULT_NOT_DIRECTORY = -11,
    MICROS_VFS_RESULT_EXISTS = -10,
    MICROS_VFS_RESULT_NOT_FOUND = -9,
    MICROS_VFS_RESULT_ACCESS = -8,
    MICROS_VFS_RESULT_DESCRIPTOR = -7,
    MICROS_VFS_RESULT_BUSY = -6,
    MICROS_VFS_RESULT_STATE = -5,
    MICROS_VFS_RESULT_CALLER = -4,
    MICROS_VFS_RESULT_MALFORMED = -3,
    MICROS_VFS_RESULT_BAD_VERSION = -2,
    MICROS_VFS_RESULT_BAD_TYPE = -1,
    MICROS_VFS_RESULT_OK = 0,
};

enum micros_vfs_control_command {
    MICROS_VFS_CONTROL_PREPARE_IMAGE = 1,
    MICROS_VFS_CONTROL_PREPARE_DESCRIPTORS = 2,
    MICROS_VFS_CONTROL_COMMIT_HIDDEN = 3,
    MICROS_VFS_CONTROL_REVERT_HIDDEN = 4,
    MICROS_VFS_CONTROL_ABORT_DESCRIPTORS = 5,
    MICROS_VFS_CONTROL_RELEASE_IMAGE = 6,
    MICROS_VFS_CONTROL_EXIT_PROCESS = 7,
};

enum micros_vfs_control_result {
    MICROS_VFS_CONTROL_RESULT_EXECUTABLE = -10,
    MICROS_VFS_CONTROL_RESULT_DESCRIPTOR = -9,
    MICROS_VFS_CONTROL_RESULT_IO = -8,
    MICROS_VFS_CONTROL_RESULT_TOO_BIG = -7,
    MICROS_VFS_CONTROL_RESULT_ACCESS = -6,
    MICROS_VFS_CONTROL_RESULT_NOT_FOUND = -5,
    MICROS_VFS_CONTROL_RESULT_NO_SPACE = -4,
    MICROS_VFS_CONTROL_RESULT_STATE = -3,
    MICROS_VFS_CONTROL_RESULT_CALLER = -2,
    MICROS_VFS_CONTROL_RESULT_MALFORMED = -1,
    MICROS_VFS_CONTROL_RESULT_OK = 0,
};

struct micros_vfs_directory_record {
    uint32_t size;
    uint32_t mode;
    uint32_t name_length;
    uint32_t reserved0;
    uint8_t name[MICROS_VFS_NAME_MAX];
    uint32_t reserved1;
};

_Static_assert(
    sizeof(struct micros_vfs_directory_record)
        == MICROS_VFS_DIRECTORY_RECORD_SIZE,
    "VFS directory record ABI changed"
);
_Static_assert(
    offsetof(struct micros_vfs_directory_record, size) == 0
        && offsetof(struct micros_vfs_directory_record, mode) == 4
        && offsetof(
            struct micros_vfs_directory_record,
            name_length
        ) == 8
        && offsetof(
            struct micros_vfs_directory_record,
            reserved0
        ) == 12
        && offsetof(struct micros_vfs_directory_record, name) == 16
        && offsetof(
            struct micros_vfs_directory_record,
            reserved1
        ) == 76,
    "VFS directory record offsets changed"
);

#endif

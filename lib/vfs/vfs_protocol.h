#ifndef MICROS_LIB_VFS_PROTOCOL_H
#define MICROS_LIB_VFS_PROTOCOL_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/mfs.h"
#include "micros/ramfs.h"
#include "micros/spawn.h"
#include "micros/vfs.h"
#include "micros/vm_file.h"

static inline bool vfs_result_is_defined(int32_t value)
{
    return value >= VFS_RESULT_SANDBOX && value <= VFS_RESULT_OK;
}

static inline bool vfs_read_timing_is_valid(uint32_t timing, uint64_t count)
{
    return timing <= UINT16_MAX && (timing & 0xffU) != 0 && (timing >> 8) > count;
}

static inline bool vfs_request_flags_are_valid(uint32_t type, uint32_t flags)
{
    uint32_t allowed = 0U;

    switch (type) {
    case VFS_MESSAGE_READ:
        allowed = VFS_READ_FLAG_NONBLOCK | VFS_READ_FLAG_DEADLINE;
        return (flags & ~allowed) == 0
            && ((flags & VFS_READ_FLAG_DEADLINE) == 0
                || (flags & VFS_READ_FLAG_NONBLOCK) != 0);
    case VFS_MESSAGE_GETDENTS:
        allowed = VFS_GETDENTS_POSIX;
        break;
    case VFS_MESSAGE_POLL:
        allowed = VFS_POLL_BLOCK;
        break;
    case VFS_MESSAGE_DUP2:
        allowed = VFS_DUP2_REJECT_SAME;
        break;
    case VFS_MESSAGE_OPEN:
    case VFS_MESSAGE_MKDIR:
    case VFS_MESSAGE_MKFIFO:
    case VFS_MESSAGE_CHDIR:
    case VFS_MESSAGE_UNLINK:
    case VFS_MESSAGE_RMDIR:
    case VFS_MESSAGE_TRUNCATE:
    case VFS_MESSAGE_ACCESS:
    case VFS_MESSAGE_READLINK:
    case VFS_MESSAGE_STATVFS:
        allowed = VFS_PATH_AT_DIRFD;
        break;
    case VFS_MESSAGE_STAT:
    case VFS_MESSAGE_CHMOD:
    case VFS_MESSAGE_CHOWN:
    case VFS_MESSAGE_UTIMENS:
        allowed = VFS_PATH_NOFOLLOW | VFS_PATH_AT_DIRFD;
        break;
    case VFS_MESSAGE_RENAME:
        allowed = VFS_PATH_AT_DIRFD | VFS_PATH_AT_DIRFD2;
        break;
    case VFS_MESSAGE_LINK:
        allowed = VFS_PATH_NOFOLLOW | VFS_PATH_AT_DIRFD | VFS_PATH_AT_DIRFD2;
        break;
    case VFS_MESSAGE_SYMLINK:
        allowed = VFS_PATH_AT_DIRFD2;
        break;
    default:
        allowed = 0U;
        break;
    }
    return (flags & ~allowed) == 0;
}

static inline bool vfs_transfer_result_is_valid(
    uint32_t type, int32_t result, uint32_t mode, uint64_t count, uint64_t position
)
{
    if (result == VFS_RESULT_TIMED_WAIT) {
        return type == VFS_MESSAGE_READ && count == 0 && position != 0
            && mode != 0 && mode <= UINT8_MAX;
    }
    if (result == VFS_RESULT_TRY_DRAIN) {
        return type == VFS_MESSAGE_TTY_IOCTL && mode == 0 && count == 0 && position == 0;
    }
    return false;
}

static inline bool vfs_success_fields_are_valid(
    uint32_t type, uint32_t descriptor, uint32_t mode, uint64_t count, uint64_t position
)
{
    switch (type) {
    case VFS_MESSAGE_OPEN:
        return descriptor < MICROS_SPAWN_DESCRIPTOR_CAPACITY && mode != 0 && count == 0 && position == 0;
    case VFS_MESSAGE_CLOSE:
    case VFS_MESSAGE_MKDIR:
    case VFS_MESSAGE_CHDIR:
    case VFS_MESSAGE_CHROOT:
    case VFS_MESSAGE_MOUNT:
    case VFS_MESSAGE_UMOUNT:
    case VFS_MESSAGE_SWAPON:
    case VFS_MESSAGE_SWAPOFF:
    case VFS_MESSAGE_BLKCTL:
    case VFS_MESSAGE_UNVEIL:
    case VFS_MESSAGE_UNMAP_FILE:
    case VFS_MESSAGE_UNLINK:
    case VFS_MESSAGE_RMDIR:
    case VFS_MESSAGE_RENAME:
    case VFS_MESSAGE_TRUNCATE:
    case VFS_MESSAGE_FTRUNCATE:
    case VFS_MESSAGE_LINK:
    case VFS_MESSAGE_SYMLINK:
    case VFS_MESSAGE_MKFIFO:
    case VFS_MESSAGE_FSYNC:
    case VFS_MESSAGE_SYNC:
    case VFS_MESSAGE_CHMOD:
    case VFS_MESSAGE_FCHMOD:
    case VFS_MESSAGE_CHOWN:
    case VFS_MESSAGE_FCHOWN:
    case VFS_MESSAGE_ACCESS:
    case VFS_MESSAGE_FCHDIR:
    case VFS_MESSAGE_UTIMENS:
    case VFS_MESSAGE_FUTIMENS:
        return descriptor == 0 && mode == 0 && count == 0 && position == 0;
    case VFS_MESSAGE_READLINK:
        return descriptor == 0 && mode == 0 && count >= 1 && count <= VFS_SYMLINK_MAX && position == 0;
    case VFS_MESSAGE_STATVFS:
    case VFS_MESSAGE_FSTATVFS:
        return descriptor == 0 && mode == 0 && count == sizeof(struct vfs_statvfs) && position == 0;
    case VFS_MESSAGE_UMASK:
        return descriptor == 0 && (mode & ~UINT32_C(0777)) == 0 && count == 0 && position == 0;
    case VFS_MESSAGE_MAP_FILE:
        return descriptor == 0 && mode == 0 && count == 0 && position == VM_FILE_ADDRESS;
    case VFS_MESSAGE_READ:
        return descriptor == 0 && count <= VFS_TRANSFER_MAX
            && (mode == 0 || (position != 0 && count != 0 && vfs_read_timing_is_valid(mode, count)));
    case VFS_MESSAGE_WRITE:
        return descriptor == 0 && mode == 0 && count <= VFS_TRANSFER_MAX;
    case VFS_MESSAGE_TTY_IOCTL:
        return descriptor == 0 && mode == 0 && count <= VFS_TRANSFER_MAX;
    case VFS_MESSAGE_GETDENTS:
        if (mode == VFS_GETDENTS_POSIX) {
            return descriptor == 0 && count <= VFS_TRANSFER_MAX
                && (count % VFS_POSIX_DENT_ALIGN) == 0;
        }
        return descriptor == 0 && mode == 0 && count <= VFS_TRANSFER_MAX
            && count % VFS_DIRECTORY_RECORD_SIZE == 0;
    case VFS_MESSAGE_PIPE:
        return descriptor < mode && mode < MICROS_SPAWN_DESCRIPTOR_CAPACITY && count == 0 && position == 0;
    case VFS_MESSAGE_DUP:
    case VFS_MESSAGE_DUP2:
        return descriptor < MICROS_SPAWN_DESCRIPTOR_CAPACITY && mode == 0 && count == 0 && position == 0;
    case VFS_MESSAGE_FCNTL:
        return (descriptor & ~(VFS_ACCESS_DEFINED_MASK | VFS_FD_DEFINED_MASK
                               | VFS_STATUS_FLAGS_MASK)) == 0
            && mode == 0 && count == 0 && position == 0;
    case VFS_MESSAGE_FLOCK:
        if (mode != 0) {
            return false;
        }
        if (descriptor == 0 || descriptor == VFS_LOCK_UN) {
            return count == 0 && position == 0;
        }
        return (descriptor == VFS_LOCK_RD || descriptor == VFS_LOCK_WR)
            && position <= INT64_MAX && count <= INT64_MAX;
    case VFS_MESSAGE_POLL:
        return descriptor == 0;
    case VFS_MESSAGE_MAP_IO:
        if (mode != 0) {
            return descriptor < VFS_MAP_PIN_CAPACITY
                && (mode & ~VFS_ACCESS_DEFINED_MASK) == 0
                && count <= MICROS_MFS_FILE_SIZE_MAX
                && (position >> 32) != 0;
        }
        return descriptor == 0 && count <= VFS_TRANSFER_MAX && position == 0;
    case VFS_MESSAGE_SOCKET:
        if (position != 0 || count > VFS_SOCKET_PAYLOAD_MAX) {
            return false;
        }
        if (mode != 0) {
            return descriptor < mode && mode < MICROS_SPAWN_DESCRIPTOR_CAPACITY && count == 0;
        }
        if (count != 0) {
            return descriptor == 0;
        }
        return descriptor < MICROS_SPAWN_DESCRIPTOR_CAPACITY;
    case VFS_MESSAGE_LSEEK:
        return descriptor == 0 && mode == 0 && count == 0 && position <= INT64_MAX;
    case VFS_MESSAGE_STAT:
    case VFS_MESSAGE_FSTAT:
        if (descriptor != 0 || (mode & ~(RAMFS_MODE_TYPE_MASK | RAMFS_MODE_PERMISSIONS)) != 0) {
            return false;
        }
        switch (mode & RAMFS_MODE_TYPE_MASK) {
        case RAMFS_MODE_REGULAR:
            return (position >> 32) != 0 && count <= MICROS_MFS_FILE_SIZE_MAX;
        case RAMFS_MODE_DIRECTORY:
            return (position >> 32) != 0 && count == 0;
        case VFS_MODE_CHAR:
            return position != 0 && (position >> 32) == 0 && count == 0;
        case VFS_MODE_BLOCK:
            return position != 0 && (position >> 32) == 0 && count <= MICROS_MFS_FILE_SIZE_MAX;
        case VFS_MODE_FIFO:
        case VFS_MODE_SOCK:
            if (count != 0 || position == 0) {
                return false;
            }
            return type == VFS_MESSAGE_FSTAT || (position >> 32) != 0;
        case VFS_MODE_SYMLINK:
            return type == VFS_MESSAGE_STAT && (position >> 32) != 0
                && count >= 1 && count <= VFS_SYMLINK_MAX;
        default:
            return false;
        }
    default:
        return false;
    }
}

#endif

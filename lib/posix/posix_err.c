#include "lib/posix/posix_core.h"

static const uint8_t pm_errno_map[] = {
    [-(int)MICROS_PM_RESULT_OK] = 0,
    [-(int)MICROS_PM_RESULT_BAD_TYPE] = MICROS_POSIX_ENOSYS,
    [-(int)MICROS_PM_RESULT_BAD_VERSION] = MICROS_POSIX_EINVAL,
    [-(int)MICROS_PM_RESULT_MALFORMED] = MICROS_POSIX_EINVAL,
    [-(int)MICROS_PM_RESULT_CALLER] = MICROS_POSIX_EPERM,
    [-(int)MICROS_PM_RESULT_STATE] = MICROS_POSIX_EPERM,
    [-(int)MICROS_PM_RESULT_BUSY] = MICROS_POSIX_EBUSY,
    [-(int)MICROS_PM_RESULT_NO_CHILD] = MICROS_POSIX_ECHILD,
    [-(int)MICROS_PM_RESULT_NO_SPACE] = MICROS_POSIX_ENOMEM,
    [-(int)MICROS_PM_RESULT_NOT_FOUND] = MICROS_POSIX_ESRCH,
    [-(int)MICROS_PM_RESULT_ACCESS] = MICROS_POSIX_EPERM,
    [-(int)MICROS_PM_RESULT_EXECUTABLE] = MICROS_POSIX_ENOEXEC,
    [-(int)MICROS_PM_RESULT_TOO_BIG] = MICROS_POSIX_E2BIG,
    [-(int)MICROS_PM_RESULT_GRANT] = MICROS_POSIX_EFAULT,
    [-(int)MICROS_PM_RESULT_IO] = MICROS_POSIX_EIO,
    [-(int)MICROS_PM_RESULT_DESCRIPTOR] = MICROS_POSIX_EBADF,
    [-(int)MICROS_PM_RESULT_INTERRUPTED] = MICROS_POSIX_EINTR,
    [-(int)MICROS_PM_RESULT_NOT_TTY] = MICROS_POSIX_ENOTTY,
    [-(int)MICROS_PM_RESULT_AGAIN] = MICROS_POSIX_EAGAIN,
    [-(int)MICROS_PM_RESULT_DENIED] = MICROS_POSIX_EACCES,
    [-(int)MICROS_PM_RESULT_SANDBOX] = MICROS_POSIX_EPERM,
};

static const uint8_t vfs_errno_map[] = {
    [-(int)MICROS_VFS_RESULT_OK] = 0,
    [-(int)MICROS_VFS_RESULT_BAD_TYPE] = MICROS_POSIX_ENOSYS,
    [-(int)MICROS_VFS_RESULT_BAD_VERSION] = MICROS_POSIX_EINVAL,
    [-(int)MICROS_VFS_RESULT_MALFORMED] = MICROS_POSIX_EINVAL,
    [-(int)MICROS_VFS_RESULT_CALLER] = MICROS_POSIX_EINVAL,
    [-(int)MICROS_VFS_RESULT_STATE] = MICROS_POSIX_EINVAL,
    [-(int)MICROS_VFS_RESULT_BUSY] = MICROS_POSIX_EBUSY,
    [-(int)MICROS_VFS_RESULT_DESCRIPTOR] = MICROS_POSIX_EBADF,
    [-(int)MICROS_VFS_RESULT_ACCESS] = MICROS_POSIX_EACCES,
    [-(int)MICROS_VFS_RESULT_NOT_FOUND] = MICROS_POSIX_ENOENT,
    [-(int)MICROS_VFS_RESULT_EXISTS] = MICROS_POSIX_EEXIST,
    [-(int)MICROS_VFS_RESULT_NOT_DIRECTORY] = MICROS_POSIX_ENOTDIR,
    [-(int)MICROS_VFS_RESULT_IS_DIRECTORY] = MICROS_POSIX_EISDIR,
    [-(int)MICROS_VFS_RESULT_NO_SPACE] = MICROS_POSIX_ENOSPC,
    [-(int)MICROS_VFS_RESULT_GRANT] = MICROS_POSIX_EFAULT,
    [-(int)MICROS_VFS_RESULT_RANGE] = MICROS_POSIX_ERANGE,
    [-(int)MICROS_VFS_RESULT_IO] = MICROS_POSIX_EIO,
    [-(int)MICROS_VFS_RESULT_BROKEN_PIPE] = MICROS_POSIX_EPIPE,
    [-(int)MICROS_VFS_RESULT_NOT_SEEKABLE] = MICROS_POSIX_ESPIPE,
    [-(int)MICROS_VFS_RESULT_NOT_EMPTY] = MICROS_POSIX_ENOTEMPTY,
    [-(int)MICROS_VFS_RESULT_AGAIN] = MICROS_POSIX_EAGAIN,
    [-(int)MICROS_VFS_RESULT_NO_DEVICE] = MICROS_POSIX_ENXIO,
    [-(int)MICROS_VFS_RESULT_NOT_SUPPORTED] = MICROS_POSIX_ENOTSUP,
    [-(int)MICROS_VFS_RESULT_INTERRUPTED] = MICROS_POSIX_EINTR,
    [-(int)MICROS_VFS_RESULT_NOT_TTY] = MICROS_POSIX_ENOTTY,
    [-(int)MICROS_VFS_RESULT_TIMED_WAIT] = MICROS_POSIX_EAGAIN,
    [-(int)MICROS_VFS_RESULT_TRY_DRAIN] = MICROS_POSIX_EAGAIN,
    [-(int)MICROS_VFS_RESULT_DESCRIPTOR_LIMIT] = MICROS_POSIX_EMFILE,
    [-(int)MICROS_VFS_RESULT_OPEN_FILE_LIMIT] = MICROS_POSIX_ENFILE,
    [-(int)MICROS_VFS_RESULT_LOOP] = MICROS_POSIX_ELOOP,
    [-(int)MICROS_VFS_RESULT_DEADLK] = MICROS_POSIX_EDEADLK,
    [-(int)MICROS_VFS_RESULT_NO_LOCKS] = MICROS_POSIX_ENOLCK,
    [-(int)MICROS_VFS_RESULT_OVERFLOW] = MICROS_POSIX_EOVERFLOW,
    [-(int)MICROS_VFS_RESULT_NOT_SOCK] = MICROS_POSIX_ENOTSOCK,
    [-(int)MICROS_VFS_RESULT_DEST_ADDR_REQ] = MICROS_POSIX_EDESTADDRREQ,
    [-(int)MICROS_VFS_RESULT_MSG_SIZE] = MICROS_POSIX_EMSGSIZE,
    [-(int)MICROS_VFS_RESULT_PROTO_TYPE] = MICROS_POSIX_EPROTOTYPE,
    [-(int)MICROS_VFS_RESULT_NO_PROTO_OPT] = MICROS_POSIX_ENOPROTOOPT,
    [-(int)MICROS_VFS_RESULT_PROTO_NO_SUPPORT] = MICROS_POSIX_EPROTONOSUPPORT,
    [-(int)MICROS_VFS_RESULT_SOCKT_NO_SUPPORT] = MICROS_POSIX_ESOCKTNOSUPPORT,
    [-(int)MICROS_VFS_RESULT_AF_NO_SUPPORT] = MICROS_POSIX_EAFNOSUPPORT,
    [-(int)MICROS_VFS_RESULT_ADDR_IN_USE] = MICROS_POSIX_EADDRINUSE,
    [-(int)MICROS_VFS_RESULT_ADDR_NOT_AVAIL] = MICROS_POSIX_EADDRNOTAVAIL,
    [-(int)MICROS_VFS_RESULT_NET_DOWN] = MICROS_POSIX_ENETDOWN,
    [-(int)MICROS_VFS_RESULT_NET_UNREACH] = MICROS_POSIX_ENETUNREACH,
    [-(int)MICROS_VFS_RESULT_CONN_ABORTED] = MICROS_POSIX_ECONNABORTED,
    [-(int)MICROS_VFS_RESULT_CONN_RESET] = MICROS_POSIX_ECONNRESET,
    [-(int)MICROS_VFS_RESULT_NO_BUFS] = MICROS_POSIX_ENOBUFS,
    [-(int)MICROS_VFS_RESULT_IS_CONN] = MICROS_POSIX_EISCONN,
    [-(int)MICROS_VFS_RESULT_NOT_CONN] = MICROS_POSIX_ENOTCONN,
    [-(int)MICROS_VFS_RESULT_CONN_REFUSED] = MICROS_POSIX_ECONNREFUSED,
    [-(int)MICROS_VFS_RESULT_HOST_UNREACH] = MICROS_POSIX_EHOSTUNREACH,
    [-(int)MICROS_VFS_RESULT_ALREADY] = MICROS_POSIX_EALREADY,
    [-(int)MICROS_VFS_RESULT_IN_PROGRESS] = MICROS_POSIX_EINPROGRESS,
    [-(int)MICROS_VFS_RESULT_READ_ONLY] = MICROS_POSIX_EROFS,
    [-(int)MICROS_VFS_RESULT_PERM] = MICROS_POSIX_EPERM,
    [-(int)MICROS_VFS_RESULT_FILE_TOO_LARGE] = MICROS_POSIX_EFBIG,
    [-(int)MICROS_VFS_RESULT_EXDEV] = MICROS_POSIX_EXDEV,
    [-(int)MICROS_VFS_RESULT_SANDBOX] = MICROS_POSIX_EPERM,
};

static const uint8_t vm_errno_map[] = {
    [-(int)MICROS_VM_USER_RESULT_OK] = 0,
    [-(int)MICROS_VM_USER_RESULT_BAD_TYPE] = MICROS_POSIX_ENOSYS,
    [-(int)MICROS_VM_USER_RESULT_BAD_VERSION] = MICROS_POSIX_EINVAL,
    [-(int)MICROS_VM_USER_RESULT_MALFORMED] = MICROS_POSIX_EINVAL,
    [-(int)MICROS_VM_USER_RESULT_CALLER] = MICROS_POSIX_EACCES,
    [-(int)MICROS_VM_USER_RESULT_STATE] = MICROS_POSIX_EACCES,
    [-(int)MICROS_VM_USER_RESULT_RANGE] = MICROS_POSIX_EINVAL,
    [-(int)MICROS_VM_USER_RESULT_ACCESS] = MICROS_POSIX_EACCES,
    [-(int)MICROS_VM_USER_RESULT_NO_SPACE] = MICROS_POSIX_ENOMEM,
    [-(int)MICROS_VM_USER_RESULT_EXISTS] = MICROS_POSIX_EINVAL,
    [-(int)MICROS_VM_USER_RESULT_NOT_MAPPED] = MICROS_POSIX_ENOMEM,
    [-(int)MICROS_VM_USER_RESULT_SANDBOX] = MICROS_POSIX_EPERM,
};

static inline int lookup_neg_map(int result, const uint8_t *map, size_t len)
{
    unsigned int idx = 0U - (unsigned int)result;

    return (result <= 0 && idx < len) ? map[idx] : MICROS_POSIX_EINVAL;
}

int micros_posix_errno_from_pm(enum micros_pm_result result)
{
    return lookup_neg_map((int)result, pm_errno_map, sizeof(pm_errno_map));
}

int micros_posix_errno_from_vfs(enum micros_vfs_result result)
{
    return lookup_neg_map((int)result, vfs_errno_map, sizeof(vfs_errno_map));
}

int micros_posix_errno_from_vm(enum micros_vm_user_result result)
{
    return lookup_neg_map((int)result, vm_errno_map, sizeof(vm_errno_map));
}

int micros_posix_errno_from_client(enum micros_application_client_error error)
{
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        return 0;
    }
    return error == MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT
        ? MICROS_POSIX_EINVAL
        : MICROS_POSIX_EIO;
}

#define MICROS_POSIX_ERRSTR_LIST(X) \
    X(0, "Success") \
    X(MICROS_POSIX_EPERM, "Operation not permitted") \
    X(MICROS_POSIX_ENOENT, "No such file or directory") \
    X(MICROS_POSIX_ESRCH, "No such process") \
    X(MICROS_POSIX_EINTR, "Interrupted system call") \
    X(MICROS_POSIX_EIO, "Input/output error") \
    X(MICROS_POSIX_ENXIO, "No such device or address") \
    X(MICROS_POSIX_E2BIG, "Argument list too long") \
    X(MICROS_POSIX_ENOEXEC, "Exec format error") \
    X(MICROS_POSIX_EBADF, "Bad file descriptor") \
    X(MICROS_POSIX_ECHILD, "No child processes") \
    X(MICROS_POSIX_EAGAIN, "Resource temporarily unavailable") \
    X(MICROS_POSIX_ENOMEM, "Cannot allocate memory") \
    X(MICROS_POSIX_EACCES, "Permission denied") \
    X(MICROS_POSIX_EFAULT, "Bad address") \
    X(MICROS_POSIX_EBUSY, "Device or resource busy") \
    X(MICROS_POSIX_EEXIST, "File exists") \
    X(MICROS_POSIX_EXDEV, "Invalid cross-device link") \
    X(MICROS_POSIX_ENODEV, "No such device") \
    X(MICROS_POSIX_ENOTDIR, "Not a directory") \
    X(MICROS_POSIX_EISDIR, "Is a directory") \
    X(MICROS_POSIX_EINVAL, "Invalid argument") \
    X(MICROS_POSIX_ENFILE, "Too many open files in system") \
    X(MICROS_POSIX_EMFILE, "Too many open files") \
    X(MICROS_POSIX_ENOTTY, "Inappropriate ioctl for device") \
    X(MICROS_POSIX_ETXTBSY, "Text file busy") \
    X(MICROS_POSIX_EFBIG, "File too large") \
    X(MICROS_POSIX_ENOSPC, "No space left on device") \
    X(MICROS_POSIX_ESPIPE, "Illegal seek") \
    X(MICROS_POSIX_EROFS, "Read-only file system") \
    X(MICROS_POSIX_EMLINK, "Too many links") \
    X(MICROS_POSIX_EPIPE, "Broken pipe") \
    X(MICROS_POSIX_EDOM, "Numerical argument out of domain") \
    X(MICROS_POSIX_ERANGE, "Numerical result out of range") \
    X(MICROS_POSIX_EDEADLK, "Resource deadlock avoided") \
    X(MICROS_POSIX_ENAMETOOLONG, "File name too long") \
    X(MICROS_POSIX_ENOLCK, "No locks available") \
    X(MICROS_POSIX_ENOSYS, "Function not implemented") \
    X(MICROS_POSIX_ENOTEMPTY, "Directory not empty") \
    X(MICROS_POSIX_ELOOP, "Too many levels of symbolic links") \
    X(MICROS_POSIX_ENOMSG, "No message of desired type") \
    X(MICROS_POSIX_EIDRM, "Identifier removed") \
    X(MICROS_POSIX_ENOLINK, "Link has been severed") \
    X(MICROS_POSIX_EPROTO, "Protocol error") \
    X(MICROS_POSIX_EMULTIHOP, "Multihop attempted") \
    X(MICROS_POSIX_EBADMSG, "Bad message") \
    X(MICROS_POSIX_EOVERFLOW, "Value too large for defined data type") \
    X(MICROS_POSIX_EILSEQ, "Invalid or incomplete multibyte or wide character") \
    X(MICROS_POSIX_ENOTSOCK, "Socket operation on non-socket") \
    X(MICROS_POSIX_EDESTADDRREQ, "Destination address required") \
    X(MICROS_POSIX_EMSGSIZE, "Message too long") \
    X(MICROS_POSIX_EPROTOTYPE, "Protocol wrong type for socket") \
    X(MICROS_POSIX_ENOPROTOOPT, "Protocol not available") \
    X(MICROS_POSIX_EPROTONOSUPPORT, "Protocol not supported") \
    X(MICROS_POSIX_ESOCKTNOSUPPORT, "Socket type not supported") \
    X(MICROS_POSIX_ENOTSUP, "Operation not supported") \
    X(MICROS_POSIX_EAFNOSUPPORT, "Address family not supported by protocol") \
    X(MICROS_POSIX_EADDRINUSE, "Address already in use") \
    X(MICROS_POSIX_EADDRNOTAVAIL, "Cannot assign requested address") \
    X(MICROS_POSIX_ENETDOWN, "Network is down") \
    X(MICROS_POSIX_ENETUNREACH, "Network is unreachable") \
    X(MICROS_POSIX_ENETRESET, "Network dropped connection on reset") \
    X(MICROS_POSIX_ECONNABORTED, "Software caused connection abort") \
    X(MICROS_POSIX_ECONNRESET, "Connection reset by peer") \
    X(MICROS_POSIX_ENOBUFS, "No buffer space available") \
    X(MICROS_POSIX_EISCONN, "Transport endpoint is already connected") \
    X(MICROS_POSIX_ENOTCONN, "Transport endpoint is not connected") \
    X(MICROS_POSIX_ETIMEDOUT, "Connection timed out") \
    X(MICROS_POSIX_ECONNREFUSED, "Connection refused") \
    X(MICROS_POSIX_EHOSTUNREACH, "No route to host") \
    X(MICROS_POSIX_EALREADY, "Operation already in progress") \
    X(MICROS_POSIX_EINPROGRESS, "Operation now in progress") \
    X(MICROS_POSIX_ESTALE, "Stale file handle") \
    X(MICROS_POSIX_EDQUOT, "Disk quota exceeded") \
    X(MICROS_POSIX_ECANCELED, "Operation canceled") \
    X(MICROS_POSIX_EOWNERDEAD, "Owner died") \
    X(MICROS_POSIX_ENOTRECOVERABLE, "State not recoverable")

static const uint8_t strerror_codes[] = {
#define ERRSTR_CODE(code, msg) (uint8_t)(code),
    MICROS_POSIX_ERRSTR_LIST(ERRSTR_CODE)
#undef ERRSTR_CODE
};

static const char strerror_strings[] =
#define ERRSTR_MSG(code, msg) msg "\0"
    MICROS_POSIX_ERRSTR_LIST(ERRSTR_MSG)
#undef ERRSTR_MSG
;

const char *micros_posix_strerror_text(int errnum)
{
    if (errnum >= 0 && errnum <= 255) {
        const char *p = strerror_strings;

        for (size_t i = 0; i < sizeof(strerror_codes); ++i) {
            if ((int)strerror_codes[i] == errnum) {
                return p;
            }
            while (*p != '\0') {
                ++p;
            }
            ++p;
        }
    }
    return "Unknown error";
}

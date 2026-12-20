#include "lib/posix/posix_core.h"

static const uint8_t pm_errno_map[] = {
    [-(int)PM_RESULT_OK] = 0,
    [-(int)PM_RESULT_BAD_TYPE] = PLIBC_ENOSYS,
    [-(int)PM_RESULT_BAD_VERSION] = PLIBC_EINVAL,
    [-(int)PM_RESULT_MALFORMED] = PLIBC_EINVAL,
    [-(int)PM_RESULT_CALLER] = PLIBC_EPERM,
    [-(int)PM_RESULT_STATE] = PLIBC_EPERM,
    [-(int)PM_RESULT_BUSY] = PLIBC_EBUSY,
    [-(int)PM_RESULT_NO_CHILD] = PLIBC_ECHILD,
    [-(int)PM_RESULT_NO_SPACE] = PLIBC_ENOMEM,
    [-(int)PM_RESULT_NOT_FOUND] = PLIBC_ESRCH,
    [-(int)PM_RESULT_ACCESS] = PLIBC_EPERM,
    [-(int)PM_RESULT_EXECUTABLE] = PLIBC_ENOEXEC,
    [-(int)PM_RESULT_TOO_BIG] = PLIBC_E2BIG,
    [-(int)PM_RESULT_GRANT] = PLIBC_EFAULT,
    [-(int)PM_RESULT_IO] = PLIBC_EIO,
    [-(int)PM_RESULT_DESCRIPTOR] = PLIBC_EBADF,
    [-(int)PM_RESULT_INTERRUPTED] = PLIBC_EINTR,
    [-(int)PM_RESULT_NOT_TTY] = PLIBC_ENOTTY,
    [-(int)PM_RESULT_AGAIN] = PLIBC_EAGAIN,
    [-(int)PM_RESULT_DENIED] = PLIBC_EACCES,
    [-(int)PM_RESULT_SANDBOX] = PLIBC_EPERM,
};

static const uint8_t vfs_errno_map[] = {
    [-(int)VFS_RESULT_OK] = 0,
    [-(int)VFS_RESULT_BAD_TYPE] = PLIBC_ENOSYS,
    [-(int)VFS_RESULT_BAD_VERSION] = PLIBC_EINVAL,
    [-(int)VFS_RESULT_MALFORMED] = PLIBC_EINVAL,
    [-(int)VFS_RESULT_CALLER] = PLIBC_EINVAL,
    [-(int)VFS_RESULT_STATE] = PLIBC_EINVAL,
    [-(int)VFS_RESULT_BUSY] = PLIBC_EBUSY,
    [-(int)VFS_RESULT_DESCRIPTOR] = PLIBC_EBADF,
    [-(int)VFS_RESULT_ACCESS] = PLIBC_EACCES,
    [-(int)VFS_RESULT_NOT_FOUND] = PLIBC_ENOENT,
    [-(int)VFS_RESULT_EXISTS] = PLIBC_EEXIST,
    [-(int)VFS_RESULT_NOT_DIRECTORY] = PLIBC_ENOTDIR,
    [-(int)VFS_RESULT_IS_DIRECTORY] = PLIBC_EISDIR,
    [-(int)VFS_RESULT_NO_SPACE] = PLIBC_ENOSPC,
    [-(int)VFS_RESULT_GRANT] = PLIBC_EFAULT,
    [-(int)VFS_RESULT_RANGE] = PLIBC_ERANGE,
    [-(int)VFS_RESULT_IO] = PLIBC_EIO,
    [-(int)VFS_RESULT_BROKEN_PIPE] = PLIBC_EPIPE,
    [-(int)VFS_RESULT_NOT_SEEKABLE] = PLIBC_ESPIPE,
    [-(int)VFS_RESULT_NOT_EMPTY] = PLIBC_ENOTEMPTY,
    [-(int)VFS_RESULT_AGAIN] = PLIBC_EAGAIN,
    [-(int)VFS_RESULT_NO_DEVICE] = PLIBC_ENXIO,
    [-(int)VFS_RESULT_NOT_SUPPORTED] = PLIBC_ENOTSUP,
    [-(int)VFS_RESULT_INTERRUPTED] = PLIBC_EINTR,
    [-(int)VFS_RESULT_NOT_TTY] = PLIBC_ENOTTY,
    [-(int)VFS_RESULT_TIMED_WAIT] = PLIBC_EAGAIN,
    [-(int)VFS_RESULT_TRY_DRAIN] = PLIBC_EAGAIN,
    [-(int)VFS_RESULT_DESCRIPTOR_LIMIT] = PLIBC_EMFILE,
    [-(int)VFS_RESULT_OPEN_FILE_LIMIT] = PLIBC_ENFILE,
    [-(int)VFS_RESULT_LOOP] = PLIBC_ELOOP,
    [-(int)VFS_RESULT_DEADLK] = PLIBC_EDEADLK,
    [-(int)VFS_RESULT_NO_LOCKS] = PLIBC_ENOLCK,
    [-(int)VFS_RESULT_OVERFLOW] = PLIBC_EOVERFLOW,
    [-(int)VFS_RESULT_NOT_SOCK] = PLIBC_ENOTSOCK,
    [-(int)VFS_RESULT_DEST_ADDR_REQ] = PLIBC_EDESTADDRREQ,
    [-(int)VFS_RESULT_MSG_SIZE] = PLIBC_EMSGSIZE,
    [-(int)VFS_RESULT_PROTO_TYPE] = PLIBC_EPROTOTYPE,
    [-(int)VFS_RESULT_NO_PROTO_OPT] = PLIBC_ENOPROTOOPT,
    [-(int)VFS_RESULT_PROTO_NO_SUPPORT] = PLIBC_EPROTONOSUPPORT,
    [-(int)VFS_RESULT_SOCKT_NO_SUPPORT] = PLIBC_ESOCKTNOSUPPORT,
    [-(int)VFS_RESULT_AF_NO_SUPPORT] = PLIBC_EAFNOSUPPORT,
    [-(int)VFS_RESULT_ADDR_IN_USE] = PLIBC_EADDRINUSE,
    [-(int)VFS_RESULT_ADDR_NOT_AVAIL] = PLIBC_EADDRNOTAVAIL,
    [-(int)VFS_RESULT_NET_DOWN] = PLIBC_ENETDOWN,
    [-(int)VFS_RESULT_NET_UNREACH] = PLIBC_ENETUNREACH,
    [-(int)VFS_RESULT_CONN_ABORTED] = PLIBC_ECONNABORTED,
    [-(int)VFS_RESULT_CONN_RESET] = PLIBC_ECONNRESET,
    [-(int)VFS_RESULT_NO_BUFS] = PLIBC_ENOBUFS,
    [-(int)VFS_RESULT_IS_CONN] = PLIBC_EISCONN,
    [-(int)VFS_RESULT_NOT_CONN] = PLIBC_ENOTCONN,
    [-(int)VFS_RESULT_CONN_REFUSED] = PLIBC_ECONNREFUSED,
    [-(int)VFS_RESULT_HOST_UNREACH] = PLIBC_EHOSTUNREACH,
    [-(int)VFS_RESULT_ALREADY] = PLIBC_EALREADY,
    [-(int)VFS_RESULT_IN_PROGRESS] = PLIBC_EINPROGRESS,
    [-(int)VFS_RESULT_READ_ONLY] = PLIBC_EROFS,
    [-(int)VFS_RESULT_PERM] = PLIBC_EPERM,
    [-(int)VFS_RESULT_FILE_TOO_LARGE] = PLIBC_EFBIG,
    [-(int)VFS_RESULT_EXDEV] = PLIBC_EXDEV,
    [-(int)VFS_RESULT_SANDBOX] = PLIBC_EPERM,
};

static const uint8_t vm_errno_map[] = {
    [-(int)VM_USER_RESULT_OK] = 0,
    [-(int)VM_USER_RESULT_BAD_TYPE] = PLIBC_ENOSYS,
    [-(int)VM_USER_RESULT_BAD_VERSION] = PLIBC_EINVAL,
    [-(int)VM_USER_RESULT_MALFORMED] = PLIBC_EINVAL,
    [-(int)VM_USER_RESULT_CALLER] = PLIBC_EACCES,
    [-(int)VM_USER_RESULT_STATE] = PLIBC_EACCES,
    [-(int)VM_USER_RESULT_RANGE] = PLIBC_EINVAL,
    [-(int)VM_USER_RESULT_ACCESS] = PLIBC_EACCES,
    [-(int)VM_USER_RESULT_NO_SPACE] = PLIBC_ENOMEM,
    [-(int)VM_USER_RESULT_EXISTS] = PLIBC_EINVAL,
    [-(int)VM_USER_RESULT_NOT_MAPPED] = PLIBC_ENOMEM,
    [-(int)VM_USER_RESULT_SANDBOX] = PLIBC_EPERM,
};

static inline int lookup_neg_map(int result, const uint8_t *map, size_t len)
{
    unsigned int idx = 0U - (unsigned int)result;

    return (result <= 0 && idx < len) ? map[idx] : PLIBC_EINVAL;
}

int plibc_errno_from_pm(enum pm_result result)
{
    return lookup_neg_map((int)result, pm_errno_map, sizeof(pm_errno_map));
}

int plibc_errno_from_vfs(enum vfs_result result)
{
    return lookup_neg_map((int)result, vfs_errno_map, sizeof(vfs_errno_map));
}

int plibc_errno_from_vm(enum vm_user_result result)
{
    return lookup_neg_map((int)result, vm_errno_map, sizeof(vm_errno_map));
}

int plibc_errno_from_client(enum app_client_error error)
{
    if (error == APP_CLIENT_OK) {
        return 0;
    }
    return error == APP_CLIENT_ERROR_ARGUMENT
        ? PLIBC_EINVAL
        : PLIBC_EIO;
}

#define PLIBC_ERRSTR_LIST(X) \
    X(0, "Success") \
    X(PLIBC_EPERM, "Operation not permitted") \
    X(PLIBC_ENOENT, "No such file or directory") \
    X(PLIBC_ESRCH, "No such process") \
    X(PLIBC_EINTR, "Interrupted system call") \
    X(PLIBC_EIO, "Input/output error") \
    X(PLIBC_ENXIO, "No such device or address") \
    X(PLIBC_E2BIG, "Argument list too long") \
    X(PLIBC_ENOEXEC, "Exec format error") \
    X(PLIBC_EBADF, "Bad file descriptor") \
    X(PLIBC_ECHILD, "No child processes") \
    X(PLIBC_EAGAIN, "Resource temporarily unavailable") \
    X(PLIBC_ENOMEM, "Cannot allocate memory") \
    X(PLIBC_EACCES, "Permission denied") \
    X(PLIBC_EFAULT, "Bad address") \
    X(PLIBC_EBUSY, "Device or resource busy") \
    X(PLIBC_EEXIST, "File exists") \
    X(PLIBC_EXDEV, "Invalid cross-device link") \
    X(PLIBC_ENODEV, "No such device") \
    X(PLIBC_ENOTDIR, "Not a directory") \
    X(PLIBC_EISDIR, "Is a directory") \
    X(PLIBC_EINVAL, "Invalid argument") \
    X(PLIBC_ENFILE, "Too many open files in system") \
    X(PLIBC_EMFILE, "Too many open files") \
    X(PLIBC_ENOTTY, "Inappropriate ioctl for device") \
    X(PLIBC_ETXTBSY, "Text file busy") \
    X(PLIBC_EFBIG, "File too large") \
    X(PLIBC_ENOSPC, "No space left on device") \
    X(PLIBC_ESPIPE, "Illegal seek") \
    X(PLIBC_EROFS, "Read-only file system") \
    X(PLIBC_EMLINK, "Too many links") \
    X(PLIBC_EPIPE, "Broken pipe") \
    X(PLIBC_EDOM, "Numerical argument out of domain") \
    X(PLIBC_ERANGE, "Numerical result out of range") \
    X(PLIBC_EDEADLK, "Resource deadlock avoided") \
    X(PLIBC_ENAMETOOLONG, "File name too long") \
    X(PLIBC_ENOLCK, "No locks available") \
    X(PLIBC_ENOSYS, "Function not implemented") \
    X(PLIBC_ENOTEMPTY, "Directory not empty") \
    X(PLIBC_ELOOP, "Too many levels of symbolic links") \
    X(PLIBC_ENOMSG, "No message of desired type") \
    X(PLIBC_EIDRM, "Identifier removed") \
    X(PLIBC_ENOLINK, "Link has been severed") \
    X(PLIBC_EPROTO, "Protocol error") \
    X(PLIBC_EMULTIHOP, "Multihop attempted") \
    X(PLIBC_EBADMSG, "Bad message") \
    X(PLIBC_EOVERFLOW, "Value too large for defined data type") \
    X(PLIBC_EILSEQ, "Invalid or incomplete multibyte or wide character") \
    X(PLIBC_ENOTSOCK, "Socket operation on non-socket") \
    X(PLIBC_EDESTADDRREQ, "Destination address required") \
    X(PLIBC_EMSGSIZE, "Message too long") \
    X(PLIBC_EPROTOTYPE, "Protocol wrong type for socket") \
    X(PLIBC_ENOPROTOOPT, "Protocol not available") \
    X(PLIBC_EPROTONOSUPPORT, "Protocol not supported") \
    X(PLIBC_ESOCKTNOSUPPORT, "Socket type not supported") \
    X(PLIBC_ENOTSUP, "Operation not supported") \
    X(PLIBC_EAFNOSUPPORT, "Address family not supported by protocol") \
    X(PLIBC_EADDRINUSE, "Address already in use") \
    X(PLIBC_EADDRNOTAVAIL, "Cannot assign requested address") \
    X(PLIBC_ENETDOWN, "Network is down") \
    X(PLIBC_ENETUNREACH, "Network is unreachable") \
    X(PLIBC_ENETRESET, "Network dropped connection on reset") \
    X(PLIBC_ECONNABORTED, "Software caused connection abort") \
    X(PLIBC_ECONNRESET, "Connection reset by peer") \
    X(PLIBC_ENOBUFS, "No buffer space available") \
    X(PLIBC_EISCONN, "Transport endpoint is already connected") \
    X(PLIBC_ENOTCONN, "Transport endpoint is not connected") \
    X(PLIBC_ETIMEDOUT, "Connection timed out") \
    X(PLIBC_ECONNREFUSED, "Connection refused") \
    X(PLIBC_EHOSTUNREACH, "No route to host") \
    X(PLIBC_EALREADY, "Operation already in progress") \
    X(PLIBC_EINPROGRESS, "Operation now in progress") \
    X(PLIBC_ESTALE, "Stale file handle") \
    X(PLIBC_EDQUOT, "Disk quota exceeded") \
    X(PLIBC_ECANCELED, "Operation canceled") \
    X(PLIBC_EOWNERDEAD, "Owner died") \
    X(PLIBC_ENOTRECOVERABLE, "State not recoverable")

static const uint8_t strerror_codes[] = {
#define ERRSTR_CODE(code, msg) (uint8_t)(code),
    PLIBC_ERRSTR_LIST(ERRSTR_CODE)
#undef ERRSTR_CODE
};

static const char strerror_strings[] =
#define ERRSTR_MSG(code, msg) msg "\0"
    PLIBC_ERRSTR_LIST(ERRSTR_MSG)
#undef ERRSTR_MSG
;

const char *plibc_strerror_text(int errnum)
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

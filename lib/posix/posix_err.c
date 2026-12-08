#include "lib/posix/posix_core.h"

int micros_posix_errno_from_pm(enum micros_pm_result result)
{
    switch (result) {
    case MICROS_PM_RESULT_OK:
        return 0;
    case MICROS_PM_RESULT_BAD_TYPE:
        return MICROS_POSIX_ENOSYS;
    case MICROS_PM_RESULT_BAD_VERSION:
    case MICROS_PM_RESULT_MALFORMED:
        return MICROS_POSIX_EINVAL;
    case MICROS_PM_RESULT_CALLER:
    case MICROS_PM_RESULT_STATE:
        return MICROS_POSIX_EPERM;
    case MICROS_PM_RESULT_BUSY:
        return MICROS_POSIX_EBUSY;
    case MICROS_PM_RESULT_NO_CHILD:
        return MICROS_POSIX_ECHILD;
    case MICROS_PM_RESULT_NO_SPACE:
        return MICROS_POSIX_ENOMEM;
    case MICROS_PM_RESULT_NOT_FOUND:
        return MICROS_POSIX_ESRCH;
    case MICROS_PM_RESULT_ACCESS:
        return MICROS_POSIX_EPERM;
    case MICROS_PM_RESULT_EXECUTABLE:
        return MICROS_POSIX_ENOEXEC;
    case MICROS_PM_RESULT_TOO_BIG:
        return MICROS_POSIX_E2BIG;
    case MICROS_PM_RESULT_GRANT:
        return MICROS_POSIX_EFAULT;
    case MICROS_PM_RESULT_IO:
        return MICROS_POSIX_EIO;
    case MICROS_PM_RESULT_DESCRIPTOR:
        return MICROS_POSIX_EBADF;
    case MICROS_PM_RESULT_INTERRUPTED:
        return MICROS_POSIX_EINTR;
    case MICROS_PM_RESULT_NOT_TTY:
        return MICROS_POSIX_ENOTTY;
    }
    return MICROS_POSIX_EINVAL;
}

int micros_posix_errno_from_vfs(enum micros_vfs_result result)
{
    switch (result) {
    case MICROS_VFS_RESULT_OK:
        return 0;
    case MICROS_VFS_RESULT_BAD_TYPE:
        return MICROS_POSIX_ENOSYS;
    case MICROS_VFS_RESULT_BAD_VERSION:
    case MICROS_VFS_RESULT_MALFORMED:
        return MICROS_POSIX_EINVAL;
    case MICROS_VFS_RESULT_CALLER:
    case MICROS_VFS_RESULT_STATE:
        return MICROS_POSIX_EINVAL;
    case MICROS_VFS_RESULT_BUSY:
        return MICROS_POSIX_EBUSY;
    case MICROS_VFS_RESULT_NOT_FOUND:
        return MICROS_POSIX_ENOENT;
    case MICROS_VFS_RESULT_EXISTS:
        return MICROS_POSIX_EEXIST;
    case MICROS_VFS_RESULT_NOT_DIRECTORY:
        return MICROS_POSIX_ENOTDIR;
    case MICROS_VFS_RESULT_IS_DIRECTORY:
        return MICROS_POSIX_EISDIR;
    case MICROS_VFS_RESULT_DESCRIPTOR:
        return MICROS_POSIX_EBADF;
    case MICROS_VFS_RESULT_DESCRIPTOR_LIMIT:
        return MICROS_POSIX_EMFILE;
    case MICROS_VFS_RESULT_OPEN_FILE_LIMIT:
        return MICROS_POSIX_ENFILE;
    case MICROS_VFS_RESULT_ACCESS:
        return MICROS_POSIX_EACCES;
    case MICROS_VFS_RESULT_NO_SPACE:
        return MICROS_POSIX_ENOSPC;
    case MICROS_VFS_RESULT_RANGE:
        return MICROS_POSIX_ERANGE;
    case MICROS_VFS_RESULT_GRANT:
        return MICROS_POSIX_EFAULT;
    case MICROS_VFS_RESULT_NOT_SUPPORTED:
        return MICROS_POSIX_ENOTSUP;
    case MICROS_VFS_RESULT_IO:
        return MICROS_POSIX_EIO;
    case MICROS_VFS_RESULT_NO_DEVICE:
        return MICROS_POSIX_ENXIO;
    case MICROS_VFS_RESULT_AGAIN:
        return MICROS_POSIX_EAGAIN;
    case MICROS_VFS_RESULT_BROKEN_PIPE:
        return MICROS_POSIX_EPIPE;
    case MICROS_VFS_RESULT_NOT_SEEKABLE:
        return MICROS_POSIX_ESPIPE;
    case MICROS_VFS_RESULT_NOT_EMPTY:
        return MICROS_POSIX_ENOTEMPTY;
    case MICROS_VFS_RESULT_INTERRUPTED:
        return MICROS_POSIX_EINTR;
    case MICROS_VFS_RESULT_NOT_TTY:
        return MICROS_POSIX_ENOTTY;
    case MICROS_VFS_RESULT_TIMED_WAIT:
    case MICROS_VFS_RESULT_TRY_DRAIN:
        return MICROS_POSIX_EAGAIN;
    case MICROS_VFS_RESULT_LOOP:
        return MICROS_POSIX_ELOOP;
    case MICROS_VFS_RESULT_DEADLK:
        return MICROS_POSIX_EDEADLK;
    case MICROS_VFS_RESULT_NO_LOCKS:
        return MICROS_POSIX_ENOLCK;
    case MICROS_VFS_RESULT_OVERFLOW:
        return MICROS_POSIX_EOVERFLOW;
    case MICROS_VFS_RESULT_NOT_SOCK:
        return MICROS_POSIX_ENOTSOCK;
    case MICROS_VFS_RESULT_DEST_ADDR_REQ:
        return MICROS_POSIX_EDESTADDRREQ;
    case MICROS_VFS_RESULT_MSG_SIZE:
        return MICROS_POSIX_EMSGSIZE;
    case MICROS_VFS_RESULT_PROTO_TYPE:
        return MICROS_POSIX_EPROTOTYPE;
    case MICROS_VFS_RESULT_NO_PROTO_OPT:
        return MICROS_POSIX_ENOPROTOOPT;
    case MICROS_VFS_RESULT_PROTO_NO_SUPPORT:
        return MICROS_POSIX_EPROTONOSUPPORT;
    case MICROS_VFS_RESULT_SOCKT_NO_SUPPORT:
        return MICROS_POSIX_ESOCKTNOSUPPORT;
    case MICROS_VFS_RESULT_AF_NO_SUPPORT:
        return MICROS_POSIX_EAFNOSUPPORT;
    case MICROS_VFS_RESULT_ADDR_IN_USE:
        return MICROS_POSIX_EADDRINUSE;
    case MICROS_VFS_RESULT_ADDR_NOT_AVAIL:
        return MICROS_POSIX_EADDRNOTAVAIL;
    case MICROS_VFS_RESULT_NET_DOWN:
        return MICROS_POSIX_ENETDOWN;
    case MICROS_VFS_RESULT_NET_UNREACH:
        return MICROS_POSIX_ENETUNREACH;
    case MICROS_VFS_RESULT_CONN_ABORTED:
        return MICROS_POSIX_ECONNABORTED;
    case MICROS_VFS_RESULT_CONN_RESET:
        return MICROS_POSIX_ECONNRESET;
    case MICROS_VFS_RESULT_NO_BUFS:
        return MICROS_POSIX_ENOBUFS;
    case MICROS_VFS_RESULT_IS_CONN:
        return MICROS_POSIX_EISCONN;
    case MICROS_VFS_RESULT_NOT_CONN:
        return MICROS_POSIX_ENOTCONN;
    case MICROS_VFS_RESULT_CONN_REFUSED:
        return MICROS_POSIX_ECONNREFUSED;
    case MICROS_VFS_RESULT_HOST_UNREACH:
        return MICROS_POSIX_EHOSTUNREACH;
    case MICROS_VFS_RESULT_ALREADY:
        return MICROS_POSIX_EALREADY;
    case MICROS_VFS_RESULT_IN_PROGRESS:
        return MICROS_POSIX_EINPROGRESS;
    }
    return MICROS_POSIX_EINVAL;
}

int micros_posix_errno_from_vm(enum micros_vm_user_result result)
{
    switch (result) {
    case MICROS_VM_USER_RESULT_OK:
        return 0;
    case MICROS_VM_USER_RESULT_BAD_TYPE:
        return MICROS_POSIX_ENOSYS;
    case MICROS_VM_USER_RESULT_BAD_VERSION:
    case MICROS_VM_USER_RESULT_MALFORMED:
    case MICROS_VM_USER_RESULT_RANGE:
    case MICROS_VM_USER_RESULT_EXISTS:
        return MICROS_POSIX_EINVAL;
    case MICROS_VM_USER_RESULT_NOT_MAPPED:
        return MICROS_POSIX_ENOMEM;
    case MICROS_VM_USER_RESULT_CALLER:
    case MICROS_VM_USER_RESULT_STATE:
    case MICROS_VM_USER_RESULT_ACCESS:
        return MICROS_POSIX_EACCES;
    case MICROS_VM_USER_RESULT_NO_SPACE:
        return MICROS_POSIX_ENOMEM;
    }
    return MICROS_POSIX_EINVAL;
}

int micros_posix_errno_from_client(enum micros_application_client_error error)
{
    switch (error) {
    case MICROS_APPLICATION_CLIENT_OK:
        return 0;
    case MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT:
        return MICROS_POSIX_EINVAL;
    case MICROS_APPLICATION_CLIENT_ERROR_RUNTIME:
    case MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL:
    case MICROS_APPLICATION_CLIENT_ERROR_INVARIANT:
        return MICROS_POSIX_EIO;
    }
    return MICROS_POSIX_EIO;
}

const char *micros_posix_strerror_text(int errnum)
{
    switch (errnum) {
    case 0: return "Success";
    case MICROS_POSIX_EPERM: return "Operation not permitted";
    case MICROS_POSIX_ENOENT: return "No such file or directory";
    case MICROS_POSIX_ESRCH: return "No such process";
    case MICROS_POSIX_EINTR: return "Interrupted system call";
    case MICROS_POSIX_EIO: return "Input/output error";
    case MICROS_POSIX_ENXIO: return "No such device or address";
    case MICROS_POSIX_E2BIG: return "Argument list too long";
    case MICROS_POSIX_ENOEXEC: return "Exec format error";
    case MICROS_POSIX_EBADF: return "Bad file descriptor";
    case MICROS_POSIX_ECHILD: return "No child processes";
    case MICROS_POSIX_EAGAIN: return "Resource temporarily unavailable";
    case MICROS_POSIX_ENOMEM: return "Cannot allocate memory";
    case MICROS_POSIX_EACCES: return "Permission denied";
    case MICROS_POSIX_EFAULT: return "Bad address";
    case MICROS_POSIX_EBUSY: return "Device or resource busy";
    case MICROS_POSIX_EEXIST: return "File exists";
    case MICROS_POSIX_EXDEV: return "Invalid cross-device link";
    case MICROS_POSIX_ENODEV: return "No such device";
    case MICROS_POSIX_ENOTDIR: return "Not a directory";
    case MICROS_POSIX_EISDIR: return "Is a directory";
    case MICROS_POSIX_EINVAL: return "Invalid argument";
    case MICROS_POSIX_ENFILE: return "Too many open files in system";
    case MICROS_POSIX_EMFILE: return "Too many open files";
    case MICROS_POSIX_ENOTTY: return "Inappropriate ioctl for device";
    case MICROS_POSIX_EFBIG: return "File too large";
    case MICROS_POSIX_ENOSPC: return "No space left on device";
    case MICROS_POSIX_ESPIPE: return "Illegal seek";
    case MICROS_POSIX_EROFS: return "Read-only file system";
    case MICROS_POSIX_EMLINK: return "Too many links";
    case MICROS_POSIX_EPIPE: return "Broken pipe";
    case MICROS_POSIX_EDOM: return "Numerical argument out of domain";
    case MICROS_POSIX_ERANGE: return "Numerical result out of range";
    case MICROS_POSIX_EDEADLK: return "Resource deadlock avoided";
    case MICROS_POSIX_ENAMETOOLONG: return "File name too long";
    case MICROS_POSIX_ENOLCK: return "No locks available";
    case MICROS_POSIX_ENOSYS: return "Function not implemented";
    case MICROS_POSIX_ENOTEMPTY: return "Directory not empty";
    case MICROS_POSIX_ELOOP: return "Too many levels of symbolic links";
    case MICROS_POSIX_EOVERFLOW: return "Value too large for defined data type";
    case MICROS_POSIX_ENOTSOCK: return "Socket operation on non-socket";
    case MICROS_POSIX_EDESTADDRREQ: return "Destination address required";
    case MICROS_POSIX_EMSGSIZE: return "Message too long";
    case MICROS_POSIX_EPROTOTYPE: return "Protocol wrong type for socket";
    case MICROS_POSIX_ENOPROTOOPT: return "Protocol not available";
    case MICROS_POSIX_EPROTONOSUPPORT: return "Protocol not supported";
    case MICROS_POSIX_ESOCKTNOSUPPORT: return "Socket type not supported";
    case MICROS_POSIX_ENOTSUP: return "Operation not supported";
    case MICROS_POSIX_EAFNOSUPPORT: return "Address family not supported by protocol";
    case MICROS_POSIX_EADDRINUSE: return "Address already in use";
    case MICROS_POSIX_EADDRNOTAVAIL: return "Cannot assign requested address";
    case MICROS_POSIX_ENETDOWN: return "Network is down";
    case MICROS_POSIX_ENETUNREACH: return "Network is unreachable";
    case MICROS_POSIX_ECONNABORTED: return "Software caused connection abort";
    case MICROS_POSIX_ECONNRESET: return "Connection reset by peer";
    case MICROS_POSIX_ENOBUFS: return "No buffer space available";
    case MICROS_POSIX_EISCONN: return "Transport endpoint is already connected";
    case MICROS_POSIX_ENOTCONN: return "Transport endpoint is not connected";
    case MICROS_POSIX_ETIMEDOUT: return "Connection timed out";
    case MICROS_POSIX_ECONNREFUSED: return "Connection refused";
    case MICROS_POSIX_EHOSTUNREACH: return "No route to host";
    case MICROS_POSIX_EALREADY: return "Operation already in progress";
    case MICROS_POSIX_EINPROGRESS: return "Operation now in progress";
    default: return "Unknown error";
    }
}

#include "servers/vfs/vfs_service_core.h"
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
#include "tests/qemu/tty_output_drain.h"
#endif

#include <stddef.h>
#include <stdint.h>

#include "lib/runtime/memory.h"
#include "lib/vfs/vfs_protocol.h"
#include "micros/init_shell_bootstrap.h"

enum {
    VFS_VM_SERVICE_ID = 2,
    VFS_PM_SERVICE_ID = 3,
};

static void clear_bytes(void *storage, size_t size)
{
    (void)micros_runtime_memset(storage, 0, size);
}

static void vfs_svc_copy_bytes(void *destination, const void *source, size_t size)
{
    if (destination != source) {
        (void)micros_runtime_memcpy(destination, source, size);
    }
}

static bool bytes_are_zero(const uint8_t *bytes, size_t size)
{
    while (size >= 8U) {
        if ((bytes[0] | bytes[1] | bytes[2] | bytes[3]
             | bytes[4] | bytes[5] | bytes[6] | bytes[7]) != 0U) {
            return false;
        }
        bytes += 8U;
        size -= 8U;
    }
    while (size != 0U) {
        if (*bytes++ != 0U) {
            return false;
        }
        --size;
    }
    return true;
}

static uint32_t read_u32_le(const uint8_t *bytes)
{
    return (
        (uint32_t)bytes[0]
        | (uint32_t)bytes[1] << 8
        | (uint32_t)bytes[2] << 16
        | (uint32_t)bytes[3] << 24
    );
}

static uint64_t read_u64_le(const uint8_t *bytes)
{
    uint64_t value = 0;
    size_t index;

    for (index = 0; index < 8; ++index) {
        value |= (uint64_t)bytes[index] << (index * 8);
    }
    return value;
}

static void write_u32_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void write_u64_le(uint8_t *bytes, uint64_t value)
{
    size_t index;

    for (index = 0; index < 8; ++index) {
        bytes[index] = (uint8_t)(value >> (index * 8));
    }
}

static bool endpoint_is_canonical(micros_endpoint_t endpoint)
{
    uint32_t slot_mask =
        (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1;
    uint32_t generation = endpoint >> MICROS_ENDPOINT_SLOT_BITS;

    return (
        endpoint != MICROS_ENDPOINT_NONE
        && endpoint != MICROS_ENDPOINT_ANY
        && (endpoint & slot_mask) < MICROS_PROCESS_CAPACITY
        && generation != 0
        && generation <= MICROS_ENDPOINT_GENERATION_MAX
    );
}

static bool vfs_control_command_is_defined(
    enum micros_vfs_control_command command
)
{
    return (
        command >= MICROS_VFS_CONTROL_PREPARE_IMAGE
        && command <= MICROS_VFS_CONTROL_SYNC_CONTAINER
    );
}

static bool vfs_control_result_is_defined(
    enum micros_vfs_control_result result
)
{
    return (
        result >= MICROS_VFS_CONTROL_RESULT_EXECUTABLE
        && result <= MICROS_VFS_CONTROL_RESULT_OK
    );
}

static bool ramfs_result_is_defined(enum micros_ramfs_result result)
{
    return (
        result >= MICROS_RAMFS_RESULT_SYMLINK
        && result <= MICROS_RAMFS_RESULT_OK
    );
}

static bool tty_result_is_defined(enum micros_tty_result result)
{
    return (
        result >= MICROS_TTY_RESULT_TIMED_WAIT
        && result <= MICROS_TTY_RESULT_OK
    );
}

static bool result_fields_are_zero(
    const struct micros_vfs_result_action *result
)
{
    return (
        result->descriptor == 0
        && result->mode == 0
        && result->transferred_count == 0
        && result->position == 0
        && result->uid == 0
        && result->gid == 0
    );
}

static uint32_t ramfs_message_type(
    enum micros_vfs_ramfs_operation operation
)
{
    switch (operation) {
    case MICROS_VFS_RAMFS_MOUNT:
        return MICROS_RAMFS_MESSAGE_MOUNT;
    case MICROS_VFS_RAMFS_LOOKUP:
        return MICROS_RAMFS_MESSAGE_LOOKUP;
    case MICROS_VFS_RAMFS_CREATE:
        return MICROS_RAMFS_MESSAGE_CREATE;
    case MICROS_VFS_RAMFS_MKDIR:
        return MICROS_RAMFS_MESSAGE_MKDIR;
    case MICROS_VFS_RAMFS_READ:
        return MICROS_RAMFS_MESSAGE_READ;
    case MICROS_VFS_RAMFS_WRITE:
        return MICROS_RAMFS_MESSAGE_WRITE;
    case MICROS_VFS_RAMFS_GETDENTS:
        return MICROS_RAMFS_MESSAGE_GETDENTS;
    case MICROS_VFS_RAMFS_PUTNODE:
        return MICROS_RAMFS_MESSAGE_PUTNODE;
    case MICROS_VFS_RAMFS_UNLINK:
        return MICROS_RAMFS_MESSAGE_UNLINK;
    case MICROS_VFS_RAMFS_RMDIR:
        return MICROS_RAMFS_MESSAGE_RMDIR;
    case MICROS_VFS_RAMFS_RENAME:
        return MICROS_RAMFS_MESSAGE_RENAME;
    case MICROS_VFS_RAMFS_TRUNCATE:
        return MICROS_RAMFS_MESSAGE_TRUNCATE;
    case MICROS_VFS_RAMFS_MKFIFO:
        return MICROS_RAMFS_MESSAGE_MKFIFO;
    case MICROS_VFS_RAMFS_MKSOCK:
        return MICROS_RAMFS_MESSAGE_MKSOCK;
    case MICROS_VFS_RAMFS_SETATTR:
        return MICROS_RAMFS_MESSAGE_SETATTR;
    case MICROS_VFS_RAMFS_SYMLINK:
        return MICROS_RAMFS_MESSAGE_SYMLINK;
    case MICROS_VFS_RAMFS_READLINK:
        return MICROS_RAMFS_MESSAGE_READLINK;
    case MICROS_VFS_RAMFS_STATVFS:
        return MICROS_RAMFS_MESSAGE_STATVFS;
    case MICROS_VFS_RAMFS_STAT_META:
        return MICROS_RAMFS_MESSAGE_STAT;
    case MICROS_VFS_RAMFS_LINK:
    case MICROS_VFS_RAMFS_FSYNC:
    case MICROS_VFS_RAMFS_UNMOUNT:
    case MICROS_VFS_RAMFS_SWAP_MAP:
    case MICROS_VFS_RAMFS_SWAP_UNPIN:
        return 0;
    }
    return 0;
}

static uint32_t tty_message_type(
    enum micros_vfs_tty_operation operation
)
{
    switch (operation) {
    case MICROS_VFS_TTY_SUBMIT_READ:
        return MICROS_TTY_MESSAGE_SUBMIT_READ;
    case MICROS_VFS_TTY_SUBMIT_WRITE:
        return MICROS_TTY_MESSAGE_SUBMIT_WRITE;
    case MICROS_VFS_TTY_CANCEL:
        return MICROS_TTY_MESSAGE_CANCEL;
    case MICROS_VFS_TTY_COLLECT:
        return MICROS_TTY_MESSAGE_COLLECT;
    case MICROS_VFS_TTY_GET_TERMIOS:
        return MICROS_TTY_MESSAGE_GET_TERMIOS;
    case MICROS_VFS_TTY_SET_TERMIOS:
        return MICROS_TTY_MESSAGE_SET_TERMIOS;
    case MICROS_VFS_TTY_FLUSH:
        return MICROS_TTY_MESSAGE_FLUSH;
    case MICROS_VFS_TTY_GET_WINSIZE:
        return MICROS_TTY_MESSAGE_GET_WINSIZE;
    case MICROS_VFS_TTY_SET_WINSIZE:
        return MICROS_TTY_MESSAGE_SET_WINSIZE;
    case MICROS_VFS_TTY_DRAIN:
        return MICROS_TTY_MESSAGE_DRAIN;
    case MICROS_VFS_TTY_FLOW:
        return MICROS_TTY_MESSAGE_FLOW;
    case MICROS_VFS_TTY_CLOCK:
        return MICROS_TTY_MESSAGE_CLOCK;
    case MICROS_VFS_TTY_POLL:
        return MICROS_TTY_MESSAGE_POLL;
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    case MICROS_VFS_TTY_TEST_DRAIN:
        return MICROS_TTY_TEST_MESSAGE_DRAIN;
#endif
    }
    return 0;
}

static bool ramfs_mode_is_canonical(
    uint32_t mode,
    uint32_t type
)
{
    return (
        (mode & MICROS_RAMFS_MODE_TYPE_MASK) == type
        && (
            mode
            & ~(
                MICROS_RAMFS_MODE_TYPE_MASK
                | MICROS_RAMFS_MODE_PERMISSIONS
            )
        ) == 0
    );
}

static bool ramfs_request_is_exact(
    const struct micros_vfs_ramfs_request *request
)
{
    if (request == NULL) {
        return false;
    }
    switch (request->operation) {
    case MICROS_VFS_RAMFS_MOUNT:
    case MICROS_VFS_RAMFS_STATVFS:
        return (
            request->node == 0
            && request->start == 0
            && request->root == 0
            && request->file_offset == 0
            && request->cursor == 0
            && request->grant_offset == 0
            && request->mode == 0
            && request->grant == 0
            && request->length == 0
            && request->count == 0
        );
    case MICROS_VFS_RAMFS_LOOKUP:
        return (
            request->node == 0
            && request->start != 0
            && request->root != 0
            && request->file_offset == 0
            && request->cursor == 0
            && request->mode == 0
            && request->grant != 0
            && request->grant != MICROS_GRANT_NONE
            && request->length >= 2
            && request->length <= MICROS_RAMFS_PATH_MAX
            && request->count == 0
        );
    case MICROS_VFS_RAMFS_CREATE:
    case MICROS_VFS_RAMFS_MKDIR:
    case MICROS_VFS_RAMFS_MKFIFO:
    case MICROS_VFS_RAMFS_MKSOCK:
        return (
            request->node != 0
            && request->start == 0
            && request->root == 0
            && request->file_offset == 0
            && request->cursor == 0
            && ramfs_mode_is_canonical(
                request->mode,
                request->operation == MICROS_VFS_RAMFS_CREATE
                    ? MICROS_RAMFS_MODE_REGULAR
                    : (request->operation == MICROS_VFS_RAMFS_MKDIR
                        ? MICROS_RAMFS_MODE_DIRECTORY
                        : (request->operation == MICROS_VFS_RAMFS_MKFIFO
                            ? MICROS_RAMFS_MODE_FIFO
                            : MICROS_RAMFS_MODE_SOCKET))
            )
            && request->grant != 0
            && request->grant != MICROS_GRANT_NONE
            && request->length >= 2
            && request->length <= MICROS_RAMFS_NAME_MAX + 1
            && request->count == 0
        );
    case MICROS_VFS_RAMFS_UNLINK:
    case MICROS_VFS_RAMFS_RMDIR:
        return (
            request->node != 0
            && request->start == 0
            && request->root == 0
            && request->file_offset == 0
            && request->cursor == 0
            && request->mode == 0
            && request->grant != 0
            && request->grant != MICROS_GRANT_NONE
            && request->length >= 2
            && request->length <= MICROS_RAMFS_NAME_MAX + 1
            && request->count == 0
        );
    case MICROS_VFS_RAMFS_RENAME:
        return (
            request->node == 0
            && request->start != 0
            && request->root != 0
            && request->file_offset == 0
            && request->cursor == 0
            && request->mode == 0
            && request->grant != 0
            && request->grant != MICROS_GRANT_NONE
            && request->length >= 2
            && request->length <= MICROS_RAMFS_NAME_MAX + 1
            && request->count >= 2
            && request->count <= MICROS_RAMFS_NAME_MAX + 1
        );
    case MICROS_VFS_RAMFS_TRUNCATE:
        return (
            request->node != 0
            && request->start == 0
            && request->root == 0
            && request->file_offset <= MICROS_RAMFS_FILE_SIZE_MAX
            && request->cursor == 0
            && request->grant_offset == 0
            && request->mode == 0
            && request->grant == 0
            && request->length == 0
            && request->count == 0
        );
    case MICROS_VFS_RAMFS_SETATTR:
        return (
            request->node != 0
            && request->start == 0
            && request->root == 0
            && request->file_offset == 0
            && request->cursor == 0
            && request->grant_offset == 0
            && request->grant == 0
            && request->length == 0
            && request->count == 0
            && (request->attr_mask & ~MICROS_RAMFS_SETATTR_ALL_MASK) == 0
            && ((request->attr_mask & MICROS_RAMFS_SETATTR_MODE) != 0
                ? (request->mode & ~MICROS_RAMFS_MODE_PERMISSIONS) == 0
                : request->mode == 0)
            && ((request->attr_mask & MICROS_RAMFS_SETATTR_UID) != 0 || request->uid == 0)
            && ((request->attr_mask & MICROS_RAMFS_SETATTR_GID) != 0 || request->gid == 0)
            && ((request->attr_mask & MICROS_RAMFS_SETATTR_ATIME) != 0 || request->atime_ns == 0)
            && ((request->attr_mask & MICROS_RAMFS_SETATTR_MTIME) != 0 || request->mtime_ns == 0)
            && ((request->attr_mask & MICROS_RAMFS_SETATTR_CTIME) != 0 || request->ctime_ns == 0)
            && ((request->attr_mask & MICROS_RAMFS_SETATTR_CTIME) == 0
                || (request->attr_mask
                    & (MICROS_RAMFS_SETATTR_MODE | MICROS_RAMFS_SETATTR_UID | MICROS_RAMFS_SETATTR_GID)) == 0)
        );
    case MICROS_VFS_RAMFS_STAT_META:
        return (
            request->node != 0
            && request->start == 0
            && request->root == 0
            && request->file_offset == 0
            && request->cursor == 0
            && request->grant_offset == 0
            && request->mode == 0
            && request->uid == 0
            && request->gid == 0
            && request->attr_mask == 0
            && request->atime_ns == 0
            && request->mtime_ns == 0
            && request->ctime_ns == 0
            && request->grant == 0
            && request->length == 0
            && request->count == 0
        );
    case MICROS_VFS_RAMFS_SYMLINK:
        return (
            request->node != 0
            && request->start == 0
            && request->root == 0
            && request->file_offset == 0
            && request->cursor == 0
            && request->mode == 0
            && request->grant != 0
            && request->grant != MICROS_GRANT_NONE
            && request->length >= 2
            && request->length <= MICROS_RAMFS_NAME_MAX + 1
            && request->count >= 1
            && request->count <= MICROS_RAMFS_SYMLINK_MAX
        );
    case MICROS_VFS_RAMFS_READLINK:
        return (
            request->node != 0
            && request->start == 0
            && request->root == 0
            && request->file_offset == 0
            && request->cursor == 0
            && request->mode == 0
            && request->grant != 0
            && request->grant != MICROS_GRANT_NONE
            && request->length == 0
            && request->count >= 1
            && request->count <= MICROS_RAMFS_TRANSFER_MAX
        );
    case MICROS_VFS_RAMFS_LINK:
    case MICROS_VFS_RAMFS_FSYNC:
    case MICROS_VFS_RAMFS_UNMOUNT:
    case MICROS_VFS_RAMFS_SWAP_MAP:
    case MICROS_VFS_RAMFS_SWAP_UNPIN:
        return false;
    case MICROS_VFS_RAMFS_READ:
    case MICROS_VFS_RAMFS_WRITE:
        return (
            request->node != 0
            && request->start == 0
            && request->root == 0
            && request->cursor == 0
            && request->mode == 0
            && request->grant != 0
            && request->grant != MICROS_GRANT_NONE
            && request->length == 0
            && request->count >= 1
            && request->count <= MICROS_RAMFS_TRANSFER_MAX
        );
    case MICROS_VFS_RAMFS_GETDENTS:
        return (
            request->node != 0
            && request->start == 0
            && request->root == 0
            && request->file_offset == 0
            && request->cursor <= MICROS_RAMFS_DIRECTORY_CURSOR_END
            && request->mode == 0
            && request->grant != 0
            && request->grant != MICROS_GRANT_NONE
            && request->length == 0
            && request->count
                >= MICROS_RAMFS_DIRECTORY_RECORD_SIZE
            && request->count <= MICROS_RAMFS_TRANSFER_MAX
            && request->count
                % MICROS_RAMFS_DIRECTORY_RECORD_SIZE == 0
        );
    case MICROS_VFS_RAMFS_PUTNODE:
        return (
            request->node != 0
            && request->start == 0
            && request->root == 0
            && request->file_offset == 0
            && request->cursor == 0
            && request->grant_offset == 0
            && request->mode == 0
            && request->grant == 0
            && request->length == 0
            && request->count != 0
        );
    }
    return false;
}

static bool ramfs_response_fields_are_exact(
    const struct micros_vfs_ramfs_request *request,
    const struct micros_vfs_ramfs_response *response
)
{
    if (
        request == NULL
        || response == NULL
        || response->result != MICROS_RAMFS_RESULT_OK
    ) {
        return false;
    }
    switch (request->operation) {
    case MICROS_VFS_RAMFS_MOUNT:
        return (
            response->node != 0
            && response->file_size == 0
            && response->count == 0
            && ramfs_mode_is_canonical(
                response->mode,
                MICROS_RAMFS_MODE_DIRECTORY
            )
        );
    case MICROS_VFS_RAMFS_LOOKUP:
    case MICROS_VFS_RAMFS_SETATTR:
        return (
            response->node != 0
            && response->count == 0
            && (
                ramfs_mode_is_canonical(
                    response->mode,
                    MICROS_RAMFS_MODE_REGULAR
                )
                || ramfs_mode_is_canonical(
                    response->mode,
                    MICROS_RAMFS_MODE_DIRECTORY
                )
                || ramfs_mode_is_canonical(
                    response->mode,
                    MICROS_RAMFS_MODE_FIFO
                )
                || ramfs_mode_is_canonical(
                    response->mode,
                    MICROS_RAMFS_MODE_SOCKET
                )
                || ramfs_mode_is_canonical(
                    response->mode,
                    MICROS_RAMFS_MODE_SYMLINK
                )
            )
        );
    case MICROS_VFS_RAMFS_STAT_META:
        return (
            ramfs_mode_is_canonical(response->mode, MICROS_RAMFS_MODE_REGULAR)
            || ramfs_mode_is_canonical(response->mode, MICROS_RAMFS_MODE_DIRECTORY)
            || ramfs_mode_is_canonical(response->mode, MICROS_RAMFS_MODE_FIFO)
            || ramfs_mode_is_canonical(response->mode, MICROS_RAMFS_MODE_SOCKET)
            || ramfs_mode_is_canonical(response->mode, MICROS_RAMFS_MODE_SYMLINK)
        );
    case MICROS_VFS_RAMFS_CREATE:
        return (
            response->node != 0
            && response->file_size == 0
            && response->count == 0
            && ramfs_mode_is_canonical(
                response->mode,
                MICROS_RAMFS_MODE_REGULAR
            )
        );
    case MICROS_VFS_RAMFS_MKDIR:
    case MICROS_VFS_RAMFS_MKFIFO:
    case MICROS_VFS_RAMFS_MKSOCK:
    case MICROS_VFS_RAMFS_SYMLINK:
    case MICROS_VFS_RAMFS_PUTNODE:
    case MICROS_VFS_RAMFS_UNLINK:
    case MICROS_VFS_RAMFS_RMDIR:
    case MICROS_VFS_RAMFS_RENAME:
        return (
            response->node == 0
            && response->file_size == 0
            && response->position == 0
            && response->count == 0
            && response->mode == 0
        );
    case MICROS_VFS_RAMFS_READLINK:
        return (
            response->node == 0
            && response->file_size == 0
            && response->position == 0
            && response->count >= 1
            && response->count <= MICROS_RAMFS_SYMLINK_MAX
            && response->count <= request->count
            && response->mode == 0
        );
    case MICROS_VFS_RAMFS_TRUNCATE:
        return (
            response->node == 0
            && response->file_size == request->file_offset
            && response->position == 0
            && response->count == 0
            && response->mode == 0
        );
    case MICROS_VFS_RAMFS_LINK:
    case MICROS_VFS_RAMFS_FSYNC:
    case MICROS_VFS_RAMFS_UNMOUNT:
    case MICROS_VFS_RAMFS_SWAP_MAP:
    case MICROS_VFS_RAMFS_SWAP_UNPIN:
        return false;
    case MICROS_VFS_RAMFS_READ:
    case MICROS_VFS_RAMFS_WRITE:
        return (
            response->node == 0
            && response->count <= MICROS_RAMFS_TRANSFER_MAX
            && response->mode == 0
        );
    case MICROS_VFS_RAMFS_GETDENTS:
        return (
            response->node == 0
            && response->file_size == 0
            && response->count <= MICROS_RAMFS_TRANSFER_MAX
            && response->count
                % MICROS_RAMFS_DIRECTORY_RECORD_SIZE == 0
            && response->mode == 0
        );
    case MICROS_VFS_RAMFS_STATVFS: {
        uint32_t bsize = (uint32_t)response->node;
        uint32_t blocks = (uint32_t)(response->node >> 32);
        uint32_t bfree = (uint32_t)response->file_size;
        uint32_t bavail = (uint32_t)(response->file_size >> 32);
        uint32_t files = (uint32_t)response->position;
        uint32_t ffree = (uint32_t)(response->position >> 32);

        return (
            bsize != 0
            && bfree <= blocks
            && bavail <= blocks
            && ffree <= files
            && response->count != 0
            && (response->mode & UINT32_C(0xffff)) != 0
        );
    }
    }
    return false;
}

static bool tty_request_is_exact(
    const struct micros_vfs_tty_request *request
)
{
    if (request == NULL || request->request_id == 0
        || (request->operation != MICROS_VFS_TTY_SUBMIT_READ && request->deadline != 0)
        || (request->deadline == 0 && request->interval != 0)) {
        return false;
    }
    switch (request->operation) {
    case MICROS_VFS_TTY_SUBMIT_READ:
        return request->count >= 1 && request->count <= MICROS_TTY_TRANSFER_MAX
            && (request->flags & ~(MICROS_TTY_READ_FLAG_NONBLOCK | MICROS_TTY_READ_FLAG_DEADLINE)) == 0
            && ((request->flags & MICROS_TTY_READ_FLAG_DEADLINE) != 0
                ? (request->deadline != 0 && (request->flags & MICROS_TTY_READ_FLAG_NONBLOCK) != 0)
                : request->deadline == 0);
    case MICROS_VFS_TTY_SUBMIT_WRITE:
        return request->count >= 1 && request->count <= MICROS_TTY_TRANSFER_MAX && request->flags == 0
            && request->deadline == 0;
    case MICROS_VFS_TTY_GET_TERMIOS:
    case MICROS_VFS_TTY_SET_TERMIOS:
        return request->count == sizeof(struct micros_termios_wire)
            && request->grant != 0 && request->grant != MICROS_GRANT_NONE
            && request->flags <= (request->operation == MICROS_VFS_TTY_GET_TERMIOS
                                  ? 0 : MICROS_TERMIOS_TCSAFLUSH);
    case MICROS_VFS_TTY_FLUSH:
        return request->grant == 0 && request->count == 0 && request->flags <= MICROS_TERMIOS_TCIOFLUSH;
    case MICROS_VFS_TTY_FLOW:
        return request->grant == 0 && request->count == 0 && request->flags <= MICROS_TERMIOS_TCION;
    case MICROS_VFS_TTY_SET_WINSIZE:
        return request->grant == 0 && request->flags == 0;
    case MICROS_VFS_TTY_CANCEL:
    case MICROS_VFS_TTY_COLLECT:
    case MICROS_VFS_TTY_GET_WINSIZE:
    case MICROS_VFS_TTY_DRAIN:
    case MICROS_VFS_TTY_CLOCK:
    case MICROS_VFS_TTY_POLL:
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    case MICROS_VFS_TTY_TEST_DRAIN:
#endif
        return request->grant == 0 && request->count == 0 && request->flags == 0;
    }
    return false;
}

static bool validate_configuration_shape(
    const volatile struct micros_bootstrap_service_config *config,
    size_t service_count,
    uint32_t filesystem_service_id,
    struct micros_vfs_service_endpoints *endpoints
)
{
    struct micros_vfs_service_endpoints selected;
    size_t index;
    size_t other;

    clear_bytes(&selected, sizeof(selected));

    if (
        config == NULL
        || endpoints == NULL
        || config->version != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || config->manifest_version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || config->service_id != MICROS_VFS_SERVICE_ID
        || config->service_count != service_count
        || config->self_endpoint
            != config->services[MICROS_VFS_SERVICE_ID - 1].endpoint
        || config->launcher_endpoint != config->services[0].endpoint
        || config->manifest_view_address != 0
    ) {
        return false;
    }
    for (index = 0; index < service_count; ++index) {
        const volatile struct micros_bootstrap_service_endpoint *service =
            &config->services[index];

        if (
            service->service_id != index + 1
            || !endpoint_is_canonical(service->endpoint)
        ) {
            return false;
        }
        for (other = 0; other < index; ++other) {
            if (
                service->endpoint
                    == config->services[other].endpoint
            ) {
                return false;
            }
        }
    }
    for (
        index = service_count;
        index < MICROS_BOOTSTRAP_SERVICE_CAPACITY;
        ++index
    ) {
        if (
            config->services[index].service_id != 0
            || config->services[index].endpoint != 0
        ) {
            return false;
        }
    }
    for (
        index = 0;
        index < sizeof(config->reserved) / sizeof(config->reserved[0]);
        ++index
    ) {
        if (config->reserved[index] != 0) {
            return false;
        }
    }
    selected.launcher = config->services[0].endpoint;
    selected.vm =
        config->services[VFS_VM_SERVICE_ID - 1].endpoint;
    selected.pm =
        config->services[VFS_PM_SERVICE_ID - 1].endpoint;
    selected.tty = config->services[MICROS_TTY_SERVICE_ID - 1].endpoint;
    selected.ramfs =
        config->services[filesystem_service_id - 1].endpoint;
    selected.self =
        config->services[MICROS_VFS_SERVICE_ID - 1].endpoint;
    if (
        selected.launcher != config->launcher_endpoint
        || selected.self != config->self_endpoint
    ) {
        return false;
    }
    vfs_svc_copy_bytes(endpoints, &selected, sizeof(*endpoints));
    return true;
}

bool micros_vfs_service_validate_configuration(
    const volatile struct micros_bootstrap_service_config *config,
    struct micros_vfs_service_endpoints *endpoints
)
{
    return validate_configuration_shape(
        config,
        MICROS_VFS_SERVICE_ID,
        MICROS_RAMFS_SERVICE_ID,
        endpoints
    );
}

bool micros_vfs_service_validate_mfs_configuration(
    const volatile struct micros_bootstrap_service_config *config,
    struct micros_vfs_service_endpoints *endpoints
)
{
    return validate_configuration_shape(
        config,
        MICROS_INIT_SHELL_MFS_SERVICE_ID,
        MICROS_INIT_SHELL_MFS_SERVICE_ID,
        endpoints
    );
}

bool micros_vfs_service_validate_net_configuration(
    const volatile struct micros_bootstrap_service_config *config,
    struct micros_vfs_service_endpoints *endpoints
)
{
    if (
        !validate_configuration_shape(
            config,
            MICROS_NET_SERVICE_ID,
            MICROS_RAMFS_SERVICE_ID,
            endpoints
        )
    ) {
        return false;
    }
    endpoints->net = config->services[MICROS_NET_SERVICE_ID - 1U].endpoint;
    return endpoints->net != 0U;
}

bool micros_vfs_service_validate_full_os_configuration(
    const volatile struct micros_bootstrap_service_config *config,
    struct micros_vfs_service_endpoints *endpoints
)
{
    if (
        !validate_configuration_shape(
            config,
            MICROS_INIT_SHELL_FULL_OS_RS_SERVICE_ID,
            MICROS_INIT_SHELL_MFS_SERVICE_ID,
            endpoints
        )
    ) {
        return false;
    }
    endpoints->net =
        config->services[MICROS_INIT_SHELL_FULL_OS_NET_SERVICE_ID - 1U].endpoint;
    endpoints->ds =
        config->services[MICROS_INIT_SHELL_FULL_OS_DS_SERVICE_ID - 1U].endpoint;
    endpoints->rs =
        config->services[MICROS_INIT_SHELL_FULL_OS_RS_SERVICE_ID - 1U].endpoint;
    return endpoints->net != 0U && endpoints->ds != 0U && endpoints->rs != 0U;
}

#if defined(MICROS_BUILD_VFS_SERVICE_TEST)
bool micros_vfs_service_validate_test_configuration(
    const volatile struct micros_bootstrap_service_config *config,
    struct micros_vfs_service_endpoints *endpoints,
    micros_endpoint_t *application_endpoint
)
{
    if (
        application_endpoint == NULL
        || !validate_configuration_shape(
            config,
            MICROS_VFS_SERVICE_ID + 1,
            MICROS_RAMFS_SERVICE_ID,
            endpoints
        )
    ) {
        return false;
    }
    *application_endpoint =
        config->services[MICROS_VFS_SERVICE_ID].endpoint;
    return true;
}
#endif

static bool decode_path_dirfds(
    const uint8_t *payload,
    uint32_t flags,
    uint32_t *dirfd_out,
    uint32_t *dirfd2_out
)
{
    if ((flags & MICROS_VFS_PATH_AT_DIRFD) != 0) {
        *dirfd_out = read_u32_le(&payload[40]);
    } else if (!bytes_are_zero(&payload[40], 4)) {
        return false;
    }
    if ((flags & MICROS_VFS_PATH_AT_DIRFD2) != 0) {
        *dirfd2_out = read_u32_le(&payload[44]);
    } else if (!bytes_are_zero(&payload[44], 4)) {
        return false;
    }
    return true;
}

enum micros_vfs_protocol_status micros_vfs_service_decode_request(
    const struct micros_ipc_message *message,
    struct micros_vfs_request *request
)
{
    struct micros_vfs_request decoded;
    uint32_t version;
    uint32_t flags;

    if (message == NULL || request == NULL) {
        return MICROS_VFS_PROTOCOL_INVARIANT;
    }
    if ((message->type & MICROS_IPC_TYPE_KERNEL_MASK) != 0) {
        return MICROS_VFS_PROTOCOL_INVARIANT;
    }
    if (!micros_vfs_application_type_is_known(message->type)) {
        return MICROS_VFS_PROTOCOL_BAD_TYPE;
    }
    version = read_u32_le(&message->payload[0]);
    if (version != MICROS_VFS_PROTOCOL_VERSION) {
        return MICROS_VFS_PROTOCOL_BAD_VERSION;
    }
    flags = read_u32_le(&message->payload[4]);
    if (!micros_vfs_request_flags_are_valid(message->type, flags)) {
        return MICROS_VFS_PROTOCOL_MALFORMED;
    }

    clear_bytes(&decoded, sizeof(decoded));
    decoded.type = message->type;
    decoded.version = version;
    decoded.flags = flags;
    decoded.source = message->source;
    decoded.reply_token = message->reply_token;
    switch (message->type) {
    case MICROS_VFS_MESSAGE_OPEN:
        if (!bytes_are_zero(&message->payload[32], 8)
            || !decode_path_dirfds(message->payload, flags, &decoded.dirfd, &decoded.dirfd2)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.path_length = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        decoded.open_flags = read_u32_le(&message->payload[24]);
        decoded.mode = read_u32_le(&message->payload[28]);
        break;
    case MICROS_VFS_MESSAGE_CLOSE:
    case MICROS_VFS_MESSAGE_FSYNC:
    case MICROS_VFS_MESSAGE_FCHDIR:
        if (!bytes_are_zero(&message->payload[12], 36)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        break;
    case MICROS_VFS_MESSAGE_FSTAT:
        if (!bytes_are_zero(&message->payload[28], 20)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        decoded.grant = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        decoded.count = read_u32_le(&message->payload[24]);
        break;
    case MICROS_VFS_MESSAGE_SYNC:
        if (!bytes_are_zero(&message->payload[8], 40)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        break;
    case MICROS_VFS_MESSAGE_READ:
    case MICROS_VFS_MESSAGE_WRITE:
    case MICROS_VFS_MESSAGE_GETDENTS:
        if (!bytes_are_zero(&message->payload[28], 4) || !bytes_are_zero(&message->payload[41], 7)
            || ((flags & MICROS_VFS_READ_FLAG_DEADLINE) == 0) != (read_u64_le(message->payload + 32) == 0)
            || ((flags & MICROS_VFS_READ_FLAG_DEADLINE) == 0 && message->payload[40] != 0)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        decoded.grant = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        decoded.count = read_u32_le(&message->payload[24]);
        decoded.read_deadline = read_u64_le(&message->payload[32]);
        decoded.read_interval = message->payload[40];
        break;
    case MICROS_VFS_MESSAGE_MKDIR:
    case MICROS_VFS_MESSAGE_MKFIFO:
    case MICROS_VFS_MESSAGE_CHMOD:
    case MICROS_VFS_MESSAGE_ACCESS:
        if (!bytes_are_zero(&message->payload[28], 12)
            || !decode_path_dirfds(message->payload, flags, &decoded.dirfd, &decoded.dirfd2)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.path_length = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        decoded.mode = read_u32_le(&message->payload[24]);
        break;
    case MICROS_VFS_MESSAGE_UMASK:
        if (!bytes_are_zero(&message->payload[12], 36)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.mode = read_u32_le(&message->payload[8]);
        break;
    case MICROS_VFS_MESSAGE_FCHMOD:
        if (!bytes_are_zero(&message->payload[16], 32)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        decoded.mode = read_u32_le(&message->payload[12]);
        break;
    case MICROS_VFS_MESSAGE_CHOWN:
        if (!bytes_are_zero(&message->payload[32], 8)
            || !decode_path_dirfds(message->payload, flags, &decoded.dirfd, &decoded.dirfd2)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.path_length = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        decoded.command = read_u32_le(&message->payload[24]);
        decoded.argument = read_u32_le(&message->payload[28]);
        break;
    case MICROS_VFS_MESSAGE_FCHOWN:
        if (!bytes_are_zero(&message->payload[20], 28)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        decoded.command = read_u32_le(&message->payload[12]);
        decoded.argument = read_u32_le(&message->payload[16]);
        break;
    case MICROS_VFS_MESSAGE_CHROOT:
    case MICROS_VFS_MESSAGE_MOUNT:
    case MICROS_VFS_MESSAGE_UMOUNT:
    case MICROS_VFS_MESSAGE_SWAPOFF:
    case MICROS_VFS_MESSAGE_BLKCTL:
        if (!bytes_are_zero(&message->payload[24], 24)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.path_length = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        break;
    case MICROS_VFS_MESSAGE_SWAPON:
        if (!bytes_are_zero(&message->payload[28], 20)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.path_length = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        decoded.argument = read_u32_le(&message->payload[24]);
        break;
    case MICROS_VFS_MESSAGE_UNVEIL:
        if (!bytes_are_zero(&message->payload[32], 16)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.path_length = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        decoded.mode = read_u32_le(&message->payload[24]);
        decoded.command = read_u32_le(&message->payload[28]);
        break;
    case MICROS_VFS_MESSAGE_CHDIR:
    case MICROS_VFS_MESSAGE_UNLINK:
    case MICROS_VFS_MESSAGE_RMDIR:
    case MICROS_VFS_MESSAGE_UTIMENS:
        if (!bytes_are_zero(&message->payload[24], 16)
            || !decode_path_dirfds(message->payload, flags, &decoded.dirfd, &decoded.dirfd2)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.path_length = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        break;
    case MICROS_VFS_MESSAGE_FUTIMENS:
        if (!bytes_are_zero(&message->payload[32], 16)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        decoded.open_flags = read_u32_le(&message->payload[12]);
        decoded.atime_ns = read_u64_le(&message->payload[16]);
        decoded.mtime_ns = read_u64_le(&message->payload[24]);
        break;
    case MICROS_VFS_MESSAGE_STAT:
    case MICROS_VFS_MESSAGE_RENAME:
    case MICROS_VFS_MESSAGE_LINK:
    case MICROS_VFS_MESSAGE_SYMLINK:
    case MICROS_VFS_MESSAGE_READLINK:
    case MICROS_VFS_MESSAGE_STATVFS:
        if (!bytes_are_zero(&message->payload[28], 12)
            || !decode_path_dirfds(message->payload, flags, &decoded.dirfd, &decoded.dirfd2)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.path_length = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        decoded.count = read_u32_le(&message->payload[24]);
        break;
    case MICROS_VFS_MESSAGE_FSTATVFS:
        if (!bytes_are_zero(&message->payload[28], 20)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        decoded.grant = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        decoded.count = read_u32_le(&message->payload[24]);
        break;
    case MICROS_VFS_MESSAGE_TRUNCATE: {
        if (!bytes_are_zero(&message->payload[32], 8)
            || !decode_path_dirfds(message->payload, flags, &decoded.dirfd, &decoded.dirfd2)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.grant = read_u32_le(&message->payload[8]);
        decoded.path_length = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        uint64_t size = read_u64_le(&message->payload[24]);

        decoded.seek_offset = size <= INT64_MAX
            ? (int64_t)size : -1 - (int64_t)(UINT64_MAX - size);
        break;
    }
    case MICROS_VFS_MESSAGE_FTRUNCATE: {
        if (read_u32_le(&message->payload[12]) != 0 || !bytes_are_zero(&message->payload[24], 24)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        uint64_t size = read_u64_le(&message->payload[16]);

        decoded.seek_offset = size <= INT64_MAX
            ? (int64_t)size : -1 - (int64_t)(UINT64_MAX - size);
        break;
    }
    case MICROS_VFS_MESSAGE_PIPE:
        if (!bytes_are_zero(&message->payload[16], 32)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.argument = read_u32_le(&message->payload[8]);
        decoded.open_flags = read_u32_le(&message->payload[12]);
        break;
    case MICROS_VFS_MESSAGE_DUP:
    case MICROS_VFS_MESSAGE_DUP2:
    case MICROS_VFS_MESSAGE_FCNTL:
        if (!bytes_are_zero(&message->payload[20], 28)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        if (message->type == MICROS_VFS_MESSAGE_FCNTL) {
            decoded.command = read_u32_le(&message->payload[12]);
        } else {
            decoded.target_descriptor = read_u32_le(&message->payload[12]);
        }
        decoded.argument = read_u32_le(&message->payload[16]);
        break;
    case MICROS_VFS_MESSAGE_LSEEK: {
        if (!bytes_are_zero(&message->payload[24], 24)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        decoded.command = read_u32_le(&message->payload[12]);
        uint64_t offset = read_u64_le(&message->payload[16]);

        decoded.seek_offset = offset <= INT64_MAX
            ? (int64_t)offset : -1 - (int64_t)(UINT64_MAX - offset);
        break;
    }
    case MICROS_VFS_MESSAGE_TTY_IOCTL:
        if (!bytes_are_zero(&message->payload[32], 16)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        decoded.command = read_u32_le(&message->payload[12]);
        decoded.grant_offset = read_u64_le(&message->payload[16]);
        decoded.grant = read_u32_le(&message->payload[24]);
        decoded.count = read_u32_le(&message->payload[28]);
        break;
    case MICROS_VFS_MESSAGE_FLOCK: {
        if (read_u32_le(&message->payload[20]) != 0 || !bytes_are_zero(&message->payload[40], 8)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        decoded.command = read_u32_le(&message->payload[12]);
        decoded.argument = read_u32_le(&message->payload[16]);
        uint64_t raw_start = read_u64_le(&message->payload[24]);
        uint64_t raw_len = read_u64_le(&message->payload[32]);

        decoded.seek_offset = raw_start <= INT64_MAX
            ? (int64_t)raw_start : -1 - (int64_t)(UINT64_MAX - raw_start);
        decoded.lock_length = raw_len <= INT64_MAX
            ? (int64_t)raw_len : -1 - (int64_t)(UINT64_MAX - raw_len);
        break;
    }
    case MICROS_VFS_MESSAGE_POLL:
        if (!bytes_are_zero(&message->payload[20], 28)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.command = read_u32_le(&message->payload[8]);
        decoded.argument = read_u32_le(&message->payload[12]);
        decoded.count = read_u32_le(&message->payload[16]);
        break;
    case MICROS_VFS_MESSAGE_MAP_IO: {
        uint64_t raw_off = read_u64_le(&message->payload[24]);
        uint64_t raw_cnt = read_u64_le(&message->payload[40]);

        if (raw_cnt > UINT32_MAX) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.command = read_u32_le(&message->payload[8]);
        decoded.descriptor = read_u32_le(&message->payload[12]);
        decoded.argument = read_u32_le(&message->payload[16]);
        decoded.grant = read_u32_le(&message->payload[20]);
        decoded.seek_offset = (int64_t)raw_off;
        decoded.grant_offset = read_u64_le(&message->payload[32]);
        decoded.count = (uint32_t)raw_cnt;
        break;
    }
    case MICROS_VFS_MESSAGE_SOCKET:
        if (!bytes_are_zero(&message->payload[36], 12)) {
            return MICROS_VFS_PROTOCOL_MALFORMED;
        }
        decoded.descriptor = read_u32_le(&message->payload[8]);
        decoded.command = read_u32_le(&message->payload[12]);
        decoded.argument = read_u32_le(&message->payload[16]);
        decoded.grant = read_u32_le(&message->payload[20]);
        decoded.grant_offset = read_u64_le(&message->payload[24]);
        decoded.count = read_u32_le(&message->payload[32]);
        break;
    default:
        return MICROS_VFS_PROTOCOL_INVARIANT;
    }
    if (message->reply_token == 0) {
        return MICROS_VFS_PROTOCOL_INVARIANT;
    }
    vfs_svc_copy_bytes(request, &decoded, sizeof(*request));
    return MICROS_VFS_PROTOCOL_OK;
}

enum micros_vfs_control_protocol_status
micros_vfs_service_decode_pm_control(
    micros_endpoint_t pm_endpoint,
    const struct micros_ipc_message *message,
    struct micros_vfs_control_request *request
)
{
    struct micros_vfs_control_request decoded;
    enum micros_vfs_control_command command;
    uint32_t version;
    uint64_t trusted_init;

    if (
        message == NULL
        || request == NULL
        || !endpoint_is_canonical(pm_endpoint)
    ) {
        return MICROS_VFS_CONTROL_PROTOCOL_INVARIANT;
    }
    if (message->type != MICROS_VFS_MESSAGE_PM_CONTROL) {
        return MICROS_VFS_CONTROL_PROTOCOL_BAD_TYPE;
    }
    if (message->reply_token == 0) {
        return MICROS_VFS_CONTROL_PROTOCOL_INVARIANT;
    }
    if (message->source != pm_endpoint) {
        return MICROS_VFS_CONTROL_PROTOCOL_CALLER;
    }
    version = read_u32_le(&message->payload[0]);
    if (version != MICROS_VFS_PROTOCOL_VERSION) {
        return MICROS_VFS_CONTROL_PROTOCOL_BAD_VERSION;
    }
    command = (enum micros_vfs_control_command)read_u32_le(
        &message->payload[4]
    );
    if (!vfs_control_command_is_defined(command)) {
        return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
    }

    clear_bytes(&decoded, sizeof(decoded));
    decoded.version = version;
    decoded.command = command;
    decoded.source = message->source;
    decoded.reply_token = message->reply_token;
    decoded.lifecycle_token = read_u64_le(&message->payload[8]);
    switch (command) {
    case MICROS_VFS_CONTROL_PREPARE_IMAGE:
        trusted_init = read_u64_le(&message->payload[40]);
        {
            bool by_fd = (trusted_init & MICROS_VFS_PREPARE_IMAGE_BY_FD) != 0;

            if (
                read_u32_le(&message->payload[28]) != 0
                || (!by_fd && trusted_init > 1)
                || (by_fd && (trusted_init & ~MICROS_VFS_PREPARE_IMAGE_BY_FD) > UINT32_MAX)
            ) {
                return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
            }
            decoded.semantic_pid = read_u64_le(&message->payload[16]);
            decoded.parent_endpoint =
                read_u32_le(&message->payload[24]);
            decoded.request_grant =
                read_u32_le(&message->payload[32]);
            decoded.request_size =
                read_u32_le(&message->payload[36]);
            decoded.trusted_init = !by_fd && trusted_init != 0;
            decoded.extra = by_fd ? trusted_init : 0;
        }
        break;
    case MICROS_VFS_CONTROL_PREPARE_DESCRIPTORS:
        if (!bytes_are_zero(&message->payload[32], 16)) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.image_token =
            read_u64_le(&message->payload[16]);
        decoded.semantic_pid = read_u64_le(&message->payload[24]);
        break;
    case MICROS_VFS_CONTROL_COMMIT_HIDDEN:
    case MICROS_VFS_CONTROL_REVERT_HIDDEN:
        if (
            read_u32_le(&message->payload[36]) != 0
            || !bytes_are_zero(&message->payload[40], 8)
        ) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.image_token =
            read_u64_le(&message->payload[16]);
        decoded.descriptor_token =
            read_u64_le(&message->payload[24]);
        decoded.child_endpoint =
            read_u32_le(&message->payload[32]);
        break;
    case MICROS_VFS_CONTROL_ABORT_DESCRIPTORS:
        if (!bytes_are_zero(&message->payload[32], 16)) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.image_token =
            read_u64_le(&message->payload[16]);
        decoded.descriptor_token =
            read_u64_le(&message->payload[24]);
        break;
    case MICROS_VFS_CONTROL_RELEASE_IMAGE:
        if (!bytes_are_zero(&message->payload[24], 24)) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.image_token =
            read_u64_le(&message->payload[16]);
        break;
    case MICROS_VFS_CONTROL_EXIT_PROCESS:
        if (
            read_u32_le(&message->payload[20]) != 0
            || !bytes_are_zero(&message->payload[32], 16)
        ) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.child_endpoint =
            read_u32_le(&message->payload[16]);
        decoded.semantic_pid = read_u64_le(&message->payload[24]);
        break;
    case MICROS_VFS_CONTROL_EXEC_COMMIT:
        if (
            read_u32_le(&message->payload[28]) != 0
            || !bytes_are_zero(&message->payload[40], 8)
        ) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.image_token = read_u64_le(&message->payload[16]);
        decoded.child_endpoint = read_u32_le(&message->payload[24]);
        decoded.semantic_pid = read_u64_le(&message->payload[32]);
        break;
    case MICROS_VFS_CONTROL_FORK_PROCESS:
        if (
            read_u32_le(&message->payload[20]) != 0
            || read_u32_le(&message->payload[28]) != 0
            || !bytes_are_zero(&message->payload[40], 8)
        ) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.parent_endpoint = read_u32_le(&message->payload[16]);
        decoded.child_endpoint = read_u32_le(&message->payload[24]);
        decoded.semantic_pid = read_u64_le(&message->payload[32]);
        break;
    case MICROS_VFS_CONTROL_INTERRUPT_PROCESS:
        if (
            (decoded.lifecycle_token != MICROS_VFS_INTERRUPT_ALL
                && decoded.lifecycle_token != MICROS_VFS_INTERRUPT_CONSOLE_ONLY)
            || read_u32_le(&message->payload[20]) != 0
            || !bytes_are_zero(&message->payload[24], 24)
        ) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.child_endpoint = read_u32_le(&message->payload[16]);
        break;
    case MICROS_VFS_CONTROL_CHECK_TTY:
        if (
            decoded.lifecycle_token != 0
            || read_u32_le(&message->payload[20]) != 0
            || read_u32_le(&message->payload[28]) != 0
            || !bytes_are_zero(&message->payload[32], 16)
        ) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.child_endpoint = read_u32_le(&message->payload[16]);
        decoded.request_size = read_u32_le(&message->payload[24]);
        break;
    case MICROS_VFS_CONTROL_SYNC_JOB_STATE:
        decoded.child_endpoint = read_u32_le(&message->payload[16]);
        decoded.request_size = read_u32_le(&message->payload[20]);
        decoded.semantic_pid = read_u64_le(&message->payload[24]);
        decoded.image_token = read_u64_le(&message->payload[32]);
        decoded.descriptor_token = read_u64_le(&message->payload[40]);
        break;
    case MICROS_VFS_CONTROL_POP_BG_TTIN:
        if (
            read_u32_le(&message->payload[20]) != 0
            || !bytes_are_zero(&message->payload[24], 24)
        ) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.child_endpoint = read_u32_le(&message->payload[16]);
        break;
    case MICROS_VFS_CONTROL_SYNC_CRED:
        decoded.semantic_pid = read_u64_le(&message->payload[16]);
        decoded.image_token = read_u64_le(&message->payload[24]);
        decoded.descriptor_token = read_u64_le(&message->payload[32]);
        decoded.extra = read_u64_le(&message->payload[40]);
        break;
    case MICROS_VFS_CONTROL_PTY_JOB:
        if (decoded.lifecycle_token == MICROS_VFS_PTY_POP_EVENT) {
            if (!bytes_are_zero(&message->payload[16], 32)) {
                return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
            }
        } else if ((decoded.lifecycle_token != MICROS_VFS_PTY_ATTACH
                    && decoded.lifecycle_token != MICROS_VFS_PTY_SET_FOREGROUND)
                   || read_u64_le(&message->payload[40]) != 0) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.child_endpoint = read_u32_le(&message->payload[16]);
        decoded.request_size = read_u32_le(&message->payload[20]);
        decoded.semantic_pid = read_u64_le(&message->payload[24]);
        decoded.image_token = read_u64_le(&message->payload[32]);
        break;
    case MICROS_VFS_CONTROL_WRITE_CORE: {
        uint32_t grant = read_u32_le(&message->payload[16]);
        uint32_t core_size = read_u32_le(&message->payload[20]);

        if (
            decoded.lifecycle_token == 0
            || decoded.lifecycle_token > UINT32_MAX
            || !endpoint_is_canonical((micros_endpoint_t)decoded.lifecycle_token)
            || grant == 0
            || grant == MICROS_GRANT_NONE
            || core_size == 0
            || core_size > MICROS_VFS_TRANSFER_MAX
            || !bytes_are_zero(&message->payload[24], 24)
        ) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.child_endpoint = (micros_endpoint_t)decoded.lifecycle_token;
        decoded.request_grant = grant;
        decoded.request_size = core_size;
        break;
    }
    case MICROS_VFS_CONTROL_QUIESCE:
        if (decoded.lifecycle_token != 0 || !bytes_are_zero(&message->payload[16], 32)) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        break;
    case MICROS_VFS_CONTROL_SYNC_CLOCK:
        if (!bytes_are_zero(&message->payload[16], 32)) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        break;
    case MICROS_VFS_CONTROL_SYNC_RLIMIT:
    case MICROS_VFS_CONTROL_SYNC_SANDBOX:
        if (!bytes_are_zero(&message->payload[32], 16)) {
            return MICROS_VFS_CONTROL_PROTOCOL_MALFORMED;
        }
        decoded.semantic_pid = read_u64_le(&message->payload[16]);
        decoded.image_token = read_u64_le(&message->payload[24]);
        break;
    case MICROS_VFS_CONTROL_SYNC_CONTAINER:
        decoded.semantic_pid = read_u64_le(&message->payload[16]);
        decoded.image_token = read_u64_le(&message->payload[24]);
        decoded.descriptor_token = read_u64_le(&message->payload[32]);
        decoded.extra = read_u64_le(&message->payload[40]);
        break;
    }
    vfs_svc_copy_bytes(request, &decoded, sizeof(*request));
    return MICROS_VFS_CONTROL_PROTOCOL_OK;
}

enum micros_vfs_service_error micros_vfs_service_build_result(
    const struct micros_vfs_result_action *result,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;

    if (
        result == NULL
        || message == NULL
        || !result->active
        || result->reply_token == 0
        || (
            result->request_type & MICROS_IPC_TYPE_KERNEL_MASK
        ) != 0
        || !micros_vfs_result_is_defined(result->result)
    ) {
        return MICROS_VFS_SERVICE_ERROR_ARGUMENT;
    }
    if (result->result == MICROS_VFS_RESULT_TIMED_WAIT || result->result == MICROS_VFS_RESULT_TRY_DRAIN) {
        if (result->descriptor != 0 || result->uid != 0 || result->gid != 0
            || !micros_vfs_transfer_result_is_valid(result->request_type, result->result,
                                                    result->mode, result->transferred_count, result->position)) {
            return MICROS_VFS_SERVICE_ERROR_INVARIANT;
        }
    } else if (result->result != MICROS_VFS_RESULT_OK
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
        || result->request_type == MICROS_VFS_TEST_MESSAGE_DRAIN
#endif
    ) {
        if (!result_fields_are_zero(result)) {
            return MICROS_VFS_SERVICE_ERROR_INVARIANT;
        }
    } else if (
        !micros_vfs_success_fields_are_valid(
            result->request_type, result->descriptor,
            result->mode, result->transferred_count, result->position
        )
        || ((result->uid != 0 || result->gid != 0)
            && result->request_type != MICROS_VFS_MESSAGE_STAT
            && result->request_type != MICROS_VFS_MESSAGE_FSTAT
            && !(result->request_type == MICROS_VFS_MESSAGE_FLOCK
                 && (result->descriptor == MICROS_VFS_LOCK_RD
                     || result->descriptor == MICROS_VFS_LOCK_WR)))
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    clear_bytes(&built, sizeof(built));
    built.type = MICROS_VFS_MESSAGE_RESULT;
    write_u32_le(
        &built.payload[0],
        MICROS_VFS_PROTOCOL_VERSION
    );
    write_u32_le(&built.payload[4], result->request_type);
    write_u32_le(
        &built.payload[8],
        (uint32_t)(int32_t)result->result
    );
    write_u32_le(&built.payload[16], result->descriptor);
    write_u32_le(&built.payload[20], result->mode);
    write_u64_le(
        &built.payload[24],
        result->transferred_count
    );
    write_u64_le(&built.payload[32], result->position);
    write_u32_le(&built.payload[40], result->uid);
    write_u32_le(&built.payload[44], result->gid);
    vfs_svc_copy_bytes(message, &built, sizeof(*message));
    return MICROS_VFS_SERVICE_OK;
}

static bool pm_control_result_fields_are_zero(
    const struct micros_vfs_control_result_action *result
)
{
    return (
        result->image_token == 0
        && result->executable_grant == 0
        && result->executable_size == 0
        && result->request_grant == 0
        && result->request_size == 0
        && result->descriptor_token == 0
        && result->rewritten_stack == 0
    );
}

static bool rewritten_stack_is_valid(uint64_t sp)
{
    return sp == 0U
        || (sp < MICROS_APPLICATION_STACK_TOP
            && sp >= MICROS_APPLICATION_STACK_TOP - MICROS_APPLICATION_STACK_OCCUPIED_MAX
            && (sp & 15U) == 0U);
}

static bool pm_control_result_is_canonical(
    const struct micros_vfs_control_result_action *result
)
{
    if (result->signal_events != 0
        && (result->command != MICROS_VFS_CONTROL_PTY_JOB || result->result != MICROS_VFS_CONTROL_RESULT_OK
            || result->descriptor_token == 0 || result->image_token == 0
            || (result->signal_events & ~MICROS_TTY_EVENT_SIGNAL_MASK) != 0)) {
        return false;
    }
    if (result->result != MICROS_VFS_CONTROL_RESULT_OK) {
        return pm_control_result_fields_are_zero(result);
    }
    if (result->command == MICROS_VFS_CONTROL_PREPARE_IMAGE) {
        return (
            result->image_token != 0
            && result->executable_grant != 0
            && result->executable_grant != MICROS_GRANT_NONE
            && result->executable_size != 0
            && result->executable_size
                <= MICROS_APPLICATION_EXECUTABLE_SIZE_MAX
            && result->request_grant != 0
            && result->request_grant != MICROS_GRANT_NONE
            && result->request_grant
                != result->executable_grant
            && result->request_size
                >= MICROS_SPAWN_REQUEST_SIZE_MIN
            && result->request_size
                <= MICROS_SPAWN_REQUEST_SIZE_MAX
            && result->descriptor_token == 0
            && rewritten_stack_is_valid(result->rewritten_stack)
        );
    }
    if (result->rewritten_stack != 0) {
        return false;
    }
    if (
        result->command
            == MICROS_VFS_CONTROL_PREPARE_DESCRIPTORS
    ) {
        return (
            result->descriptor_token != 0
            && result->image_token == 0
            && result->executable_grant == 0
            && result->executable_size == 0
            && result->request_grant == 0
            && result->request_size == 0
        );
    }
    if (result->command == MICROS_VFS_CONTROL_SYNC_SANDBOX
        || result->command == MICROS_VFS_CONTROL_SYNC_CONTAINER) {
        return (
            result->image_token == 0
            && result->executable_grant == 0
            && result->executable_size == 0
            && result->request_grant == 0
            && result->request_size == 0
        );
    }
    if (result->command == MICROS_VFS_CONTROL_POP_BG_TTIN) {
        return (
            (result->image_token & ~MICROS_VFS_BG_JOB_FLAGS_MASK) == 0
            && (result->descriptor_token != 0 || result->image_token == 0)
            && ((result->image_token & MICROS_VFS_BG_JOB_NOT_BG) == 0
                || (result->image_token & MICROS_VFS_BG_JOB_PTY) != 0)
            && result->executable_grant == 0
            && result->executable_size == 0
            && result->request_grant == 0
            && result->request_size == 0
        );
    }
    if (result->command == MICROS_VFS_CONTROL_PTY_JOB || result->command == MICROS_VFS_CONTROL_CHECK_TTY) {
        return (result->descriptor_token != 0 || result->image_token == 0)
            && (result->command != MICROS_VFS_CONTROL_CHECK_TTY || result->descriptor_token == 0 || result->image_token != 0)
            && result->executable_grant == 0 && result->executable_size == 0
            && result->request_grant == 0 && result->request_size == 0;
    }
    if (
        result->command == MICROS_VFS_CONTROL_EXEC_COMMIT
        || result->command == MICROS_VFS_CONTROL_COMMIT_HIDDEN
    ) {
        return (
            result->executable_grant == 0
            && result->executable_size == 0
            && result->request_grant == 0
            && result->request_size == 0
            && (result->image_token & ~(uint64_t)(MICROS_VFS_MODE_ISUID | MICROS_VFS_MODE_ISGID))
                == 0
            && (result->image_token != 0 || result->descriptor_token == 0)
        );
    }
    return pm_control_result_fields_are_zero(result);
}

static void encode_pm_control_result_payload(
    const struct micros_vfs_control_result_action *result,
    struct micros_ipc_message *message
)
{
    if (result->result != MICROS_VFS_CONTROL_RESULT_OK) {
        return;
    }
    if (result->command == MICROS_VFS_CONTROL_PREPARE_IMAGE) {
        write_u64_le(&message->payload[16], result->image_token);
        write_u32_le(
            &message->payload[24],
            result->executable_grant
        );
        write_u32_le(
            &message->payload[28],
            result->executable_size
        );
        write_u32_le(
            &message->payload[32],
            result->request_grant
        );
        write_u32_le(
            &message->payload[36],
            result->request_size
        );
        if (result->rewritten_stack != 0U) {
            write_u64_le(&message->payload[40], result->rewritten_stack);
        }
    } else if (
        result->command == MICROS_VFS_CONTROL_PREPARE_DESCRIPTORS
        || result->command == MICROS_VFS_CONTROL_SYNC_SANDBOX
        || result->command == MICROS_VFS_CONTROL_SYNC_CONTAINER
    ) {
        write_u64_le(
            &message->payload[16],
            result->descriptor_token
        );
    } else if (
        result->command == MICROS_VFS_CONTROL_POP_BG_TTIN
        || result->command == MICROS_VFS_CONTROL_PTY_JOB
        || result->command == MICROS_VFS_CONTROL_CHECK_TTY
    ) {
        write_u64_le(&message->payload[16], result->descriptor_token);
        write_u64_le(&message->payload[24], result->image_token);
        write_u64_le(&message->payload[32], result->signal_events);
    } else if (
        (result->command == MICROS_VFS_CONTROL_EXEC_COMMIT
            || result->command == MICROS_VFS_CONTROL_COMMIT_HIDDEN)
        && result->image_token != 0
    ) {
        write_u64_le(&message->payload[16], result->image_token);
        write_u64_le(&message->payload[24], result->descriptor_token);
    }
}

enum micros_vfs_service_error
micros_vfs_service_build_pm_control_result(
    const struct micros_vfs_control_result_action *result,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;

    if (
        result == NULL
        || message == NULL
        || !result->active
        || result->reply_token == 0
        || (
            result->result == MICROS_VFS_CONTROL_RESULT_OK
            && !vfs_control_command_is_defined(result->command)
        )
        || !vfs_control_result_is_defined(result->result)
    ) {
        return MICROS_VFS_SERVICE_ERROR_ARGUMENT;
    }
    if (!pm_control_result_is_canonical(result)) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }

    clear_bytes(&built, sizeof(built));
    built.type = MICROS_VFS_MESSAGE_PM_CONTROL_RESULT;
    write_u32_le(
        &built.payload[0],
        MICROS_VFS_PROTOCOL_VERSION
    );
    write_u32_le(&built.payload[4], (uint32_t)result->command);
    write_u32_le(
        &built.payload[8],
        (uint32_t)(int32_t)result->result
    );
    encode_pm_control_result_payload(result, &built);
    vfs_svc_copy_bytes(message, &built, sizeof(*message));
    return MICROS_VFS_SERVICE_OK;
}

enum micros_vfs_service_error micros_vfs_service_build_ramfs_call(
    const struct micros_vfs_ramfs_request *request,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;
    uint32_t type;

    if (request == NULL || message == NULL) {
        return MICROS_VFS_SERVICE_ERROR_ARGUMENT;
    }
    if (!ramfs_request_is_exact(request)) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    type = ramfs_message_type(request->operation);
    if (type == 0) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    clear_bytes(&built, sizeof(built));
    built.type = type;
    write_u32_le(
        &built.payload[0],
        MICROS_RAMFS_PROTOCOL_VERSION
    );
    switch (request->operation) {
    case MICROS_VFS_RAMFS_MOUNT:
    case MICROS_VFS_RAMFS_STATVFS:
        break;
    case MICROS_VFS_RAMFS_LOOKUP:
        write_u64_le(&built.payload[8], request->start);
        write_u64_le(&built.payload[16], request->root);
        write_u32_le(&built.payload[24], request->grant);
        write_u32_le(&built.payload[28], request->length);
        write_u64_le(
            &built.payload[32],
            request->grant_offset
        );
        break;
    case MICROS_VFS_RAMFS_CREATE:
    case MICROS_VFS_RAMFS_MKDIR:
    case MICROS_VFS_RAMFS_MKFIFO:
    case MICROS_VFS_RAMFS_MKSOCK:
        write_u64_le(&built.payload[8], request->node);
        write_u32_le(&built.payload[16], request->mode);
        write_u32_le(&built.payload[20], request->grant);
        write_u64_le(
            &built.payload[24],
            request->grant_offset
        );
        write_u32_le(&built.payload[32], request->length);
        write_u32_le(&built.payload[36], request->uid);
        write_u32_le(&built.payload[40], request->gid);
        break;
    case MICROS_VFS_RAMFS_SETATTR:
        write_u64_le(&built.payload[8], request->node);
        write_u32_le(&built.payload[16], request->attr_mask);
        write_u32_le(&built.payload[20], request->mode);
        if ((request->attr_mask & MICROS_RAMFS_SETATTR_CTIME) != 0) {
            write_u64_le(&built.payload[24], request->ctime_ns);
        } else {
            write_u32_le(&built.payload[24], request->uid);
            write_u32_le(&built.payload[28], request->gid);
        }
        write_u64_le(&built.payload[32], request->atime_ns);
        write_u64_le(&built.payload[40], request->mtime_ns);
        break;
    case MICROS_VFS_RAMFS_STAT_META:
        write_u64_le(&built.payload[8], request->node);
        break;
    case MICROS_VFS_RAMFS_UNLINK:
    case MICROS_VFS_RAMFS_RMDIR:
        write_u64_le(&built.payload[8], request->node);
        write_u32_le(&built.payload[16], request->grant);
        write_u32_le(&built.payload[20], request->length);
        write_u64_le(&built.payload[24], request->grant_offset);
        break;
    case MICROS_VFS_RAMFS_RENAME:
        write_u64_le(&built.payload[8], request->start);
        write_u64_le(&built.payload[16], request->root);
        write_u32_le(&built.payload[24], request->grant);
        write_u32_le(&built.payload[28], request->length);
        write_u64_le(&built.payload[32], request->grant_offset);
        write_u32_le(&built.payload[40], request->count);
        break;
    case MICROS_VFS_RAMFS_TRUNCATE:
        write_u64_le(&built.payload[8], request->node);
        write_u64_le(&built.payload[16], request->file_offset);
        break;
    case MICROS_VFS_RAMFS_SYMLINK:
        write_u64_le(&built.payload[8], request->node);
        write_u32_le(&built.payload[16], request->count);
        write_u32_le(&built.payload[20], request->grant);
        write_u64_le(&built.payload[24], request->grant_offset);
        write_u32_le(&built.payload[32], request->length);
        write_u32_le(&built.payload[36], request->uid);
        write_u32_le(&built.payload[40], request->gid);
        break;
    case MICROS_VFS_RAMFS_LINK:
    case MICROS_VFS_RAMFS_FSYNC:
    case MICROS_VFS_RAMFS_UNMOUNT:
    case MICROS_VFS_RAMFS_SWAP_MAP:
    case MICROS_VFS_RAMFS_SWAP_UNPIN:
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    case MICROS_VFS_RAMFS_READ:
    case MICROS_VFS_RAMFS_WRITE:
    case MICROS_VFS_RAMFS_READLINK:
        write_u64_le(&built.payload[8], request->node);
        write_u64_le(
            &built.payload[16],
            request->file_offset
        );
        write_u32_le(&built.payload[24], request->grant);
        write_u32_le(&built.payload[28], request->count);
        write_u64_le(
            &built.payload[32],
            request->grant_offset
        );
        break;
    case MICROS_VFS_RAMFS_GETDENTS:
        write_u64_le(&built.payload[8], request->node);
        write_u64_le(&built.payload[16], request->cursor);
        write_u32_le(&built.payload[24], request->grant);
        write_u32_le(&built.payload[28], request->count);
        write_u64_le(
            &built.payload[32],
            request->grant_offset
        );
        break;
    case MICROS_VFS_RAMFS_PUTNODE:
        write_u64_le(&built.payload[8], request->node);
        write_u32_le(&built.payload[16], request->count);
        break;
    }
    vfs_svc_copy_bytes(message, &built, sizeof(*message));
    return MICROS_VFS_SERVICE_OK;
}

enum micros_vfs_service_error micros_vfs_service_decode_ramfs_result(
    micros_endpoint_t ramfs_endpoint,
    const struct micros_vfs_ramfs_request *request,
    const struct micros_ipc_message *message,
    struct micros_vfs_ramfs_response *response
)
{
    struct micros_vfs_ramfs_response decoded;
    enum micros_ramfs_result result;

    if (
        request == NULL
        || message == NULL
        || response == NULL
        || !endpoint_is_canonical(ramfs_endpoint)
    ) {
        return MICROS_VFS_SERVICE_ERROR_ARGUMENT;
    }
    result = (enum micros_ramfs_result)(int32_t)read_u32_le(
        &message->payload[8]
    );
    if (
        message->source != ramfs_endpoint
        || message->type != MICROS_RAMFS_MESSAGE_RESULT
        || message->reply_token != 0
        || read_u32_le(&message->payload[0])
            != MICROS_RAMFS_PROTOCOL_VERSION
        || read_u32_le(&message->payload[4])
            != ramfs_message_type(request->operation)
        || !ramfs_result_is_defined(result)
        || read_u32_le(&message->payload[12]) != 0
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    clear_bytes(&decoded, sizeof(decoded));
    decoded.result = result;
    decoded.node = read_u64_le(&message->payload[16]);
    decoded.file_size = read_u64_le(&message->payload[24]);
    decoded.position = read_u64_le(&message->payload[32]);
    decoded.count = read_u32_le(&message->payload[40]);
    decoded.mode = read_u32_le(&message->payload[44]);
    if (
        result != MICROS_RAMFS_RESULT_OK
        && (
            decoded.node != 0
            || decoded.file_size != 0
            || decoded.position != 0
            || decoded.count != 0
            || decoded.mode != 0
        )
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    if (
        result == MICROS_RAMFS_RESULT_OK
        && !ramfs_response_fields_are_exact(
            request,
            &decoded
        )
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    vfs_svc_copy_bytes(response, &decoded, sizeof(*response));
    return MICROS_VFS_SERVICE_OK;
}

enum micros_vfs_service_error micros_vfs_service_build_tty_call(
    const struct micros_vfs_tty_request *request,
    struct micros_ipc_message *message
)
{
    struct micros_ipc_message built;
    uint32_t type;

    if (request == NULL || message == NULL) {
        return MICROS_VFS_SERVICE_ERROR_ARGUMENT;
    }
    if (!tty_request_is_exact(request)) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    type = tty_message_type(request->operation);
    if (type == 0) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    clear_bytes(&built, sizeof(built));
    built.type = type;
    write_u32_le(&built.payload[0], MICROS_TTY_PROTOCOL_VERSION);
    write_u32_le(&built.payload[4], request->flags);
    write_u64_le(&built.payload[8], request->request_id);
    write_u32_le(&built.payload[16], request->grant);
    built.payload[20] = request->interval;
    write_u64_le(&built.payload[32], request->count);
    write_u64_le(&built.payload[40], request->deadline);
    vfs_svc_copy_bytes(message, &built, sizeof(*message));
    return MICROS_VFS_SERVICE_OK;
}

enum micros_vfs_service_error micros_vfs_service_decode_tty_result(
    micros_endpoint_t tty_endpoint,
    const struct micros_vfs_tty_request *request,
    const struct micros_ipc_message *message,
    struct micros_vfs_tty_response *response
)
{
    struct micros_vfs_tty_response decoded;
    enum micros_tty_result result;

    if (
        request == NULL
        || message == NULL
        || response == NULL
        || !endpoint_is_canonical(tty_endpoint)
    ) {
        return MICROS_VFS_SERVICE_ERROR_ARGUMENT;
    }
    result = (enum micros_tty_result)(int32_t)read_u32_le(
        &message->payload[8]
    );
    if (
        message->source != tty_endpoint
        || message->type != MICROS_TTY_MESSAGE_RESULT
        || message->reply_token != 0
        || read_u32_le(&message->payload[0])
            != MICROS_TTY_PROTOCOL_VERSION
        || read_u32_le(&message->payload[4])
            != tty_message_type(request->operation)
        || !tty_result_is_defined(result)
        || read_u32_le(&message->payload[12]) != 0
        || read_u64_le(&message->payload[16])
            != request->request_id
        || !bytes_are_zero(&message->payload[36], 4)
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    clear_bytes(&decoded, sizeof(decoded));
    decoded.result = result;
    decoded.request_id = read_u64_le(&message->payload[16]);
    decoded.read_timing = read_u32_le(&message->payload[32]);
    decoded.deadline = read_u64_le(&message->payload[40]);
    decoded.transferred_count =
        read_u64_le(&message->payload[24]);
    if (
        result != MICROS_TTY_RESULT_OK
        && decoded.transferred_count != 0
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    if (result == MICROS_TTY_RESULT_TIMED_WAIT) {
        if ((request->operation != MICROS_VFS_TTY_SUBMIT_READ && request->operation != MICROS_VFS_TTY_COLLECT)
            || request->flags != 0
            || decoded.read_timing == 0 || decoded.read_timing > UINT8_MAX || decoded.deadline == 0) {
            return MICROS_VFS_SERVICE_ERROR_INVARIANT;
        }
    } else if (decoded.read_timing != 0
               && (result != MICROS_TTY_RESULT_OK || request->operation != MICROS_VFS_TTY_COLLECT
                   || decoded.transferred_count == 0
                   || decoded.deadline == 0
                   || !micros_vfs_read_timing_is_valid(decoded.read_timing, decoded.transferred_count))) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    if (decoded.deadline != 0 && decoded.read_timing == 0
        && (result != MICROS_TTY_RESULT_OK || request->operation != MICROS_VFS_TTY_COLLECT
            || decoded.transferred_count == 0)) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    if (result == MICROS_TTY_RESULT_OK) {
        switch (request->operation) {
        case MICROS_VFS_TTY_COLLECT:
            if (decoded.transferred_count > MICROS_TTY_TRANSFER_MAX) {
                return MICROS_VFS_SERVICE_ERROR_INVARIANT;
            }
            break;
        case MICROS_VFS_TTY_GET_WINSIZE:
        case MICROS_VFS_TTY_CLOCK:
            break;
        case MICROS_VFS_TTY_SET_WINSIZE:
        case MICROS_VFS_TTY_POLL:
            if (decoded.transferred_count > 1) {
                return MICROS_VFS_SERVICE_ERROR_INVARIANT;
            }
            break;
        case MICROS_VFS_TTY_GET_TERMIOS:
            if (decoded.transferred_count != sizeof(struct micros_termios_wire)) {
                return MICROS_VFS_SERVICE_ERROR_INVARIANT;
            }
            break;
        default:
            if (decoded.transferred_count != 0) {
                return MICROS_VFS_SERVICE_ERROR_INVARIANT;
            }
            break;
        }
    }
    vfs_svc_copy_bytes(response, &decoded, sizeof(*response));
    return MICROS_VFS_SERVICE_OK;
}

static enum micros_vfs_result protocol_result(
    enum micros_vfs_protocol_status status
)
{
    switch (status) {
    case MICROS_VFS_PROTOCOL_BAD_TYPE:
        return MICROS_VFS_RESULT_BAD_TYPE;
    case MICROS_VFS_PROTOCOL_BAD_VERSION:
        return MICROS_VFS_RESULT_BAD_VERSION;
    case MICROS_VFS_PROTOCOL_MALFORMED:
        return MICROS_VFS_RESULT_MALFORMED;
    case MICROS_VFS_PROTOCOL_INVARIANT:
    case MICROS_VFS_PROTOCOL_OK:
        return MICROS_VFS_RESULT_STATE;
    }
    return MICROS_VFS_RESULT_STATE;
}

static enum micros_vfs_service_error publish_result(
    const struct micros_vfs_result_action *result,
    struct micros_vfs_service_reply_action *action
)
{
    struct micros_vfs_service_reply_action candidate;

    clear_bytes(&candidate, sizeof(candidate));
    if (
        micros_vfs_service_build_result(
            result,
            &candidate.message
        ) != MICROS_VFS_SERVICE_OK
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    candidate.active = true;
    candidate.reply_token = result->reply_token;
    vfs_svc_copy_bytes(action, &candidate, sizeof(*action));
    return MICROS_VFS_SERVICE_OK;
}

static enum micros_vfs_service_error publish_control_result(
    const struct micros_vfs_control_result_action *result,
    struct micros_vfs_service_reply_action *action
)
{
    struct micros_vfs_service_reply_action candidate;

    clear_bytes(&candidate, sizeof(candidate));
    if (
        micros_vfs_service_build_pm_control_result(
            result,
            &candidate.message
        ) != MICROS_VFS_SERVICE_OK
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    candidate.active = true;
    candidate.reply_token = result->reply_token;
    vfs_svc_copy_bytes(action, &candidate, sizeof(*action));
    return MICROS_VFS_SERVICE_OK;
}

static enum micros_vfs_service_error dispatch_pm_control_message(
    struct micros_vfs_state *state,
    const struct micros_ipc_message *message,
    const struct micros_vfs_io *io,
    struct micros_vfs_control_result_action *result
)
{
    struct micros_vfs_control_request request;
    enum micros_vfs_control_protocol_status status;

    status = micros_vfs_service_decode_pm_control(
        state->pm_endpoint,
        message,
        &request
    );
    if (
        status == MICROS_VFS_CONTROL_PROTOCOL_INVARIANT
        || status == MICROS_VFS_CONTROL_PROTOCOL_BAD_TYPE
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    if (status != MICROS_VFS_CONTROL_PROTOCOL_OK) {
        clear_bytes(result, sizeof(*result));
        result->active = true;
        result->reply_token = message->reply_token;
        result->command =
            (enum micros_vfs_control_command)read_u32_le(
                &message->payload[4]
            );
        result->result =
            status == MICROS_VFS_CONTROL_PROTOCOL_CALLER
            ? MICROS_VFS_CONTROL_RESULT_CALLER
            : MICROS_VFS_CONTROL_RESULT_MALFORMED;
        return MICROS_VFS_SERVICE_OK;
    }
    if (
        micros_vfs_handle_control(
            state,
            &request,
            io,
            result
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    return MICROS_VFS_SERVICE_OK;
}

static enum micros_vfs_service_error dispatch_tty_notification(
    struct micros_vfs_state *state,
    const struct micros_ipc_message *message,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *result
)
{
    const uint32_t slot_mask = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U;
    uint64_t events = read_u64_le(&message->payload[0]);

    if (
        message->source != state->tty_endpoint
        && endpoint_is_canonical(message->source)
        && (message->source & slot_mask) == (state->tty_endpoint & slot_mask)
        && (message->source >> MICROS_ENDPOINT_SLOT_BITS)
            > (state->tty_endpoint >> MICROS_ENDPOINT_SLOT_BITS)
        && io != NULL
        && io->tty_refresh_endpoint != NULL
    ) {
        if (!io->tty_refresh_endpoint(io->context, message->source)) {
            return MICROS_VFS_SERVICE_ERROR_INVARIANT;
        }
    }
    if (
        message->source != state->tty_endpoint
        || message->reply_token != 0
        || events == 0
        || (
            events
            & ~(
                MICROS_TTY_EVENT_COMPLETION
                | MICROS_TTY_EVENT_WRITABLE
                | MICROS_TTY_EVENT_SIGNAL_MASK
                | MICROS_TTY_EVENT_REINCARNATED
            )
        ) != 0
        || !bytes_are_zero(&message->payload[8], 40)
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    events &= ~MICROS_TTY_EVENT_REINCARNATED;
    if (events == 0) {
        return MICROS_VFS_SERVICE_OK;
    }
    if (
        micros_vfs_handle_tty_notification(
            state,
            events,
            io,
            result
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    return MICROS_VFS_SERVICE_OK;
}

static enum micros_vfs_service_error
dispatch_application_message(
    struct micros_vfs_state *state,
    const struct micros_ipc_message *message,
    const struct micros_vfs_io *io,
    struct micros_vfs_result_action *result
)
{
    struct micros_vfs_request request;
    enum micros_vfs_protocol_status status;

    if (message->reply_token == 0) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
#if defined(MICROS_BUILD_VFS_SERVICE_TEST) || defined(MICROS_BUILD_ELF_SPAWN_TEST) || defined(MICROS_BUILD_SHELL_TEST)
    if (message->type == MICROS_VFS_TEST_MESSAGE_DRAIN) {
        if (
            read_u32_le(&message->payload[0])
                != MICROS_VFS_PROTOCOL_VERSION
            || !bytes_are_zero(&message->payload[4], 44)
            || micros_vfs_begin_test_drain(
                state,
                message->source,
                message->reply_token,
                io,
                result
            ) != MICROS_VFS_CORE_OK
        ) {
            return MICROS_VFS_SERVICE_ERROR_INVARIANT;
        }
        return MICROS_VFS_SERVICE_OK;
    }
#endif
    status = micros_vfs_service_decode_request(message, &request);
    if (status == MICROS_VFS_PROTOCOL_INVARIANT) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    if (status != MICROS_VFS_PROTOCOL_OK) {
        clear_bytes(result, sizeof(*result));
        result->active = true;
        result->reply_token = message->reply_token;
        result->request_type = message->type;
        result->result = protocol_result(status);
        return MICROS_VFS_SERVICE_OK;
    }
    if (
        micros_vfs_handle_request(
            state,
            &request,
            io,
            result
        ) != MICROS_VFS_CORE_OK
    ) {
        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
    }
    return MICROS_VFS_SERVICE_OK;
}

enum micros_vfs_service_error micros_vfs_service_handle_message(
    struct micros_vfs_state *state,
    const struct micros_ipc_message *message,
    const struct micros_vfs_io *io,
    struct micros_vfs_service_reply_action *action
)
{
    struct micros_vfs_result_action result;
    enum micros_vfs_service_error error;

    if (
        state == NULL
        || message == NULL
        || io == NULL
        || action == NULL
    ) {
        return MICROS_VFS_SERVICE_ERROR_ARGUMENT;
    }
    clear_bytes(action, sizeof(*action));
    if (message->type == MICROS_VFS_MESSAGE_PM_CONTROL) {
        struct micros_vfs_control_result_action control_result;

        error = dispatch_pm_control_message(
            state,
            message,
            io,
            &control_result
        );
        if (error != MICROS_VFS_SERVICE_OK) {
            return error;
        }
        return publish_control_result(&control_result, action);
    }
    if (message->type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION) {
        uint32_t slot_mask = (UINT32_C(1) << MICROS_ENDPOINT_SLOT_BITS) - 1U;

        if (
            state->net_endpoint != 0U
            && endpoint_is_canonical(message->source)
            && (message->source & slot_mask) == (state->net_endpoint & slot_mask)
        ) {
            uint64_t events = read_u64_le(&message->payload[0]);
            uint32_t src_gen = message->source >> MICROS_ENDPOINT_SLOT_BITS;
            uint32_t cur_gen = state->net_endpoint >> MICROS_ENDPOINT_SLOT_BITS;

            if (
                message->reply_token != 0
                || events == 0
                || (events & ~MICROS_VFS_NET_EVENT_READY) != 0
                || !bytes_are_zero(&message->payload[8], 40)
            ) {
                return MICROS_VFS_SERVICE_ERROR_INVARIANT;
            }
            if (src_gen < cur_gen) {
                return MICROS_VFS_SERVICE_OK;
            }
            if (src_gen > cur_gen) {
                if (
                    micros_vfs_handle_net_endpoint_rotated(
                        state, message->source, io
                    ) != MICROS_VFS_CORE_OK
                ) {
                    return MICROS_VFS_SERVICE_ERROR_INVARIANT;
                }
            }
            if (micros_vfs_handle_net_notification(state, io) != MICROS_VFS_CORE_OK) {
                return MICROS_VFS_SERVICE_ERROR_INVARIANT;
            }
            return MICROS_VFS_SERVICE_OK;
        }
        if (state->rs_endpoint != 0U && message->source == state->rs_endpoint) {
            uint64_t events = read_u64_le(&message->payload[0]);

            if (
                message->reply_token != 0
                || events == 0
                || !bytes_are_zero(&message->payload[8], 40)
            ) {
                return MICROS_VFS_SERVICE_ERROR_INVARIANT;
            }
            if (
                (events & MICROS_RS_EVENT_RESTART) != 0U
                && state->net_endpoint != 0U
                && io->net_refresh_endpoint != NULL
            ) {
                micros_endpoint_t refreshed = io->net_refresh_endpoint(io->context, false);

                if (
                    endpoint_is_canonical(refreshed)
                    && (refreshed & slot_mask) == (state->net_endpoint & slot_mask)
                    && (refreshed >> MICROS_ENDPOINT_SLOT_BITS)
                        > (state->net_endpoint >> MICROS_ENDPOINT_SLOT_BITS)
                ) {
                    if (
                        micros_vfs_handle_net_endpoint_rotated(
                            state, refreshed, io
                        ) != MICROS_VFS_CORE_OK
                    ) {
                        return MICROS_VFS_SERVICE_ERROR_INVARIANT;
                    }
                }
            }
            return MICROS_VFS_SERVICE_OK;
        }
        error = dispatch_tty_notification(
            state,
            message,
            io,
            &result
        );
    } else {
        error = dispatch_application_message(
            state,
            message,
            io,
            &result
        );
    }
    if (error != MICROS_VFS_SERVICE_OK) {
        return error;
    }
    if (!result.active) {
        return MICROS_VFS_SERVICE_OK;
    }
    return publish_result(&result, action);
}

#include "lib/application/client_internal.h"

#include "micros/application_runtime.h"
#include "micros/grant.h"
#include "micros/runtime.h"
#include "micros/spawn.h"
#include "micros/vm_file.h"

enum micros_application_client_error micros_application_map_file(
    uint32_t descriptor, uint64_t offset, struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_MAP_FILE};

    if (result == NULL || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || offset % MICROS_VM_FILE_PAGE_SIZE != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_write_u32(message.payload, MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(message.payload + 8, descriptor);
    application_client_write_u64(message.payload + 16, offset);
    return application_client_vfs_call(&message, MICROS_VFS_MESSAGE_MAP_FILE, result);
}

enum micros_application_client_error micros_application_unmap_file(
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_UNMAP_FILE};

    application_client_write_u32(message.payload, MICROS_VFS_PROTOCOL_VERSION);
    return application_client_vfs_call(&message, MICROS_VFS_MESSAGE_UNMAP_FILE, result);
}

static enum micros_application_client_error application_client_vfs_grant_call(
    struct micros_application_client *client,
    struct micros_ipc_message *message,
    size_t grant_field,
    size_t page_offset,
    size_t grant_length,
    uint32_t permissions,
    struct micros_application_vfs_result *result
)
{
    struct micros_application_vfs_result candidate;
    micros_grant_t grant = MICROS_GRANT_NONE;
    enum micros_application_client_error error;
    bool revoked;
    uint32_t request_type = message->type;

    if (
        page_offset > sizeof(client->page)
        || grant_length > sizeof(client->page) - page_offset
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        grant = MICROS_GRANT_NONE;
        if (
            micros_runtime_grant_create(
                micros_application_vfs_endpoint,
                (uintptr_t)(client->page + page_offset),
                grant_length,
                permissions,
                &grant
            ) != MICROS_SYSCALL_ABI_OK
            || grant == MICROS_GRANT_NONE
        ) {
            return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
        }
        /* Pin after grant creation so kernel reclaim observes the active grant
         * and cannot age or evict the page between touch and server copy. */
        application_client_pin_buffer(
            (uintptr_t)(client->page + page_offset),
            grant_length,
            permissions
        );
        struct micros_ipc_message sent = *message;
        application_client_payload_write_u32(&sent, grant_field, grant);
        error = application_client_vfs_call(
            &sent,
            request_type,
            &candidate
        );
        revoked = micros_runtime_grant_revoke(grant)
            == MICROS_SYSCALL_ABI_OK;
        if (!revoked) {
            return MICROS_APPLICATION_CLIENT_ERROR_INVARIANT;
        }
        if (error != MICROS_APPLICATION_CLIENT_OK) {
            return error;
        }
        if (candidate.result == MICROS_VFS_RESULT_GRANT && attempt == 0) {
            continue;
        }
        *result = candidate;
        return MICROS_APPLICATION_CLIENT_OK;
    }
    return MICROS_APPLICATION_CLIENT_ERROR_RUNTIME;
}

static enum micros_application_client_error path_call_at(
    struct micros_application_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t type,
    uint32_t msg_flags,
    uint32_t open_flags,
    uint32_t mode,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = type};
    struct micros_application_vfs_result candidate;
    size_t path_size;

    if (
        client == NULL
        || result == NULL
        || (has_dirfd && dirfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY)
        || !application_client_string_size(
            path,
            MICROS_VFS_PATH_MAX,
            &path_size
        )
        || path_size == 1
        || (open_flags & ~MICROS_VFS_OPEN_DEFINED_MASK) != 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (has_dirfd) {
        msg_flags |= MICROS_VFS_PATH_AT_DIRFD;
        application_client_payload_write_u32(&message, 40, dirfd);
    }
    application_client_copy(client->page, path, path_size);
    application_client_payload_write_u32(&message, 0, MICROS_VFS_PROTOCOL_VERSION);
    application_client_payload_write_u32(&message, 4, msg_flags);
    application_client_payload_write_u32(&message, 12, (uint32_t)path_size);
    if (type == MICROS_VFS_MESSAGE_OPEN) {
        application_client_payload_write_u32(&message, 24, open_flags);
        application_client_payload_write_u32(&message, 28, mode);
    } else if (type == MICROS_VFS_MESSAGE_SWAPON) {
        application_client_payload_write_u32(&message, 24, mode);
    }
    enum micros_application_client_error error = application_client_vfs_grant_call(
        client, &message, 8, 0, path_size, MICROS_GRANT_PERMISSION_READ, &candidate);
    application_client_clear(client->page, path_size);
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        *result = candidate;
    }
    return error;
}

enum micros_application_client_error micros_application_openat(
    struct micros_application_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, uint32_t flags, uint32_t mode,
    struct micros_application_vfs_result *result
)
{
    return path_call_at(
        client, has_dirfd, dirfd, path, MICROS_VFS_MESSAGE_OPEN, 0, flags, mode, result
    );
}

enum micros_application_client_error micros_application_open(
    struct micros_application_client *client, const char *path, uint32_t flags, uint32_t mode,
    struct micros_application_vfs_result *result
)
{
    return micros_application_openat(client, false, 0, path, flags, mode, result);
}

enum micros_application_client_error micros_application_stat(
    struct micros_application_client *client, const char *path, struct micros_application_vfs_result *result
)
{
    return path_call_at(client, false, 0, path, MICROS_VFS_MESSAGE_STAT, 0, 0, 0, result);
}

enum micros_application_client_error micros_application_lstat(
    struct micros_application_client *client, const char *path, struct micros_application_vfs_result *result
)
{
    return path_call_at(
        client, false, 0, path, MICROS_VFS_MESSAGE_STAT, MICROS_VFS_STAT_NOFOLLOW, 0, 0, result
    );
}

enum micros_application_client_error micros_application_statat_info(
    struct micros_application_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, bool nofollow, struct micros_vfs_stat_info *info_out,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_STAT};
    struct micros_application_vfs_result candidate;
    size_t path_size;
    size_t grant_size;
    uint32_t msg_flags = nofollow ? MICROS_VFS_STAT_NOFOLLOW : 0U;
    enum micros_application_client_error error;

    if (
        client == NULL
        || info_out == NULL
        || result == NULL
        || (has_dirfd && dirfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY)
        || !application_client_string_size(path, MICROS_VFS_PATH_MAX, &path_size)
        || path_size == 1
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (has_dirfd) {
        msg_flags |= MICROS_VFS_PATH_AT_DIRFD;
        application_client_write_u32(&message.payload[40], dirfd);
    }
    grant_size = path_size > sizeof(*info_out) ? path_size : sizeof(*info_out);
    application_client_clear(client->page, grant_size);
    application_client_copy(client->page, path, path_size);
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], msg_flags);
    application_client_write_u32(&message.payload[12], (uint32_t)path_size);
    application_client_write_u32(&message.payload[24], (uint32_t)sizeof(*info_out));
    error = application_client_vfs_grant_call(
        client, &message, 8, 0, grant_size,
        MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, &candidate
    );
    if (error == MICROS_APPLICATION_CLIENT_OK && candidate.result == MICROS_VFS_RESULT_OK) {
        application_client_copy(info_out, client->page, sizeof(*info_out));
    }
    application_client_clear(client->page, grant_size);
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        *result = candidate;
    }
    return error;
}

static enum micros_application_client_error path_mode_call_at(
    struct micros_application_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t type,
    uint32_t msg_flags,
    uint32_t mode,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = type};
    struct micros_application_vfs_result candidate;
    size_t path_size;
    enum micros_application_client_error error;

    if (
        client == NULL
        || result == NULL
        || (has_dirfd && dirfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY)
        || !application_client_string_size(path, MICROS_VFS_PATH_MAX, &path_size)
        || path_size == 1
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (has_dirfd) {
        msg_flags |= MICROS_VFS_PATH_AT_DIRFD;
        application_client_payload_write_u32(&message, 40, dirfd);
    }
    application_client_copy(client->page, path, path_size);
    application_client_payload_write_u32(&message, 0, MICROS_VFS_PROTOCOL_VERSION);
    application_client_payload_write_u32(&message, 4, msg_flags);
    application_client_payload_write_u32(&message, 12, (uint32_t)path_size);
    application_client_payload_write_u32(&message, 24, mode);
    error = application_client_vfs_grant_call(
        client, &message, 8, 0, path_size, MICROS_GRANT_PERMISSION_READ, &candidate
    );
    application_client_clear(client->page, path_size);
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        *result = candidate;
    }
    return error;
}

static enum micros_application_client_error two_path_call_at(
    struct micros_application_client *client,
    bool has_old_dirfd,
    uint32_t old_dirfd,
    const char *old_path,
    bool has_new_dirfd,
    uint32_t new_dirfd,
    const char *new_path,
    uint32_t type,
    uint32_t msg_flags,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = type};
    struct micros_application_vfs_result candidate;
    size_t old_size;
    size_t new_size;
    enum micros_application_client_error error;

    if (
        client == NULL
        || result == NULL
        || (has_old_dirfd && old_dirfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY)
        || (has_new_dirfd && new_dirfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY)
        || !application_client_string_size(old_path, MICROS_VFS_TRANSFER_MAX, &old_size)
        || old_size == 1
        || !application_client_string_size(new_path, MICROS_VFS_TRANSFER_MAX, &new_size)
        || new_size == 1
        || old_size > MICROS_VFS_TRANSFER_MAX - new_size
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (has_old_dirfd) {
        msg_flags |= MICROS_VFS_PATH_AT_DIRFD;
        application_client_payload_write_u32(&message, 40, old_dirfd);
    }
    if (has_new_dirfd) {
        msg_flags |= MICROS_VFS_PATH_AT_DIRFD2;
        application_client_payload_write_u32(&message, 44, new_dirfd);
    }
    application_client_copy(client->page, old_path, old_size);
    application_client_copy(client->page + old_size, new_path, new_size);
    application_client_payload_write_u32(&message, 0, MICROS_VFS_PROTOCOL_VERSION);
    application_client_payload_write_u32(&message, 4, msg_flags);
    application_client_payload_write_u32(&message, 12, (uint32_t)old_size);
    application_client_payload_write_u32(&message, 24, (uint32_t)new_size);
    error = application_client_vfs_grant_call(
        client, &message, 8, 0, old_size + new_size, MICROS_GRANT_PERMISSION_READ, &candidate
    );
    application_client_clear(client->page, old_size + new_size);
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        *result = candidate;
    }
    return error;
}

enum micros_application_client_error micros_application_mkdirat(
    struct micros_application_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, uint32_t mode, struct micros_application_vfs_result *result
)
{
    return path_mode_call_at(client, has_dirfd, dirfd, path, MICROS_VFS_MESSAGE_MKDIR, 0, mode, result);
}

enum micros_application_client_error micros_application_mkdir(
    struct micros_application_client *client, const char *path, uint32_t mode,
    struct micros_application_vfs_result *result
)
{
    return micros_application_mkdirat(client, false, 0, path, mode, result);
}

enum micros_application_client_error micros_application_chdir(
    struct micros_application_client *client, const char *path,
    struct micros_application_vfs_result *result
)
{
    return path_call_at(client, false, 0, path, MICROS_VFS_MESSAGE_CHDIR, 0, 0, 0, result);
}

enum micros_application_client_error micros_application_chroot(
    struct micros_application_client *client, const char *path,
    struct micros_application_vfs_result *result
)
{
    return path_call_at(client, false, 0, path, MICROS_VFS_MESSAGE_CHROOT, 0, 0, 0, result);
}

static bool copy_wire_field(const char *src, char *dst, size_t cap, uint32_t *len_out)
{
    size_t len = 0;

    if (src == NULL) {
        *len_out = 0;
        return true;
    }
    while (src[len] != '\0') {
        if (len + 1 >= cap) {
            return false;
        }
        dst[len] = src[len];
        ++len;
    }
    dst[len] = '\0';
    *len_out = (uint32_t)len;
    return true;
}

enum micros_application_client_error micros_application_mount(
    struct micros_application_client *client,
    const char *source,
    const char *target,
    const char *fstype,
    uint32_t flags,
    const char *options,
    struct micros_application_vfs_result *result
)
{
    struct micros_vfs_mount_wire wire;
    struct micros_ipc_message message;
    enum micros_application_client_error error;

    if (client == NULL || target == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if ((flags & ~MICROS_VFS_MOUNT_DEFINED_MASK) != 0U) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&wire, sizeof(wire));
    wire.flags = flags;
    if (
        !copy_wire_field(fstype, wire.fstype, sizeof(wire.fstype), &wire.fstype_len)
        || !copy_wire_field(source, wire.source, sizeof(wire.source), &wire.source_len)
        || !copy_wire_field(target, wire.target, sizeof(wire.target), &wire.target_len)
        || !copy_wire_field(options, wire.options, sizeof(wire.options), &wire.options_len)
        || wire.target_len == 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_copy(client->page, &wire, sizeof(wire));
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_MOUNT;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[12], (uint32_t)sizeof(wire));
    error = application_client_vfs_grant_call(
        client, &message, 8, 0, sizeof(wire), MICROS_GRANT_PERMISSION_READ, result
    );
    application_client_clear(client->page, sizeof(wire));
    return error;
}

enum micros_application_client_error micros_application_umount(
    struct micros_application_client *client,
    const char *target,
    uint32_t flags,
    struct micros_application_vfs_result *result
)
{
    if (flags != 0U) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return path_call_at(client, false, 0, target, MICROS_VFS_MESSAGE_UMOUNT, 0, 0, 0, result);
}

enum micros_application_client_error micros_application_swapon(
    struct micros_application_client *client,
    const char *path,
    uint32_t swapflags,
    struct micros_application_vfs_result *result
)
{
    return path_call_at(client, false, 0, path, MICROS_VFS_MESSAGE_SWAPON, 0, 0, swapflags, result);
}

enum micros_application_client_error micros_application_swapoff(
    struct micros_application_client *client,
    const char *path,
    struct micros_application_vfs_result *result
)
{
    return path_call_at(client, false, 0, path, MICROS_VFS_MESSAGE_SWAPOFF, 0, 0, 0, result);
}

enum micros_application_client_error micros_application_blkctl(
    struct micros_application_client *client,
    struct micros_blkctl_wire *wire,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;
    enum micros_application_client_error error;

    if (client == NULL || wire == NULL || result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_copy(client->page, wire, sizeof(*wire));
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_BLKCTL;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[12], (uint32_t)sizeof(*wire));
    error = application_client_vfs_grant_call(
        client, &message, 8, 0, sizeof(*wire),
        MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, result
    );
    if (error == MICROS_APPLICATION_CLIENT_OK && result->result == MICROS_VFS_RESULT_OK) {
        application_client_copy(wire, client->page, sizeof(*wire));
    }
    {
        volatile uint8_t *vp = (volatile uint8_t *)client->page;
        for (size_t i = 0U; i < sizeof(*wire); ++i) {
            vp[i] = 0U;
        }
    }
    return error;
}

enum micros_application_client_error micros_application_mkfifoat(
    struct micros_application_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, uint32_t mode, struct micros_application_vfs_result *result
)
{
    return path_mode_call_at(client, has_dirfd, dirfd, path, MICROS_VFS_MESSAGE_MKFIFO, 0, mode, result);
}

enum micros_application_client_error micros_application_mkfifo(
    struct micros_application_client *client, const char *path, uint32_t mode,
    struct micros_application_vfs_result *result
)
{
    return micros_application_mkfifoat(client, false, 0, path, mode, result);
}

enum micros_application_client_error micros_application_unlinkat(
    struct micros_application_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, bool remove_dir, struct micros_application_vfs_result *result
)
{
    return path_call_at(
        client, has_dirfd, dirfd, path,
        remove_dir ? MICROS_VFS_MESSAGE_RMDIR : MICROS_VFS_MESSAGE_UNLINK, 0, 0, 0, result
    );
}

enum micros_application_client_error micros_application_unlink(
    struct micros_application_client *client, const char *path,
    struct micros_application_vfs_result *result
)
{
    return micros_application_unlinkat(client, false, 0, path, false, result);
}

enum micros_application_client_error micros_application_rmdir(
    struct micros_application_client *client, const char *path,
    struct micros_application_vfs_result *result
)
{
    return micros_application_unlinkat(client, false, 0, path, true, result);
}

enum micros_application_client_error micros_application_renameat(
    struct micros_application_client *client,
    bool has_old_dirfd, uint32_t old_dirfd, const char *old_path,
    bool has_new_dirfd, uint32_t new_dirfd, const char *new_path,
    struct micros_application_vfs_result *result
)
{
    return two_path_call_at(
        client, has_old_dirfd, old_dirfd, old_path, has_new_dirfd, new_dirfd, new_path,
        MICROS_VFS_MESSAGE_RENAME, 0, result
    );
}

enum micros_application_client_error micros_application_rename(
    struct micros_application_client *client, const char *old_path, const char *new_path,
    struct micros_application_vfs_result *result
)
{
    return micros_application_renameat(client, false, 0, old_path, false, 0, new_path, result);
}

enum micros_application_client_error micros_application_linkat(
    struct micros_application_client *client,
    bool has_old_dirfd, uint32_t old_dirfd, const char *old_path,
    bool has_new_dirfd, uint32_t new_dirfd, const char *new_path,
    bool nofollow, struct micros_application_vfs_result *result
)
{
    return two_path_call_at(
        client, has_old_dirfd, old_dirfd, old_path, has_new_dirfd, new_dirfd, new_path,
        MICROS_VFS_MESSAGE_LINK, nofollow ? MICROS_VFS_PATH_NOFOLLOW : 0U, result
    );
}

enum micros_application_client_error micros_application_link(
    struct micros_application_client *client, const char *old_path, const char *new_path,
    struct micros_application_vfs_result *result
)
{
    return micros_application_linkat(client, false, 0, old_path, false, 0, new_path, false, result);
}

enum micros_application_client_error micros_application_symlinkat(
    struct micros_application_client *client, const char *target,
    bool has_dirfd, uint32_t dirfd, const char *link_path,
    struct micros_application_vfs_result *result
)
{
    return two_path_call_at(
        client, false, 0, target, has_dirfd, dirfd, link_path,
        MICROS_VFS_MESSAGE_SYMLINK, 0, result
    );
}

enum micros_application_client_error micros_application_symlink(
    struct micros_application_client *client, const char *target, const char *link_path,
    struct micros_application_vfs_result *result
)
{
    return micros_application_symlinkat(client, target, false, 0, link_path, result);
}

enum micros_application_client_error micros_application_readlinkat(
    struct micros_application_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, size_t count, struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_READLINK};
    struct micros_application_vfs_result candidate;
    size_t path_size;
    size_t grant_size;
    enum micros_application_client_error error;

    if (
        client == NULL
        || result == NULL
        || (has_dirfd && dirfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY)
        || count == 0
        || !application_client_string_size(path, MICROS_VFS_PATH_MAX, &path_size)
        || path_size == 1
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (count > MICROS_VFS_TRANSFER_MAX) {
        count = MICROS_VFS_TRANSFER_MAX;
    }
    if (has_dirfd) {
        application_client_write_u32(&message.payload[4], MICROS_VFS_PATH_AT_DIRFD);
        application_client_write_u32(&message.payload[40], dirfd);
    }
    grant_size = path_size > count ? path_size : count;
    application_client_copy(client->page, path, path_size);
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[12], (uint32_t)path_size);
    application_client_write_u32(&message.payload[24], (uint32_t)count);
    error = application_client_vfs_grant_call(
        client, &message, 8, 0, grant_size,
        MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, &candidate
    );
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        application_client_clear(client->page, grant_size);
        return error;
    }
    if (candidate.result == MICROS_VFS_RESULT_OK && candidate.count > count) {
        application_client_clear(client->page, grant_size);
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    if (candidate.result != MICROS_VFS_RESULT_OK) {
        application_client_clear(client->page, path_size);
    }
    *result = candidate;
    return error;
}

enum micros_application_client_error micros_application_readlink(
    struct micros_application_client *client, const char *path, size_t count,
    struct micros_application_vfs_result *result
)
{
    return micros_application_readlinkat(client, false, 0, path, count, result);
}

enum micros_application_client_error micros_application_truncate(
    struct micros_application_client *client, const char *path, int64_t length,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_TRUNCATE};
    struct micros_application_vfs_result candidate;
    size_t path_size;
    enum micros_application_client_error error;

    if (
        client == NULL
        || result == NULL
        || !application_client_string_size(path, MICROS_VFS_PATH_MAX, &path_size)
        || path_size == 1
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_copy(client->page, path, path_size);
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[12], (uint32_t)path_size);
    application_client_write_u64(&message.payload[24], (uint64_t)length);
    error = application_client_vfs_grant_call(
        client, &message, 8, 0, path_size, MICROS_GRANT_PERMISSION_READ, &candidate
    );
    application_client_clear(client->page, path_size);
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        *result = candidate;
    }
    return error;
}

enum micros_application_client_error micros_application_close(
    uint32_t descriptor,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;

    if (
        descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || result == NULL
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_CLOSE;
    application_client_payload_write_u32(&message, 0, MICROS_VFS_PROTOCOL_VERSION);
    application_client_payload_write_u32(&message, 8, descriptor);
    return application_client_vfs_call(
        &message,
        MICROS_VFS_MESSAGE_CLOSE,
        result
    );
}

static enum micros_application_client_error descriptor_call(
    uint32_t type, uint32_t descriptor, uint32_t selector, uint64_t argument,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = type};

    application_client_payload_write_u32(&message, 0, MICROS_VFS_PROTOCOL_VERSION);
    application_client_payload_write_u32(&message, 8, descriptor);
    application_client_payload_write_u32(&message, 12, selector);
    application_client_payload_write_u64(&message, 16, argument);
    return application_client_vfs_call(&message, type, result);
}

enum micros_application_client_error micros_application_pipe_flags(
    uint32_t fd_flags, uint32_t open_flags, struct micros_application_vfs_result *result
)
{
    if ((fd_flags & ~MICROS_VFS_FD_DEFINED_MASK) != 0
        || (open_flags & ~MICROS_VFS_OPEN_NONBLOCK) != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return descriptor_call(MICROS_VFS_MESSAGE_PIPE, fd_flags, open_flags, 0, result);
}

enum micros_application_client_error micros_application_pipe(
    uint32_t flags, struct micros_application_vfs_result *result
)
{
    return micros_application_pipe_flags(flags, 0, result);
}

enum micros_application_client_error micros_application_dup(
    uint32_t descriptor, uint32_t minimum, uint32_t flags, struct micros_application_vfs_result *result
)
{
    return descriptor_call(MICROS_VFS_MESSAGE_DUP, descriptor, minimum, flags, result);
}

enum micros_application_client_error micros_application_dup2(
    uint32_t descriptor, uint32_t target, uint32_t flags, struct micros_application_vfs_result *result
)
{
    return descriptor_call(MICROS_VFS_MESSAGE_DUP2, descriptor, target, flags, result);
}

enum micros_application_client_error micros_application_dup3(
    uint32_t descriptor, uint32_t target, uint32_t flags, struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_DUP2};

    if (result == NULL || (flags & ~MICROS_VFS_FD_DEFINED_MASK) != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_payload_write_u32(&message, 0, MICROS_VFS_PROTOCOL_VERSION);
    application_client_payload_write_u32(&message, 4, MICROS_VFS_DUP2_REJECT_SAME);
    application_client_payload_write_u32(&message, 8, descriptor);
    application_client_payload_write_u32(&message, 12, target);
    application_client_payload_write_u32(&message, 16, flags);
    return application_client_vfs_call(&message, MICROS_VFS_MESSAGE_DUP2, result);
}

enum micros_application_client_error micros_application_fcntl(
    uint32_t descriptor, enum micros_vfs_fcntl_command command, uint32_t argument,
    struct micros_application_vfs_result *result
)
{
    struct micros_application_vfs_result reply;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    enum micros_application_client_error error = descriptor_call(
        MICROS_VFS_MESSAGE_FCNTL, descriptor, command, argument, &reply);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (reply.result == MICROS_VFS_RESULT_OK) {
        switch (command) {
        case MICROS_VFS_FCNTL_GETFD:
            if ((reply.descriptor & ~MICROS_VFS_FD_DEFINED_MASK) != 0) {
                return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
            }
            break;
        case MICROS_VFS_FCNTL_SETFD:
            if (reply.descriptor != 0) {
                return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
            }
            break;
        case MICROS_VFS_FCNTL_GETFL:
            if (
                (reply.descriptor & MICROS_VFS_ACCESS_DEFINED_MASK) == 0
                || (reply.descriptor & ~(MICROS_VFS_ACCESS_DEFINED_MASK
                                         | MICROS_VFS_STATUS_FLAGS_MASK)) != 0
            ) {
                return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
            }
            break;
        case MICROS_VFS_FCNTL_SETFL:
            if (reply.descriptor != 0) {
                return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
            }
            break;
        default:
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
    }
    *result = reply;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_flock(
    uint32_t descriptor, enum micros_vfs_flock_command command,
    enum micros_vfs_lock_type lock_type, enum micros_vfs_seek_whence whence,
    int64_t start, int64_t length, struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_FLOCK};
    struct micros_application_vfs_result reply;
    enum micros_application_client_error error;

    if (result == NULL || (uint32_t)lock_type > UINT16_MAX || (uint32_t)whence > UINT16_MAX) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], descriptor);
    application_client_write_u32(&message.payload[12], (uint32_t)command);
    application_client_write_u32(
        &message.payload[16],
        ((uint32_t)whence << 16) | ((uint32_t)lock_type & UINT32_C(0xffff))
    );
    application_client_write_u64(&message.payload[24], (uint64_t)start);
    application_client_write_u64(&message.payload[32], (uint64_t)length);
    error = application_client_vfs_call(&message, MICROS_VFS_MESSAGE_FLOCK, &reply);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (reply.result == MICROS_VFS_RESULT_OK) {
        if (command == MICROS_VFS_FLOCK_GETLK || command == MICROS_VFS_FLOCK_OFD_GETLK) {
            if (reply.descriptor != MICROS_VFS_LOCK_RD && reply.descriptor != MICROS_VFS_LOCK_WR
                && reply.descriptor != MICROS_VFS_LOCK_UN) {
                return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
            }
        } else if (reply.descriptor != 0 || reply.count != 0 || reply.position != 0
                   || reply.uid != 0 || reply.gid != 0) {
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
    }
    *result = reply;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_poll(
    uint32_t want_in, uint32_t want_out, uint32_t check_valid, uint32_t flags,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_POLL};

    if (result == NULL || (flags & ~MICROS_VFS_POLL_BLOCK) != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], flags);
    application_client_write_u32(&message.payload[8], want_in);
    application_client_write_u32(&message.payload[12], want_out);
    application_client_write_u32(&message.payload[16], check_valid);
    return application_client_vfs_call(&message, MICROS_VFS_MESSAGE_POLL, result);
}

enum micros_application_client_error micros_application_lseek(
    uint32_t descriptor, int64_t offset, enum micros_vfs_seek_whence whence,
    struct micros_application_vfs_result *result
)
{
    return descriptor_call(MICROS_VFS_MESSAGE_LSEEK, descriptor, whence, (uint64_t)offset, result);
}

enum micros_application_client_error micros_application_fstat(
    uint32_t descriptor, struct micros_application_vfs_result *result
)
{
    return descriptor_call(MICROS_VFS_MESSAGE_FSTAT, descriptor, 0, 0, result);
}

enum micros_application_client_error micros_application_fstat_info(
    struct micros_application_client *client, uint32_t descriptor,
    struct micros_vfs_stat_info *info_out, struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_FSTAT};
    struct micros_application_vfs_result candidate;
    enum micros_application_client_error error;

    if (
        client == NULL
        || info_out == NULL
        || result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(client->page, sizeof(*info_out));
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], descriptor);
    application_client_write_u32(&message.payload[24], (uint32_t)sizeof(*info_out));
    error = application_client_vfs_grant_call(
        client, &message, 12, 0, sizeof(*info_out), MICROS_GRANT_PERMISSION_WRITE, &candidate
    );
    if (error == MICROS_APPLICATION_CLIENT_OK && candidate.result == MICROS_VFS_RESULT_OK) {
        application_client_copy(info_out, client->page, sizeof(*info_out));
    }
    application_client_clear(client->page, sizeof(*info_out));
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        *result = candidate;
    }
    return error;
}

enum micros_application_client_error micros_application_fchdir(
    uint32_t descriptor, struct micros_application_vfs_result *result
)
{
    if (result == NULL || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return descriptor_call(MICROS_VFS_MESSAGE_FCHDIR, descriptor, 0, 0, result);
}

enum micros_application_client_error micros_application_ftruncate(
    uint32_t descriptor, int64_t length, struct micros_application_vfs_result *result
)
{
    return descriptor_call(MICROS_VFS_MESSAGE_FTRUNCATE, descriptor, 0, (uint64_t)length, result);
}

enum micros_application_client_error micros_application_fsync(
    uint32_t descriptor, struct micros_application_vfs_result *result
)
{
    return descriptor_call(MICROS_VFS_MESSAGE_FSYNC, descriptor, 0, 0, result);
}

static enum micros_application_client_error application_client_transfer(
    struct micros_application_client *client,
    uint32_t request_type,
    uint32_t descriptor,
    size_t page_offset,
    size_t count,
    uint32_t permissions,
    uint64_t deadline,
    uint8_t interval,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_vfs_result candidate;
    enum micros_application_client_error error;

    if (
        client == NULL
        || result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || count == 0
        || page_offset > sizeof(client->page)
        || count > sizeof(client->page) - page_offset
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = request_type;
    application_client_payload_write_u32(&message, 0, MICROS_VFS_PROTOCOL_VERSION);
    if (deadline != 0) {
        application_client_payload_write_u32(
            &message, 4, MICROS_VFS_READ_FLAG_NONBLOCK | MICROS_VFS_READ_FLAG_DEADLINE
        );
        application_client_payload_write_u64(&message, 32, deadline);
        application_client_payload_write_u32(&message, 40, interval);
    }
    application_client_payload_write_u32(&message, 8, descriptor);
    application_client_payload_write_u32(&message, 24, (uint32_t)count);
    error = application_client_vfs_grant_call(
        client,
        &message,
        12,
        page_offset,
        count,
        permissions,
        &candidate
    );
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (
        candidate.result == MICROS_VFS_RESULT_OK
        && candidate.count > count
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    if (deadline != 0
        && (candidate.mode != 0 || (candidate.result == MICROS_VFS_RESULT_OK && candidate.count != 0
                                    && candidate.position == 0))) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error application_client_write_staged(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t page_offset,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    return application_client_transfer(
        client,
        MICROS_VFS_MESSAGE_WRITE,
        descriptor,
        page_offset,
        count,
        MICROS_GRANT_PERMISSION_READ,
        0,
        0,
        result
    );
}

enum micros_application_client_error micros_application_read_before(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t count,
    uint64_t deadline,
    uint8_t interbyte_deciseconds,
    struct micros_application_vfs_result *result
)
{
    if (
        client == NULL
        || result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || count == 0
        || count > sizeof(client->page)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(client->page, count);
    return application_client_transfer(
        client,
        MICROS_VFS_MESSAGE_READ,
        descriptor,
        0,
        count,
        MICROS_GRANT_PERMISSION_WRITE,
        deadline,
        interbyte_deciseconds,
        result
    );
}

enum micros_application_client_error micros_application_read(
    struct micros_application_client *client, uint32_t descriptor, size_t count,
    struct micros_application_vfs_result *result
)
{
    return micros_application_read_before(client, descriptor, count, 0, 0, result);
}

enum micros_application_client_error micros_application_tty_ioctl(
    struct micros_application_client *client, uint32_t descriptor, uint32_t command,
    uint64_t argument, size_t count, uint32_t permission,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_TTY_IOCTL};

    if (result == NULL || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY || count > MICROS_VFS_TRANSFER_MAX
        || (count != 0 && (client == NULL || argument != 0
                          || (permission != MICROS_GRANT_PERMISSION_READ
                              && permission != MICROS_GRANT_PERMISSION_WRITE)))) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_write_u32(message.payload, MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(message.payload + 8, descriptor);
    application_client_write_u32(message.payload + 12, command);
    application_client_write_u64(message.payload + 16, argument);
    application_client_write_u32(message.payload + 28, (uint32_t)count);
    if (count == 0) {
        return application_client_vfs_call(&message, message.type, result);
    }
    struct micros_application_vfs_result candidate;
    enum micros_application_client_error error = application_client_vfs_grant_call(
        client, &message, 24, 0, count, permission, &candidate
    );

    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (candidate.count > count || (permission == MICROS_GRANT_PERMISSION_READ && candidate.count != 0)) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_write(
    struct micros_application_client *client,
    uint32_t descriptor,
    const uint8_t *bytes,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    uintptr_t page_start;
    uintptr_t page_end;
    uintptr_t source_start;

    if (
        client == NULL
        || result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || bytes == NULL
        || count == 0
        || count > sizeof(client->page)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    page_start = (uintptr_t)client->page;
    page_end = page_start + sizeof(client->page);
    source_start = (uintptr_t)bytes;
    if (source_start < page_start && (size_t)(page_start - source_start) < count) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (source_start >= page_start && source_start < page_end) {
        size_t page_offset = (size_t)(source_start - page_start);

        if (count > sizeof(client->page) - page_offset) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
        return application_client_write_staged(
            client,
            descriptor,
            page_offset,
            count,
            result
        );
    }
    application_client_copy(client->page, bytes, count);
    return application_client_write_staged(
        client,
        descriptor,
        0,
        count,
        result
    );
}

enum micros_application_client_error micros_application_getdents(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    if (
        client == NULL
        || result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || count == 0
        || count > sizeof(client->page)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(client->page, count);
    return application_client_transfer(
        client,
        MICROS_VFS_MESSAGE_GETDENTS,
        descriptor,
        0,
        count,
        MICROS_GRANT_PERMISSION_WRITE,
        0,
        0,
        result
    );
}

enum micros_application_client_error micros_application_getdents_posix(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_vfs_result candidate;
    enum micros_application_client_error error;

    if (
        result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || count > MICROS_VFS_TRANSFER_MAX
        || (count != 0 && client == NULL)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_GETDENTS;
    application_client_payload_write_u32(&message, 0, MICROS_VFS_PROTOCOL_VERSION);
    application_client_payload_write_u32(&message, 4, MICROS_VFS_GETDENTS_POSIX);
    application_client_payload_write_u32(&message, 8, descriptor);
    application_client_payload_write_u32(&message, 24, (uint32_t)count);
    if (count == 0) {
        error = application_client_vfs_call(&message, MICROS_VFS_MESSAGE_GETDENTS, &candidate);
    } else {
        application_client_clear(client->page, count);
        error = application_client_vfs_grant_call(
            client, &message, 12, 0, count, MICROS_GRANT_PERMISSION_WRITE, &candidate
        );
    }
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (candidate.result == MICROS_VFS_RESULT_OK
        && (candidate.mode != MICROS_VFS_GETDENTS_POSIX || candidate.count > count)) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_socket_call(
    struct micros_application_client *client,
    uint32_t descriptor_or_domain,
    enum micros_vfs_socket_command command,
    uint32_t argument,
    uint32_t grant_permission,
    size_t grant_length,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_SOCKET};

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_write_u32(message.payload + 0, MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(message.payload + 8, descriptor_or_domain);
    application_client_write_u32(message.payload + 12, (uint32_t)command);
    application_client_write_u32(message.payload + 16, argument);
    if (grant_permission == 0) {
        if (grant_length != 0) {
            return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
        }
        return application_client_vfs_call(&message, MICROS_VFS_MESSAGE_SOCKET, result);
    }
    if (client == NULL || grant_length == 0 || grant_length > sizeof(client->page)) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_write_u32(message.payload + 32, (uint32_t)grant_length);
    return application_client_vfs_grant_call(
        client, &message, 20, 0, grant_length, grant_permission, result
    );
}

enum micros_application_client_error micros_application_umask(
    uint32_t mask,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || (mask & ~MICROS_VFS_MODE_PERMISSIONS) != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_UMASK;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], mask);
    return application_client_vfs_call(&message, message.type, result);
}

enum micros_application_client_error micros_application_fchmodat(
    struct micros_application_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t mode,
    bool nofollow,
    struct micros_application_vfs_result *result
)
{
    if ((mode & ~MICROS_VFS_MODE_PERMISSIONS) != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return path_mode_call_at(
        client, has_dirfd, dirfd, path, MICROS_VFS_MESSAGE_CHMOD,
        nofollow ? MICROS_VFS_PATH_NOFOLLOW : 0U, mode, result
    );
}

enum micros_application_client_error micros_application_chmod(
    struct micros_application_client *client,
    const char *path,
    uint32_t mode,
    struct micros_application_vfs_result *result
)
{
    return micros_application_fchmodat(client, false, 0, path, mode, false, result);
}

enum micros_application_client_error micros_application_fchmod(
    uint32_t descriptor,
    uint32_t mode,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;

    if (
        result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || (mode & ~MICROS_VFS_MODE_PERMISSIONS) != 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_FCHMOD;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], descriptor);
    application_client_write_u32(&message.payload[12], mode);
    return application_client_vfs_call(&message, message.type, result);
}

enum micros_application_client_error micros_application_fchownat(
    struct micros_application_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t uid,
    uint32_t gid,
    bool nofollow,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_CHOWN};
    struct micros_application_vfs_result candidate;
    size_t path_size;
    uint32_t msg_flags = nofollow ? MICROS_VFS_PATH_NOFOLLOW : 0U;
    enum micros_application_client_error error;

    if (
        client == NULL
        || result == NULL
        || (has_dirfd && dirfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY)
        || !application_client_string_size(path, MICROS_VFS_PATH_MAX, &path_size)
        || path_size == 1
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (has_dirfd) {
        msg_flags |= MICROS_VFS_PATH_AT_DIRFD;
        application_client_write_u32(&message.payload[40], dirfd);
    }
    application_client_copy(client->page, path, path_size);
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], msg_flags);
    application_client_write_u32(&message.payload[12], (uint32_t)path_size);
    application_client_write_u32(&message.payload[24], uid);
    application_client_write_u32(&message.payload[28], gid);
    error = application_client_vfs_grant_call(
        client, &message, 8, 0, path_size, MICROS_GRANT_PERMISSION_READ, &candidate
    );
    application_client_clear(client->page, path_size);
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        *result = candidate;
    }
    return error;
}

enum micros_application_client_error micros_application_chown(
    struct micros_application_client *client,
    const char *path,
    uint32_t uid,
    uint32_t gid,
    struct micros_application_vfs_result *result
)
{
    return micros_application_fchownat(client, false, 0, path, uid, gid, false, result);
}

enum micros_application_client_error micros_application_fchown(
    uint32_t descriptor,
    uint32_t uid,
    uint32_t gid,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_FCHOWN;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], descriptor);
    application_client_write_u32(&message.payload[12], uid);
    application_client_write_u32(&message.payload[16], gid);
    return application_client_vfs_call(&message, message.type, result);
}

enum micros_application_client_error micros_application_faccessat(
    struct micros_application_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t mode,
    struct micros_application_vfs_result *result
)
{
    if ((mode & ~MICROS_VFS_ACCESS_FLAGS_MASK) != 0) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    return path_mode_call_at(client, has_dirfd, dirfd, path, MICROS_VFS_MESSAGE_ACCESS, 0, mode, result);
}

enum micros_application_client_error micros_application_access(
    struct micros_application_client *client,
    const char *path,
    uint32_t mode,
    struct micros_application_vfs_result *result
)
{
    return micros_application_faccessat(client, false, 0, path, mode, result);
}

enum micros_application_client_error micros_application_utimensat(
    struct micros_application_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    bool nofollow,
    const struct micros_vfs_utimens *utimens,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_UTIMENS};
    struct micros_application_vfs_result candidate;
    size_t path_size;
    size_t total;
    uint32_t msg_flags = nofollow ? MICROS_VFS_PATH_NOFOLLOW : 0U;
    enum micros_application_client_error error;

    if (
        client == NULL
        || utimens == NULL
        || result == NULL
        || utimens->reserved != 0
        || (has_dirfd && dirfd >= MICROS_SPAWN_DESCRIPTOR_CAPACITY)
        || !application_client_string_size(
            path, MICROS_VFS_PATH_MAX - sizeof(*utimens), &path_size
        )
        || path_size == 1
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    if (has_dirfd) {
        msg_flags |= MICROS_VFS_PATH_AT_DIRFD;
        application_client_write_u32(&message.payload[40], dirfd);
    }
    total = sizeof(*utimens) + path_size;
    application_client_copy(client->page, utimens, sizeof(*utimens));
    application_client_copy(client->page + sizeof(*utimens), path, path_size);
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[4], msg_flags);
    application_client_write_u32(&message.payload[12], (uint32_t)path_size);
    error = application_client_vfs_grant_call(
        client, &message, 8, 0, total, MICROS_GRANT_PERMISSION_READ, &candidate
    );
    application_client_clear(client->page, total);
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        *result = candidate;
    }
    return error;
}

enum micros_application_client_error micros_application_futimens(
    uint32_t descriptor,
    const struct micros_vfs_utimens *utimens,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;

    if (
        utimens == NULL
        || result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || utimens->reserved != 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_FUTIMENS;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], descriptor);
    application_client_write_u32(&message.payload[12], utimens->flags);
    application_client_write_u64(&message.payload[16], utimens->atime_ns);
    application_client_write_u64(&message.payload[24], utimens->mtime_ns);
    return application_client_vfs_call(&message, message.type, result);
}

enum micros_application_client_error micros_application_map_auth_pin(
    uint32_t descriptor,
    uint32_t flags,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;

    if (
        result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
        || (flags & ~MICROS_VFS_MAP_IO_AUTH_DEFINED_MASK) != 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_MAP_IO;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], MICROS_VFS_MAP_IO_AUTH_PIN);
    application_client_write_u32(&message.payload[12], descriptor);
    application_client_write_u32(&message.payload[16], flags);
    return application_client_vfs_call(&message, message.type, result);
}

enum micros_application_client_error micros_application_map_unpin(
    uint32_t pin_id,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL || pin_id >= MICROS_VFS_MAP_PIN_CAPACITY) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_MAP_IO;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], MICROS_VFS_MAP_IO_UNPIN);
    application_client_write_u32(&message.payload[12], pin_id);
    return application_client_vfs_call(&message, message.type, result);
}

enum micros_application_client_error micros_application_map_pread(
    struct micros_application_client *client,
    uint32_t descriptor,
    uint32_t flags,
    int64_t offset,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_vfs_result candidate;
    enum micros_application_client_error error;
    uint32_t limit = (flags & MICROS_VFS_MAP_IO_USER_FD) != 0
        ? MICROS_SPAWN_DESCRIPTOR_CAPACITY : MICROS_VFS_MAP_PIN_CAPACITY;

    if (
        result == NULL
        || descriptor >= limit
        || (flags & ~MICROS_VFS_MAP_IO_USER_FD) != 0
        || offset < 0
        || count > MICROS_VFS_TRANSFER_MAX
        || (count != 0 && client == NULL)
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_MAP_IO;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], MICROS_VFS_MAP_IO_PREAD);
    application_client_write_u32(&message.payload[12], descriptor);
    application_client_write_u32(&message.payload[16], flags);
    application_client_write_u64(&message.payload[24], (uint64_t)offset);
    application_client_write_u64(&message.payload[40], (uint64_t)count);
    if (count == 0) {
        return application_client_vfs_call(&message, message.type, result);
    }
    error = application_client_vfs_grant_call(
        client, &message, 20, 0, count, MICROS_GRANT_PERMISSION_WRITE, &candidate
    );
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (candidate.result == MICROS_VFS_RESULT_OK && candidate.count > count) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_map_pwrite(
    struct micros_application_client *client,
    uint32_t descriptor,
    uint32_t flags,
    int64_t offset,
    const uint8_t *bytes,
    size_t count,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_vfs_result candidate;
    enum micros_application_client_error error;
    uint32_t limit = (flags & MICROS_VFS_MAP_IO_USER_FD) != 0
        ? MICROS_SPAWN_DESCRIPTOR_CAPACITY : MICROS_VFS_MAP_PIN_CAPACITY;

    if (
        result == NULL
        || descriptor >= limit
        || (flags & ~(MICROS_VFS_MAP_IO_USER_FD | MICROS_VFS_MAP_IO_CLAMP_EOF | MICROS_VFS_MAP_IO_FSYNC)) != 0
        || offset < 0
        || count > MICROS_VFS_TRANSFER_MAX
        || (count != 0 && (client == NULL || bytes == NULL))
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_MAP_IO;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], MICROS_VFS_MAP_IO_PWRITE);
    application_client_write_u32(&message.payload[12], descriptor);
    application_client_write_u32(&message.payload[16], flags);
    application_client_write_u64(&message.payload[24], (uint64_t)offset);
    application_client_write_u64(&message.payload[40], (uint64_t)count);
    if (count == 0) {
        return application_client_vfs_call(&message, message.type, result);
    }
    if (bytes != client->page) {
        application_client_copy(client->page, bytes, count);
    }
    error = application_client_vfs_grant_call(
        client, &message, 20, 0, count, MICROS_GRANT_PERMISSION_READ, &candidate
    );
    application_client_clear(client->page, count);
    if (error != MICROS_APPLICATION_CLIENT_OK) {
        return error;
    }
    if (candidate.result == MICROS_VFS_RESULT_OK && candidate.count > count) {
        return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
    }
    *result = candidate;
    return MICROS_APPLICATION_CLIENT_OK;
}

enum micros_application_client_error micros_application_map_populate(
    uint32_t pin_id,
    uint32_t flags,
    int64_t file_offset,
    uint64_t virtual_address,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;

    if (
        result == NULL
        || pin_id >= MICROS_VFS_MAP_PIN_CAPACITY
        || (flags & ~MICROS_VFS_MAP_IO_POPULATE_OVERWRITE) != 0
        || file_offset < 0
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_MAP_IO;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], MICROS_VFS_MAP_IO_POPULATE);
    application_client_write_u32(&message.payload[12], pin_id);
    application_client_write_u32(&message.payload[16], flags);
    application_client_write_u64(&message.payload[24], (uint64_t)file_offset);
    application_client_write_u64(&message.payload[32], virtual_address);
    return application_client_vfs_call(&message, message.type, result);
}

enum micros_application_client_error micros_application_sync(
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;

    if (result == NULL) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_SYNC;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    return application_client_vfs_call(&message, message.type, result);
}

enum micros_application_client_error micros_application_statvfs(
    struct micros_application_client *client,
    const char *path,
    struct micros_vfs_statvfs *out,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_STATVFS};
    struct micros_application_vfs_result candidate;
    size_t path_size;
    size_t grant_size;
    enum micros_application_client_error error;

    if (
        client == NULL
        || out == NULL
        || result == NULL
        || !application_client_string_size(path, MICROS_VFS_PATH_MAX, &path_size)
        || path_size == 1
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    grant_size = path_size > sizeof(*out) ? path_size : sizeof(*out);
    application_client_clear(client->page, grant_size);
    application_client_copy(client->page, path, path_size);
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[12], (uint32_t)path_size);
    application_client_write_u32(&message.payload[24], (uint32_t)sizeof(*out));
    error = application_client_vfs_grant_call(
        client, &message, 8, 0, grant_size,
        MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE, &candidate
    );
    if (error == MICROS_APPLICATION_CLIENT_OK && candidate.result == MICROS_VFS_RESULT_OK) {
        if (candidate.count != sizeof(*out)) {
            application_client_clear(client->page, grant_size);
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
        application_client_copy(out, client->page, sizeof(*out));
    }
    application_client_clear(client->page, grant_size);
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        *result = candidate;
    }
    return error;
}

enum micros_application_client_error micros_application_fstatvfs(
    struct micros_application_client *client,
    uint32_t descriptor,
    struct micros_vfs_statvfs *out,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message = {.type = MICROS_VFS_MESSAGE_FSTATVFS};
    struct micros_application_vfs_result candidate;
    enum micros_application_client_error error;

    if (
        client == NULL
        || out == NULL
        || result == NULL
        || descriptor >= MICROS_SPAWN_DESCRIPTOR_CAPACITY
    ) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(client->page, sizeof(*out));
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[8], descriptor);
    application_client_write_u32(&message.payload[24], (uint32_t)sizeof(*out));
    error = application_client_vfs_grant_call(
        client, &message, 12, 0, sizeof(*out), MICROS_GRANT_PERMISSION_WRITE, &candidate
    );
    if (error == MICROS_APPLICATION_CLIENT_OK && candidate.result == MICROS_VFS_RESULT_OK) {
        if (candidate.count != sizeof(*out)) {
            application_client_clear(client->page, sizeof(*out));
            return MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL;
        }
        application_client_copy(out, client->page, sizeof(*out));
    }
    application_client_clear(client->page, sizeof(*out));
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        *result = candidate;
    }
    return error;
}

enum micros_application_client_error micros_application_vfs_unveil(
    struct micros_application_client *client,
    const char *path,
    uint32_t perms,
    uint32_t flags,
    struct micros_application_vfs_result *result
)
{
    struct micros_ipc_message message;
    struct micros_application_vfs_result candidate;
    size_t path_size = 0U;
    enum micros_application_client_error error;

    if (result == NULL || (path != NULL && client == NULL)) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_clear(&message, sizeof(message));
    message.type = MICROS_VFS_MESSAGE_UNVEIL;
    application_client_write_u32(&message.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(&message.payload[24], perms);
    application_client_write_u32(&message.payload[28], flags);
    if (path == NULL) {
        return application_client_vfs_call(&message, message.type, result);
    }
    if (!application_client_string_size(path, MICROS_VFS_PATH_MAX, &path_size) || path_size < 2U) {
        return MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT;
    }
    application_client_copy(client->page, path, path_size);
    application_client_write_u32(&message.payload[12], (uint32_t)path_size);
    error = application_client_vfs_grant_call(
        client, &message, 8, 0, path_size, MICROS_GRANT_PERMISSION_READ, &candidate
    );
    application_client_clear(client->page, path_size);
    if (error == MICROS_APPLICATION_CLIENT_OK) {
        *result = candidate;
    }
    return error;
}

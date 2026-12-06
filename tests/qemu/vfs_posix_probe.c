#include <stdbool.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/ramfs.h"
#include "user/common/text.h"

static struct micros_application_client client;

static bool close_fd(uint32_t descriptor)
{
    struct micros_application_vfs_result result;

    return micros_application_close(descriptor, &result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK;
}

static bool fd_flags_are(uint32_t fd, uint32_t flags)
{
    struct micros_application_vfs_result result;

    return micros_application_fcntl(fd, MICROS_VFS_FCNTL_GETFD, 0, &result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK && result.descriptor == flags;
}

static bool write_pattern(void)
{
    struct micros_application_vfs_result result;

    /* An explicit spawn duplication clears the child flag, even at fd 1. */
    if (!fd_flags_are(1, 0)
        || micros_application_fstat(1, &result) != MICROS_APPLICATION_CLIENT_OK
        || result.result != MICROS_VFS_RESULT_OK || (result.mode & MICROS_RAMFS_MODE_TYPE_MASK) != MICROS_VFS_MODE_FIFO) {
        return false;
    }
    for (size_t chunk = 0; chunk < 2; ++chunk) {
        for (size_t i = 0; i < MICROS_VFS_PIPE_BUF; ++i) {
            client.page[i] = (uint8_t)(i + chunk * 73);
        }
        if (micros_application_write(&client, 1, client.page, MICROS_VFS_PIPE_BUF, &result)
                != MICROS_APPLICATION_CLIENT_OK || result.result != MICROS_VFS_RESULT_OK
            || result.count != MICROS_VFS_PIPE_BUF || result.position != 0) {
            return false;
        }
    }
    return true; /* PM exit cleanup closes stdout. */
}

static bool read_pattern(uint32_t fd)
{
    struct micros_application_vfs_result result;
    size_t total = 0;

    for (;;) {
        if (micros_application_read(&client, fd, 601, &result) != MICROS_APPLICATION_CLIENT_OK
            || result.result != MICROS_VFS_RESULT_OK || result.position != 0) {
            return false;
        }
        if (result.count == 0) {
            return total == 2 * MICROS_VFS_PIPE_BUF;
        }
        if (result.count > 2 * MICROS_VFS_PIPE_BUF - total) {
            return false;
        }
        for (size_t i = 0; i < result.count; ++i) {
            size_t index = total + i;

            if (client.page[i] != (uint8_t)(index + (index / MICROS_VFS_PIPE_BUF) * 73)) {
                return false;
            }
        }
        total += result.count;
    }
}

static bool stream_across_spawn(void)
{
    struct micros_application_vfs_result result;
    struct micros_application_pm_result child;
    struct micros_application_pm_result reaped;
    static const char *const argv[] = {"vfsposix", "producer"};

    if (micros_application_pipe(MICROS_VFS_FD_CLOEXEC, &result) != MICROS_APPLICATION_CLIENT_OK
        || result.result != MICROS_VFS_RESULT_OK || result.descriptor != 3 || result.mode != 4) {
        return false;
    }
    uint32_t reader = result.descriptor;
    uint32_t writer = result.mode;
    struct micros_spawn_descriptor_action action = {
        .operation = MICROS_SPAWN_DESCRIPTOR_DUPLICATE, .source = (uint16_t)writer, .destination = 1,
    };

    return fd_flags_are(reader, MICROS_VFS_FD_CLOEXEC) && fd_flags_are(writer, MICROS_VFS_FD_CLOEXEC)
        && micros_application_lseek(reader, 0, MICROS_VFS_SEEK_SET, &result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_NOT_SEEKABLE
        && micros_application_spawn(&client, "/sbin/vfsposix", argv, 2, NULL, 0, &action, 1, &child)
            == MICROS_APPLICATION_CLIENT_OK && child.result == MICROS_PM_RESULT_OK
        && close_fd(writer) && read_pattern(reader) && close_fd(reader)
        && micros_application_wait(child.pid, &reaped) == MICROS_APPLICATION_CLIENT_OK
        && reaped.result == MICROS_PM_RESULT_OK && reaped.exit_kind == MICROS_PM_EXIT_NORMAL && reaped.exit_code == 0;
}

static bool broken_pipe(void)
{
    struct micros_application_vfs_result result;
    static const uint8_t byte = 'x';

    if (micros_application_pipe(0, &result) != MICROS_APPLICATION_CLIENT_OK || result.result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    uint32_t reader = result.descriptor;
    uint32_t writer = result.mode;

    return micros_application_dup2(writer, reader, 0, &result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK && result.descriptor == reader
        && micros_application_write(&client, writer, &byte, 1, &result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_BROKEN_PIPE && result.count == 0 && close_fd(reader) && close_fd(writer);
}

static bool descriptor_semantics(void)
{
    struct micros_application_vfs_result result;
    struct micros_application_vfs_result path;

    if (micros_application_stat(&client, "/etc/motd", &path) != MICROS_APPLICATION_CLIENT_OK
        || path.result != MICROS_VFS_RESULT_OK || path.count != sizeof("micros ramfs\n") - 1
        || micros_application_open(&client, "/etc/motd", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_CLOEXEC, 0, &result)
            != MICROS_APPLICATION_CLIENT_OK || result.result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    uint32_t fd = result.descriptor;

    if (micros_application_fstat(fd, &result) != MICROS_APPLICATION_CLIENT_OK || result.result != MICROS_VFS_RESULT_OK
        || result.mode != path.mode || result.count != path.count || result.position != path.position
        || micros_application_dup(fd, 7, 0, &result) != MICROS_APPLICATION_CLIENT_OK
        || result.result != MICROS_VFS_RESULT_OK || result.descriptor != 7) {
        return false;
    }
    return fd_flags_are(fd, MICROS_VFS_FD_CLOEXEC) && fd_flags_are(7, 0)
        && micros_application_fcntl(7, MICROS_VFS_FCNTL_SETFD, MICROS_VFS_FD_CLOEXEC, &result)
            == MICROS_APPLICATION_CLIENT_OK && result.result == MICROS_VFS_RESULT_OK
        && fd_flags_are(7, MICROS_VFS_FD_CLOEXEC)
        && micros_application_fcntl(7, MICROS_VFS_FCNTL_GETFL, 0, &result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK && result.descriptor == MICROS_VFS_OPEN_READ
        && micros_application_lseek(fd, -5, MICROS_VFS_SEEK_END, &result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK && result.position == path.count - 5
        && micros_application_read(&client, 7, 5, &result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK && result.count == 5 && result.position == path.count
        && micros_text_bytes_equal(client.page, (const uint8_t *)"amfs\n", 5)
        && close_fd(7) && close_fd(fd);
}

int micros_application_main(int argc, char *argv[], char *envp[])
{
    enum micros_vfs_result result;
    static const uint8_t passed[] = "MICROS_VFS_POSIX_PROBE_PASS\n";
    static const uint8_t failed[] = "MICROS_TEST_FAILURE vfs-posix-probe\n";

    (void)argv;
    (void)envp;
    if (argc == 2) {
        return write_pattern() ? 0 : 1;
    }
    if (!descriptor_semantics() || !stream_across_spawn() || !broken_pipe()) {
        (void)micros_application_write_all(&client, 2, failed, sizeof(failed) - 1, &result);
        return 1;
    }
    return micros_application_write_all(&client, 1, passed, sizeof(passed) - 1, &result) == MICROS_APPLICATION_CLIENT_OK
        && result == MICROS_VFS_RESULT_OK ? 0 : 1;
}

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

static bool mutations_flags_and_truncate(void)
{
    struct micros_application_vfs_result res;
    uint32_t fd_a;
    uint32_t fd_b;

    if (
        micros_application_mkdir(&client, "/vdir", 0755, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_open(
            &client, "/vdir/f",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE
                | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_APPEND,
            0644, &res
        ) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    fd_a = res.descriptor;

    /* O_APPEND writes always land at EOF; F_SETFL clears O_APPEND cleanly. */
    if (
        micros_application_fcntl(fd_a, MICROS_VFS_FCNTL_GETFL, 0, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || res.descriptor != (MICROS_VFS_ACCESS_READ | MICROS_VFS_ACCESS_WRITE | MICROS_VFS_OPEN_APPEND)
        || micros_application_write(&client, fd_a, (const uint8_t *)"ab", 2, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.position != 2
        || micros_application_lseek(fd_a, 0, MICROS_VFS_SEEK_SET, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.position != 0
        || micros_application_write(&client, fd_a, (const uint8_t *)"cd", 2, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.position != 4
        || micros_application_fcntl(fd_a, MICROS_VFS_FCNTL_SETFL, 0, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_lseek(fd_a, 1, MICROS_VFS_SEEK_SET, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_write(&client, fd_a, (const uint8_t *)"XY", 2, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.position != 3
    ) {
        return false;
    }

    /* ftruncate shrink + truncate sparse extend + O_TRUNC + fsync. */
    if (
        micros_application_ftruncate(fd_a, 2, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_fstat(fd_a, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.count != 2
        || micros_application_truncate(&client, "/vdir/f", 5, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_lseek(fd_a, 0, MICROS_VFS_SEEK_SET, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_read(&client, fd_a, 5, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.count != 5
        || !micros_text_bytes_equal(client.page, (const uint8_t *)"aX\0\0\0", 5)
        || micros_application_open(
            &client, "/vdir/f", MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_TRUNC, 0, &res
        ) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    fd_b = res.descriptor;
    if (
        micros_application_fstat(fd_a, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.count != 0
        || micros_application_fsync(fd_a, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_fsync(0, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_NOT_SEEKABLE
        || !close_fd(fd_b)
    ) {
        return false;
    }

    /* link (NOT_SUPPORTED on RAMFS), rename, unlink-while-open, rmdir. */
    if (
        micros_application_link(&client, "/vdir/f", "/vdir/g", &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_NOT_SUPPORTED
        || micros_application_rename(&client, "/vdir/f", "/vdir/ren", &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_stat(&client, "/vdir/f", &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_NOT_FOUND
        || micros_application_rmdir(&client, "/vdir", &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_NOT_EMPTY
        || micros_application_unlink(&client, "/vdir/ren", &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_stat(&client, "/vdir/ren", &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_NOT_FOUND
        /* Open fd_a stays usable after unlink until closed! */
        || micros_application_lseek(fd_a, 0, MICROS_VFS_SEEK_SET, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_write(&client, fd_a, (const uint8_t *)"ok", 2, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.count != 2
        || !close_fd(fd_a)
        || micros_application_rmdir(&client, "/vdir", &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    return true;
}

static bool nonblocking_pipe_and_named_fifo(void)
{
    struct micros_application_vfs_result res;
    struct micros_application_pm_result forked;
    struct micros_application_pm_result waited;
    static const uint8_t payload[] = "named-fifo-data";
    static const uint8_t one = '!';
    uint32_t rd;
    uint32_t wr;
    uint32_t fd;

    /* 1. Nonblocking anonymous pipe via fcntl(SETFL, O_NONBLOCK). */
    if (
        micros_application_pipe(0, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    rd = res.descriptor;
    wr = res.mode;
    for (size_t i = 0; i < MICROS_VFS_PIPE_BUF; ++i) {
        client.page[i] = (uint8_t)i;
    }
    if (
        micros_application_fcntl(rd, MICROS_VFS_FCNTL_SETFL, MICROS_VFS_OPEN_NONBLOCK, &res)
            != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK
        || micros_application_fcntl(wr, MICROS_VFS_FCNTL_SETFL, MICROS_VFS_OPEN_NONBLOCK, &res)
            != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK
        || micros_application_read(&client, rd, 1, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_AGAIN
        || micros_application_write(&client, wr, client.page, MICROS_VFS_PIPE_BUF, &res)
            != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_VFS_RESULT_OK
        || micros_application_write(&client, wr, &one, 1, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_AGAIN
        || !close_fd(rd) || !close_fd(wr)
    ) {
        return false;
    }

    /* 2. Named FIFO: mkfifo, stat, ENXIO on O_WRONLY|O_NONBLOCK, O_RDWR loopback. */
    if (
        micros_application_mkfifo(&client, "/vpipe", 0640, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_stat(&client, "/vpipe", &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || res.mode != (MICROS_VFS_MODE_FIFO | 0640U) || res.count != 0
        || micros_application_open(
            &client, "/vpipe", MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_NONBLOCK, 0, &res
        ) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_NO_DEVICE
        || micros_application_open(
            &client, "/vpipe", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0, &res
        ) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    fd = res.descriptor;
    if (
        micros_application_write(&client, fd, (const uint8_t *)"rw", 2, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.count != 2
        || micros_application_read(&client, fd, 2, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.count != 2
        || !micros_text_bytes_equal(client.page, (const uint8_t *)"rw", 2)
        || !close_fd(fd)
    ) {
        return false;
    }

    /* 3. Cross-process blocking FIFO open rendezvous across fork() + unlink-while-open! */
    if (micros_application_fork(&forked) != MICROS_APPLICATION_CLIENT_OK
        || forked.result != MICROS_PM_RESULT_OK) {
        return false;
    }
    if (forked.pid == 0) {
        if (
            micros_application_open(&client, "/vpipe", MICROS_VFS_OPEN_WRITE, 0, &res)
                != MICROS_APPLICATION_CLIENT_OK
            || res.result != MICROS_VFS_RESULT_OK
        ) {
            micros_application_exit(10);
        }
        wr = res.descriptor;
        if (
            micros_application_write(&client, wr, payload, sizeof(payload) - 1, &res)
                != MICROS_APPLICATION_CLIENT_OK
            || res.result != MICROS_VFS_RESULT_OK || res.count != sizeof(payload) - 1
            || !close_fd(wr)
        ) {
            micros_application_exit(11);
        }
        micros_application_exit(0);
    }

    if (
        micros_application_open(&client, "/vpipe", MICROS_VFS_OPEN_READ, 0, &res)
            != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    rd = res.descriptor;
    if (
        micros_application_unlink(&client, "/vpipe", &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK
        || micros_application_read(&client, rd, sizeof(payload) - 1, &res)
            != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.count != sizeof(payload) - 1
        || !micros_text_bytes_equal(client.page, payload, sizeof(payload) - 1)
        || micros_application_read(&client, rd, 1, &res) != MICROS_APPLICATION_CLIENT_OK
        || res.result != MICROS_VFS_RESULT_OK || res.count != 0
        || !close_fd(rd)
        || micros_application_wait(forked.pid, &waited) != MICROS_APPLICATION_CLIENT_OK
        || waited.result != MICROS_PM_RESULT_OK
        || waited.exit_kind != MICROS_PM_EXIT_NORMAL || waited.exit_code != 0
    ) {
        return false;
    }
    return true;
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
    if (!descriptor_semantics() || !stream_across_spawn() || !broken_pipe()
        || !mutations_flags_and_truncate() || !nonblocking_pipe_and_named_fifo()) {
        (void)micros_application_write_all(&client, 2, failed, sizeof(failed) - 1, &result);
        return 1;
    }
    return micros_application_write_all(&client, 1, passed, sizeof(passed) - 1, &result) == MICROS_APPLICATION_CLIENT_OK
        && result == MICROS_VFS_RESULT_OK ? 0 : 1;
}

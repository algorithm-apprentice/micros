#include "lib/application/client_internal.h"
#include "lib/runtime/raw_syscall.h"
#include "micros/application_runtime.h"
#include "micros/mfs.h"
#include "micros/ramfs.h"
#include "micros/runtime.h"
#include "micros/vm_file.h"
#include "tests/qemu/init_shell_protocol.h"
#include "user/common/text.h"

static struct micros_application_client client;
static const uint8_t first[] = "mfs descriptor ";
static const uint8_t second[] = "data\n";
static const uint8_t expected[] = "mfs descriptor data\n";
static const uint8_t second_page[] = "page two";
static const uint8_t full_page[MICROS_VM_FILE_PAGE_SIZE] = {1, 2, 3};
static const struct {
    const char *name;
    uint32_t mode;
} directory_entries[] = {
    {".", MICROS_RAMFS_MODE_DIRECTORY},
    {"..", MICROS_RAMFS_MODE_DIRECTORY},
    {"data", MICROS_RAMFS_MODE_REGULAR},
};

static bool directory_request(uint32_t type, uint32_t mode, const char *path)
{
    struct micros_ipc_message message = {.type = type};
    struct micros_application_vfs_result reply;
    micros_grant_t grant;
    size_t length;
    enum micros_application_client_error error;

    if (!application_client_string_size(path, sizeof(client.page), &length)) {
        return false;
    }
    application_client_copy(client.page, path, length);
    if (micros_runtime_grant_create(
            micros_application_vfs_endpoint, (uintptr_t)client.page,
            length, MICROS_GRANT_PERMISSION_READ, &grant
        ) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    application_client_write_u32(message.payload, MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(message.payload + 8, grant);
    application_client_write_u32(message.payload + 12, (uint32_t)length);
    application_client_write_u32(message.payload + 24, mode);
    error = application_client_vfs_call(&message, type, &reply);
    return micros_runtime_grant_revoke(grant) == MICROS_SYSCALL_ABI_OK
        && error == MICROS_APPLICATION_CLIENT_OK && reply.result == MICROS_VFS_RESULT_OK;
}

static bool write_rejects_grant_pressure(uint32_t fd)
{
    static micros_grant_t held[MICROS_GRANT_CAPACITY - 2];
    struct micros_application_vfs_result reply;
    size_t count = 0;
    bool passed = true;

    /* Leave exactly enough slots for the application and VFS grants. */
    for (; count < sizeof(held) / sizeof(held[0]); ++count) {
        if (micros_runtime_grant_create(
                micros_application_vfs_endpoint, (uintptr_t)client.page, 1,
                MICROS_GRANT_PERMISSION_READ, &held[count]
            ) != MICROS_SYSCALL_ABI_OK) {
            passed = false;
            break;
        }
    }
    if (passed) {
        passed = micros_application_write(&client, fd, first, sizeof(first) - 1, &reply)
                == MICROS_APPLICATION_CLIENT_OK && reply.result == MICROS_VFS_RESULT_NO_SPACE;
    }
    if (passed) {
        passed = micros_application_read(&client, fd, 1, &reply) == MICROS_APPLICATION_CLIENT_OK
            && reply.result == MICROS_VFS_RESULT_OK && reply.count == 0 && reply.position == 0;
    }
    if (passed) {
        /* With one more slot, MFS must release its first grant when the second fails. */
        --count;
        passed = micros_runtime_grant_revoke(held[count]) == MICROS_SYSCALL_ABI_OK
            && micros_application_write(&client, fd, first, sizeof(first) - 1, &reply)
                == MICROS_APPLICATION_CLIENT_OK && reply.result == MICROS_VFS_RESULT_NO_SPACE;
    }
    while (count != 0) {
        --count;
        if (micros_runtime_grant_revoke(held[count]) != MICROS_SYSCALL_ABI_OK) {
            passed = false;
        }
    }
    return passed;
}

static bool create_data(void)
{
    struct micros_application_vfs_result reply;
    uint32_t fd;

    if (!directory_request(MICROS_VFS_MESSAGE_MKDIR, 0755, "/persist")
        || !directory_request(MICROS_VFS_MESSAGE_CHDIR, 0, "/persist")
        || micros_application_open(
            &client, "./data",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE,
            0640, &reply
        ) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.mode != (MICROS_RAMFS_MODE_REGULAR | 0640)) {
        return false;
    }
    fd = reply.descriptor;
    return write_rejects_grant_pressure(fd)
        && micros_application_write(&client, fd, first, sizeof(first) - 1, &reply)
            == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK
        && reply.count == sizeof(first) - 1 && reply.position == sizeof(first) - 1
        && micros_application_write(&client, fd, second, sizeof(second) - 1, &reply)
            == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK
        && reply.count == sizeof(second) - 1 && reply.position == sizeof(expected) - 1
        && micros_application_close(fd, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK;
}

static bool read_data(void)
{
    struct micros_application_vfs_result reply;
    struct micros_application_vfs_result path;
    uint32_t fd;

    if (micros_application_open(&client, "/../persist//data", MICROS_VFS_OPEN_READ, 0, &reply)
            != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.mode != (MICROS_RAMFS_MODE_REGULAR | 0640)) {
        return false;
    }
    fd = reply.descriptor;
    return micros_application_stat(&client, "/persist/data", &path) == MICROS_APPLICATION_CLIENT_OK
        && path.result == MICROS_VFS_RESULT_OK && path.count == sizeof(expected) - 1
        && path.mode == (MICROS_RAMFS_MODE_REGULAR | 0640)
        && micros_application_fstat(fd, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK && reply.mode == path.mode
        && reply.count == path.count && reply.position == path.position
        && micros_application_lseek(fd, 1, MICROS_VFS_SEEK_END, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK && reply.position == path.count + 1
        && micros_application_read(&client, fd, 1, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK && reply.count == 0 && reply.position == path.count + 1
        && micros_application_lseek(fd, 0, MICROS_VFS_SEEK_SET, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK && reply.position == 0
        && micros_application_read(&client, fd, sizeof(client.page), &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK
        && reply.count == sizeof(expected) - 1 && reply.position == sizeof(expected) - 1
        && micros_text_bytes_equal(client.page, expected, sizeof(expected) - 1)
        && micros_application_read(&client, fd, 1, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK && reply.count == 0 && reply.position == sizeof(expected) - 1
        && micros_application_close(fd, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK;
}

static bool check_mapping_grant_pressure(uint32_t descriptor, enum micros_vfs_result expected_result)
{
    static micros_grant_t held[MICROS_GRANT_CAPACITY];
    size_t count = 0;
    bool passed = true;
    struct micros_application_vfs_result reply;

    for (; count < MICROS_GRANT_CAPACITY; ++count) {
        if (micros_runtime_grant_create(micros_application_vfs_endpoint, (uintptr_t)client.page,
                1, MICROS_GRANT_PERMISSION_READ, &held[count]) != MICROS_SYSCALL_ABI_OK) {
            passed = false;
            break;
        }
    }
    if (passed) {
        passed = micros_application_map_file(descriptor, 0, &reply) == MICROS_APPLICATION_CLIENT_OK
            && reply.result == expected_result;
    }
    while (count != 0) {
        if (micros_runtime_grant_revoke(held[--count]) != MICROS_SYSCALL_ABI_OK) {
            passed = false;
        }
    }
    return passed;
}

static bool mapped_page_matches(const volatile uint8_t *page, const uint8_t *data, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        if (page[i] != data[i]) {
            return false;
        }
    }
    for (size_t i = length; i < MICROS_VM_FILE_PAGE_SIZE; ++i) {
        if (page[i] != 0) {
            return false;
        }
    }
    return true;
}

static bool wait_for_mapped_child(void)
{
    const char *argv[] = {"persist", "map-child"};
    const char *envp[] = {"PATH=/bin"};
    struct micros_application_pm_result result;

    if (micros_application_spawn(&client, "/sbin/persist", argv, 2, envp, 1, NULL, 0, &result)
            != MICROS_APPLICATION_CLIENT_OK || result.result != MICROS_PM_RESULT_OK) {
        return false;
    }
    uint64_t child = result.pid;

    return micros_application_wait(child, &result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_PM_RESULT_OK && result.pid == child
        && result.exit_kind == MICROS_PM_EXIT_NORMAL && result.exit_code == 0;
}

static bool check_child_mapping(void)
{
    struct micros_application_vfs_result reply;
    uint32_t descriptor;

    if (micros_application_open(&client, "/mapped", MICROS_VFS_OPEN_READ, 0, &reply)
            != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    descriptor = reply.descriptor;
    if (micros_application_map_file(descriptor, MICROS_VM_FILE_PAGE_SIZE, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.position != MICROS_VM_FILE_ADDRESS) {
        return false;
    }
    const volatile uint8_t *page = (const volatile uint8_t *)(uintptr_t)reply.position;

    if (!mapped_page_matches(page, second_page, sizeof(second_page) - 1)
        || micros_application_close(descriptor, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    micros_init_shell_report(MICROS_INIT_SHELL_REPORT_FILE_CHILD, micros_application_pid);
    return true;
}

static bool check_file_mapping(void)
{
    struct micros_application_vfs_result reply;
    uint32_t descriptor;
    const volatile uint8_t *mapped;

    if (micros_application_open(&client, "/persist/data", MICROS_VFS_OPEN_READ, 0, &reply)
            != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    descriptor = reply.descriptor;
    if (micros_runtime_raw_syscall(MICROS_VM_FILE_REMOVE_PAGE, micros_application_vfs_endpoint, MICROS_VM_FILE_PAGE_SIZE, 0,
            0, 0, 0, MICROS_SYSCALL_ABI_VM_FILE) != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        return false;
    }
    if (micros_application_map_file(descriptor, 0, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.position != MICROS_VM_FILE_ADDRESS) {
        return false;
    }
    mapped = (const volatile uint8_t *)(uintptr_t)reply.position;
    micros_grant_t grant = MICROS_GRANT_NONE;

    if (micros_runtime_grant_create(micros_application_vfs_endpoint, (uintptr_t)mapped, 1,
            MICROS_GRANT_PERMISSION_WRITE, &grant) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    struct micros_ipc_message read = {.type = MICROS_VFS_MESSAGE_READ};
    struct micros_application_vfs_result denied;

    application_client_write_u32(read.payload, MICROS_VFS_PROTOCOL_VERSION);
    application_client_write_u32(read.payload + 8, descriptor);
    application_client_write_u32(read.payload + 12, grant);
    application_client_write_u32(read.payload + 24, 1);
    enum micros_application_client_error status = application_client_vfs_call(&read, read.type, &denied);

    if (micros_runtime_grant_revoke(grant) != MICROS_SYSCALL_ABI_OK
        || status != MICROS_APPLICATION_CLIENT_OK || denied.result != MICROS_VFS_RESULT_GRANT) {
        return false;
    }
    if (!check_mapping_grant_pressure(descriptor, MICROS_VFS_RESULT_STATE)
        || micros_application_read(&client, descriptor, 1, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.position != 1 || client.page[0] != expected[0]
        || micros_application_close(descriptor, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    if (!mapped_page_matches(mapped, expected, sizeof(expected) - 1)
        || !wait_for_mapped_child() || !mapped_page_matches(mapped, expected, sizeof(expected) - 1)) {
        return false;
    }
    if (micros_application_unmap_file(&reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
        || micros_application_unmap_file(&reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_STATE
        || micros_application_open(&client, "/persist/data", MICROS_VFS_OPEN_READ, 0, &reply)
            != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    descriptor = reply.descriptor;
    if (micros_application_map_file(descriptor, MICROS_VM_FILE_PAGE_SIZE, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_RANGE) {
        return false;
    }
    /* Leave the new mapping for PM-ordered exit cleanup. */
    return micros_application_map_file(descriptor, 0, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK
        && micros_application_close(descriptor, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK;
}

static bool check_second_page(bool write)
{
    struct micros_application_vfs_result reply;
    uint32_t descriptor;
    uint32_t flags = MICROS_VFS_OPEN_READ;

    if (write) {
        flags |= MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE;
    }
    if (micros_application_open(&client, "/mapped", flags, write ? 0600 : 0, &reply)
            != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    descriptor = reply.descriptor;
    if (write && (micros_application_write(&client, descriptor, full_page, sizeof(full_page), &reply)
            != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
        || micros_application_write(&client, descriptor, second_page, sizeof(second_page) - 1, &reply)
            != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK)) {
        return false;
    }
    if (!check_mapping_grant_pressure(descriptor, MICROS_VFS_RESULT_NO_SPACE)
        || micros_application_map_file(descriptor, MICROS_VM_FILE_PAGE_SIZE, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK) {
        return false;
    }
    const volatile uint8_t *mapped = (const volatile uint8_t *)(uintptr_t)reply.position;

    return mapped_page_matches(mapped, second_page, sizeof(second_page) - 1)
        && micros_application_unmap_file(&reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK
        && micros_application_close(descriptor, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK;
}

static bool report_file_mapping(void)
{
    static const uint8_t marker[] = "MICROS_VM_FILE_PAGE_PASS\n";
    enum micros_vfs_result result;

    return micros_application_write_all(&client, 1, marker, sizeof(marker) - 1, &result)
            == MICROS_APPLICATION_CLIENT_OK && result == MICROS_VFS_RESULT_OK;
}

static bool read_directory(void)
{
    struct micros_application_vfs_result reply;
    uint32_t fd;
    uint64_t last_position = 0;

    if (micros_application_open(&client, "/persist/", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0, &reply)
            != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.mode != (MICROS_RAMFS_MODE_DIRECTORY | 0755)) {
        return false;
    }
    fd = reply.descriptor;
    {
        struct micros_vfs_statvfs sv_path;
        struct micros_vfs_statvfs sv_fd;

        if (micros_application_statvfs(&client, "/persist/", &sv_path, &reply)
                != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_fstatvfs(&client, fd, &sv_fd, &reply)
                != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || sv_path.bsize != MICROS_MFS_BLOCK_SIZE
            || sv_path.frsize != MICROS_MFS_BLOCK_SIZE
            || sv_path.blocks == 0
            || sv_path.bfree >= sv_path.blocks
            || sv_path.files != MICROS_MFS_INODE_CAPACITY - 1U
            || sv_path.ffree >= sv_path.files
            || sv_path.fsid != MICROS_MFS_FSID
            || sv_path.namemax != MICROS_MFS_NAME_MAX
            || sv_fd.blocks != sv_path.blocks
            || sv_fd.bfree != sv_path.bfree
            || sv_fd.ffree != sv_path.ffree) {
            return false;
        }
    }
    for (size_t i = 0; i < sizeof(directory_entries) / sizeof(directory_entries[0]); ++i) {
        const char *name = directory_entries[i].name;
        size_t length;

        if (!micros_text_length(name, MICROS_VFS_NAME_MAX, &length)
            || micros_application_getdents(&client, fd, MICROS_VFS_DIRECTORY_RECORD_SIZE, &reply)
                != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK || reply.count != MICROS_VFS_DIRECTORY_RECORD_SIZE
            || reply.position <= last_position
            || application_client_read_u32(client.page) != MICROS_VFS_DIRECTORY_RECORD_SIZE
            || application_client_read_u32(client.page + 4) != directory_entries[i].mode
            || application_client_read_u32(client.page + 8) != length
            || !micros_text_bytes_equal(client.page + 16, (const uint8_t *)name, length)) {
            return false;
        }
        last_position = reply.position;
    }
    if (micros_application_getdents(&client, fd, MICROS_VFS_DIRECTORY_RECORD_SIZE, &reply)
            != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.count != 0) {
        return false;
    }
    last_position = reply.position;
    return micros_application_getdents(&client, fd, MICROS_VFS_DIRECTORY_RECORD_SIZE, &reply)
            == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK && reply.count == 0 && reply.position == last_position
        && micros_application_close(fd, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK;
}

static bool populate_listing(void)
{
    struct micros_application_vfs_result reply;

    if (!directory_request(MICROS_VFS_MESSAGE_MKDIR, 0755, "/listing")
        || !directory_request(MICROS_VFS_MESSAGE_CHDIR, 0, "/listing")) {
        return false;
    }
    /* Create in reverse order and cross the previous 64-name ls limit. */
    for (unsigned i = 65; i != 0; --i) {
        char name[] = {'.', '/', 'n', (char)('0' + (i - 1) / 10), (char)('0' + (i - 1) % 10), 0};

        if (micros_application_open(&client, name,
                MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE,
                0600, &reply) != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_close(reply.descriptor, &reply) != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK) {
            return false;
        }
    }
    return true;
}

static bool check_mfs_mutations_and_fifo(bool write)
{
    struct micros_application_vfs_result reply;
    uint32_t fd;

    if (write) {
        if (
            micros_application_mkdir(&client, "/mfsops", 0755, &reply) != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_open(
                &client, "/mfsops/orig",
                MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE
                    | MICROS_VFS_OPEN_CREATE | MICROS_VFS_OPEN_EXCLUSIVE,
                0644, &reply
            ) != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
        ) {
            return false;
        }
        fd = reply.descriptor;
        if (
            micros_application_write(&client, fd, (const uint8_t *)"hello-mfs", 9, &reply)
                != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK || reply.count != 9
            || micros_application_ftruncate(fd, 5, &reply) != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_fsync(fd, &reply) != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_close(fd, &reply) != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_link(&client, "/mfsops/orig", "/mfsops/hard", &reply)
                != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_unlink(&client, "/mfsops/orig", &reply)
                != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_rename(&client, "/mfsops/hard", "/mfsops/final", &reply)
                != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_mkfifo(&client, "/mfsops/p0", 0640, &reply)
                != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_symlink(&client, "final", "/mfsops/slink", &reply)
                != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
        ) {
            return false;
        }
        /* Durable MFS MAP_SHARED + close(fd) + writeback + fsync across cold reboot! */
        {
            struct micros_application_vm_result vm_res = {0};
            uint32_t mfd;
            uint32_t pin;
            uint64_t ino;
            volatile uint8_t *mp;

            if (
                micros_application_open(
                    &client, "/mfsops/mmap",
                    MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE
                        | MICROS_VFS_OPEN_EXCLUSIVE,
                    0644, &reply
                ) != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
            ) {
                return false;
            }
            mfd = reply.descriptor;
            if (
                micros_application_ftruncate(mfd, 12, &reply) != MICROS_APPLICATION_CLIENT_OK
                || reply.result != MICROS_VFS_RESULT_OK
                || micros_application_map_auth_pin(
                    mfd, MICROS_VFS_MAP_IO_AUTH_SHARED | MICROS_VFS_MAP_IO_AUTH_WRITE, &reply
                ) != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
            ) {
                return false;
            }
            pin = reply.descriptor;
            ino = reply.position;
            if (
                micros_application_mmap_backing(
                    0, 4096, MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
                    MICROS_VM_MAP_SHARED, ino, 0, &vm_res
                ) != MICROS_APPLICATION_CLIENT_OK || vm_res.result != MICROS_VM_USER_RESULT_OK
                || micros_application_close(mfd, &reply) != MICROS_APPLICATION_CLIENT_OK
                || reply.result != MICROS_VFS_RESULT_OK
            ) {
                return false;
            }
            mp = (volatile uint8_t *)(uintptr_t)vm_res.address;
            static const uint8_t msg[] = "MAP_SHARED!\n";
            for (size_t i = 0; i < 12; ++i) {
                mp[i] = msg[i];
            }
            if (
                micros_application_map_pwrite(
                    &client, pin, MICROS_VFS_MAP_IO_CLAMP_EOF | MICROS_VFS_MAP_IO_FSYNC,
                    0, (const uint8_t *)(uintptr_t)vm_res.address, 4096, &reply
                ) != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
                || reply.count != 12
                || micros_application_munmap(vm_res.address, 4096, &vm_res) != MICROS_APPLICATION_CLIENT_OK
                || vm_res.result != MICROS_VM_USER_RESULT_OK
                || micros_application_map_unpin(pin, &reply) != MICROS_APPLICATION_CLIENT_OK
                || reply.result != MICROS_VFS_RESULT_OK
            ) {
                return false;
            }
        }
        /* Persist dirfd utimensat + linkat(0 vs AT_SYMLINK_FOLLOW) across cold reboot! */
        {
            uint32_t d_fd;
            struct micros_vfs_utimens ut = {
                .atime_ns = UINT64_C(1700000101000000123),
                .mtime_ns = UINT64_C(1700000102000000456),
                .flags = MICROS_VFS_UTIME_ATIME_SET | MICROS_VFS_UTIME_MTIME_SET,
            };
            struct micros_vfs_stat_info si = {0};

            if (
                micros_application_open(
                    &client, "/mfsops", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0, &reply
                ) != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
            ) {
                return false;
            }
            d_fd = reply.descriptor;
            if (
                micros_application_utimensat(&client, true, d_fd, "final", false, &ut, &reply)
                    != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
                || micros_application_linkat(
                    &client, true, d_fd, "slink", true, d_fd, "hlink_sym", true, &reply
                ) != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
                || micros_application_linkat(
                    &client, true, d_fd, "slink", true, d_fd, "hlink_tgt", false, &reply
                ) != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
                || micros_application_statat_info(&client, true, d_fd, "final", false, &si, &reply)
                    != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
                || si.atime_ns != UINT64_C(1700000101000000123)
                || si.mtime_ns != UINT64_C(1700000102000000456)
                || si.ctime_ns == 0
                || si.nlink != 2U
                || micros_application_close(d_fd, &reply) != MICROS_APPLICATION_CLIENT_OK
                || reply.result != MICROS_VFS_RESULT_OK
            ) {
                return false;
            }
        }
        return true;
    }

    /* Verify persisted dirfd timestamps, linkat(0 vs AT_SYMLINK_FOLLOW), and fchdir across reboot! */
    {
        uint32_t root_fd;
        uint32_t d_fd;
        struct micros_vfs_stat_info si_final = {0};
        struct micros_vfs_stat_info si_htgt = {0};
        struct micros_vfs_stat_info si_hsym = {0};

        if (
            micros_application_open(
                &client, "/", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0, &reply
            ) != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
        ) {
            return false;
        }
        root_fd = reply.descriptor;
        if (
            micros_application_openat(
                &client, true, root_fd, "mfsops",
                MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0, &reply
            ) != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
        ) {
            return false;
        }
        d_fd = reply.descriptor;
        if (
            micros_application_fchdir(d_fd, &reply) != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_statat_info(&client, false, 0, "final", false, &si_final, &reply)
                != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
            || si_final.atime_ns != UINT64_C(1700000101000000123)
            || si_final.mtime_ns != UINT64_C(1700000102000000456)
            || si_final.ctime_ns == 0
            || si_final.nlink != 2U
            || micros_application_statat_info(&client, true, d_fd, "hlink_tgt", true, &si_htgt, &reply)
                != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
            || si_htgt.ino != si_final.ino || si_htgt.nlink != 2U
            || micros_application_statat_info(&client, true, d_fd, "hlink_sym", true, &si_hsym, &reply)
                != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
            || (si_hsym.mode & MICROS_RAMFS_MODE_TYPE_MASK) != MICROS_VFS_MODE_SYMLINK
            || si_hsym.nlink != 2U
            || micros_application_unlinkat(&client, true, d_fd, "hlink_sym", false, &reply)
                != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_unlinkat(&client, true, d_fd, "hlink_tgt", false, &reply)
                != MICROS_APPLICATION_CLIENT_OK || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_fchdir(root_fd, &reply) != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_close(d_fd, &reply) != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
            || micros_application_close(root_fd, &reply) != MICROS_APPLICATION_CLIENT_OK
            || reply.result != MICROS_VFS_RESULT_OK
        ) {
            return false;
        }
    }

    /* Verify persisted mutations, FIFO, and symlink across reboot, then clean up! */
    if (
        micros_application_stat(&client, "/mfsops/final", &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.count != 5
        || micros_application_lstat(&client, "/mfsops/slink", &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
        || reply.mode != (MICROS_VFS_MODE_SYMLINK | 0777U) || reply.count != 5
        || micros_application_readlink(&client, "/mfsops/slink", 16, &reply)
            != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.count != 5
        || !micros_text_bytes_equal(client.page, (const uint8_t *)"final", 5)
        || micros_application_open(
            &client, "/mfsops/slink", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_NOFOLLOW, 0, &reply
        ) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_LOOP
        || micros_application_stat(&client, "/mfsops/slink", &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.count != 5
        || micros_application_open(&client, "/mfsops/slink", MICROS_VFS_OPEN_READ, 0, &reply)
            != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    fd = reply.descriptor;
    if (
        micros_application_read(&client, fd, 5, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.count != 5
        || !micros_text_bytes_equal(client.page, (const uint8_t *)"hello", 5)
        || micros_application_close(fd, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
        || micros_application_stat(&client, "/mfsops/p0", &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
        || reply.mode != (MICROS_VFS_MODE_FIFO | 0640U) || reply.count != 0
        || micros_application_open(
            &client, "/mfsops/p0", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0, &reply
        ) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    fd = reply.descriptor;
    if (
        micros_application_write(&client, fd, (const uint8_t *)"ok", 2, &reply)
            != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.count != 2
        || micros_application_read(&client, fd, 2, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.count != 2
        || !micros_text_bytes_equal(client.page, (const uint8_t *)"ok", 2)
        || micros_application_close(fd, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
        || micros_application_open(&client, "/mfsops/mmap", MICROS_VFS_OPEN_READ, 0, &reply)
            != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    fd = reply.descriptor;
    if (
        micros_application_read(&client, fd, 16, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.count != 12
        || !micros_text_bytes_equal(client.page, (const uint8_t *)"MAP_SHARED!\n", 12)
        || micros_application_close(fd, &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
        || micros_application_unlink(&client, "/mfsops/mmap", &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
        || micros_application_rmdir(&client, "/mfsops", &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_NOT_EMPTY
        || micros_application_unlink(&client, "/mfsops/slink", &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
        || micros_application_unlink(&client, "/mfsops/p0", &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
        || micros_application_unlink(&client, "/mfsops/final", &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
        || micros_application_rmdir(&client, "/mfsops", &reply) != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    return true;
}

int micros_application_main(int argc, char *argv[], char *envp[])
{
    static const uint8_t written[] = "MICROS_MFS_ROOT_DATA_WRITTEN\n";
    static const uint8_t found[] = "MICROS_MFS_ROOT_DATA_PERSISTED\n";
    enum micros_vfs_result result;
    bool write;

    (void)envp;
    if (argc != 2) {
        return 1;
    }
    if (micros_text_equal(argv[1], "map-child")) {
        return check_child_mapping() ? 0 : 1;
    }
    write = micros_text_equal(argv[1], "write");
    if ((!write && !micros_text_equal(argv[1], "verify")) || (write && !create_data())
        || !read_data() || !read_directory() || !check_second_page(write) || !check_file_mapping()
        || !report_file_mapping()
        || !check_mfs_mutations_and_fifo(write)
        || (write && !populate_listing())) {
        return 1;
    }
    return micros_application_write_all(
        &client, 1, write ? written : found,
        write ? sizeof(written) - 1 : sizeof(found) - 1, &result
    ) == MICROS_APPLICATION_CLIENT_OK && result == MICROS_VFS_RESULT_OK ? 0 : 1;
}

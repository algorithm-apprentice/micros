#include "lib/application/client_internal.h"
#include "micros/application_runtime.h"
#include "micros/ramfs.h"
#include "micros/runtime.h"
#include "user/common/text.h"

static struct micros_application_client client;
static const uint8_t first[] = "mfs descriptor ";
static const uint8_t second[] = "data\n";
static const uint8_t expected[] = "mfs descriptor data\n";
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
    micros_grant_t held[MICROS_GRANT_CAPACITY - 2];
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
    uint32_t fd;

    if (micros_application_open(&client, "/../persist//data", MICROS_VFS_OPEN_READ, 0, &reply)
            != MICROS_APPLICATION_CLIENT_OK
        || reply.result != MICROS_VFS_RESULT_OK || reply.mode != (MICROS_RAMFS_MODE_REGULAR | 0640)) {
        return false;
    }
    fd = reply.descriptor;
    return micros_application_read(&client, fd, sizeof(client.page), &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK
        && reply.count == sizeof(expected) - 1 && reply.position == sizeof(expected) - 1
        && micros_text_bytes_equal(client.page, expected, sizeof(expected) - 1)
        && micros_application_read(&client, fd, 1, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK && reply.count == 0 && reply.position == sizeof(expected) - 1
        && micros_application_close(fd, &reply) == MICROS_APPLICATION_CLIENT_OK
        && reply.result == MICROS_VFS_RESULT_OK;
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
    write = micros_text_equal(argv[1], "write");
    if ((!write && !micros_text_equal(argv[1], "verify")) || (write && !create_data())
        || !read_data() || !read_directory() || (write && !populate_listing())) {
        return 1;
    }
    return micros_application_write_all(
        &client, 1, write ? written : found,
        write ? sizeof(written) - 1 : sizeof(found) - 1, &result
    ) == MICROS_APPLICATION_CLIENT_OK && result == MICROS_VFS_RESULT_OK ? 0 : 1;
}

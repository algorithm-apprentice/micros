#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/vm_dynamic.h"
#include "user/common/text.h"

static struct micros_application_client client;
static uint8_t keep_buf[512];

static bool close_fd(uint32_t descriptor)
{
    struct micros_application_vfs_result result;

    return micros_application_close(descriptor, &result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK;
}

static bool write_all(uint32_t fd, const uint8_t *bytes, size_t count)
{
    enum micros_vfs_result result;

    return micros_application_write_all(&client, fd, bytes, count, &result)
            == MICROS_APPLICATION_CLIENT_OK
        && result == MICROS_VFS_RESULT_OK;
}

static bool fd_flags_are(uint32_t fd, uint32_t flags)
{
    struct micros_application_vfs_result result;

    return micros_application_fcntl(fd, MICROS_VFS_FCNTL_GETFD, 0, &result)
            == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK
        && result.descriptor == flags;
}

static bool str_equals(const char *left, const char *right)
{
    size_t i = 0;

    if (left == NULL || right == NULL) {
        return false;
    }
    while (left[i] != '\0' && right[i] != '\0') {
        if (left[i] != right[i]) {
            return false;
        }
        ++i;
    }
    return left[i] == right[i];
}

static bool bytes_contain(
    const uint8_t *haystack,
    size_t haystack_len,
    const uint8_t *needle,
    size_t needle_len
)
{
    if (needle_len == 0 || needle_len > haystack_len) {
        return false;
    }
    for (size_t i = 0; i + needle_len <= haystack_len; ++i) {
        if (micros_text_bytes_equal(&haystack[i], needle, needle_len)) {
            return true;
        }
    }
    return false;
}

static bool parse_u64(const char *text, uint64_t *out)
{
    uint64_t value = 0;
    size_t i = 0;

    if (text == NULL || text[0] == '\0') {
        return false;
    }
    while (text[i] != '\0') {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        value = value * 10 + (uint64_t)(text[i] - '0');
        ++i;
    }
    *out = value;
    return true;
}

static int run_stage1(void)
{
    struct micros_application_vfs_result vfs_result;
    struct micros_application_vm_result vm_result;
    struct micros_application_pm_result pm_result;
    uint8_t pid_bytes[32];
    size_t pid_len = 0;
    volatile uint8_t *dyn;
    static const char *const bad_argv[] = {"missing"};
    static const char *const stage2_env[] = {"EXEC_ENV=transactional"};
    const char *stage2_argv[3];

    /* 1. Mark fd 3 FD_CLOEXEC and seek fd 5 (/etc/motd) to -5 from EOF. */
    if (
        micros_application_fcntl(3, MICROS_VFS_FCNTL_SETFD, MICROS_VFS_FD_CLOEXEC, &vfs_result)
            != MICROS_APPLICATION_CLIENT_OK
        || vfs_result.result != MICROS_VFS_RESULT_OK
        || !fd_flags_are(3, MICROS_VFS_FD_CLOEXEC)
        || !fd_flags_are(4, 0)
        || micros_application_lseek(5, -5, MICROS_VFS_SEEK_END, &vfs_result)
            != MICROS_APPLICATION_CLIENT_OK
        || vfs_result.result != MICROS_VFS_RESULT_OK
    ) {
        return 11;
    }

    /* 2. Allocate dynamic VM memory: 1 mapped RW page + 1 hidden PROT_NONE page + dynamic L0 table. */
    if (
        micros_application_mmap(
            0, 3 * MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS,
            &vm_result
        ) != MICROS_APPLICATION_CLIENT_OK
        || vm_result.result != MICROS_VM_USER_RESULT_OK
    ) {
        return 12;
    }
    dyn = (volatile uint8_t *)(uintptr_t)vm_result.address;
    dyn[0] = UINT8_C(0x5a);
    dyn[2 * MICROS_VM_DYNAMIC_PAGE_SIZE] = UINT8_C(0xa5);
    if (
        micros_application_mprotect(
            vm_result.address + 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_NONE,
            &vm_result
        ) != MICROS_APPLICATION_CLIENT_OK
        || vm_result.result != MICROS_VM_USER_RESULT_OK
    ) {
        return 13;
    }

    /* 3. Failed exec must roll back cleanly without mutating address space or closing FD_CLOEXEC! */
    if (
        micros_application_exec(
            &client, "/bin/nonexistent", bad_argv, 1, NULL, 0, &pm_result
        ) != MICROS_APPLICATION_CLIENT_OK
        || pm_result.result != MICROS_PM_RESULT_NOT_FOUND
        || dyn[0] != UINT8_C(0x5a)
        || !fd_flags_are(3, MICROS_VFS_FD_CLOEXEC)
    ) {
        return 14;
    }

    /* 4. Write PRE-EXEC marker to FD_CLOEXEC pipe fd 3 (proving fd 3 survived failed exec). */
    if (!write_all(3, (const uint8_t *)"PRE-EXEC", 8)) {
        return 15;
    }

    /* 5. Transactional exec into stage2 with our PID as argv[2] and custom environment. */
    if (!micros_text_append_u64(pid_bytes, sizeof(pid_bytes) - 1, &pid_len, micros_application_pid)) {
        return 16;
    }
    pid_bytes[pid_len] = '\0';
    stage2_argv[0] = "exectest";
    stage2_argv[1] = "stage2";
    stage2_argv[2] = (const char *)pid_bytes;
    (void)micros_application_exec(
        &client, "/sbin/exectest", stage2_argv, 3, stage2_env, 1, &pm_result
    );
    return 17; /* Must never return on successful exec. */
}

static int run_stage2(int argc, char *argv[], char *envp[])
{
    struct micros_application_vfs_result vfs_result;
    struct micros_application_vm_result vm_result;
    struct micros_application_pm_result pm_result;
    uint64_t expected_pid = 0;
    volatile uint8_t *dyn;
    static const char *const ps_argv[] = {"ps"};
    static const char *const ps_env[] = {"PATH=/bin"};

    /* 1. Verify same PID, exact argv/envp. */
    if (
        argc != 3
        || !parse_u64(argv[2], &expected_pid)
        || expected_pid != micros_application_pid
        || envp == NULL
        || !str_equals(envp[0], "EXEC_ENV=transactional")
        || envp[1] != NULL
    ) {
        return 21;
    }

    /* 2. Verify FD_CLOEXEC fd 3 is closed, non-CLOEXEC fd 4 is open, seeked fd 5 reads "amfs\n". */
    if (
        micros_application_fcntl(3, MICROS_VFS_FCNTL_GETFD, 0, &vfs_result)
            != MICROS_APPLICATION_CLIENT_OK
        || vfs_result.result != MICROS_VFS_RESULT_DESCRIPTOR
        || !fd_flags_are(4, 0)
        || micros_application_read(&client, 5, 5, &vfs_result) != MICROS_APPLICATION_CLIENT_OK
        || vfs_result.result != MICROS_VFS_RESULT_OK
        || vfs_result.count != 5
        || !micros_text_bytes_equal(client.page, (const uint8_t *)"amfs\n", 5)
        || !close_fd(5)
    ) {
        return 22;
    }

    /* 3. Verify fresh dynamic mmap works post-exec (and leave it mapped across chained exec!). */
    if (
        micros_application_mmap(
            0, MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS,
            &vm_result
        ) != MICROS_APPLICATION_CLIENT_OK
        || vm_result.result != MICROS_VM_USER_RESULT_OK
    ) {
        return 23;
    }
    dyn = (volatile uint8_t *)(uintptr_t)vm_result.address;
    dyn[0] = UINT8_C(0x3c);
    if (dyn[0] != UINT8_C(0x3c)) {
        return 24;
    }

    /* 4. Write stage2 confirmation to pipe fd 4, redirect stdout to fd 4, and chain exec /bin/ps! */
    if (
        !write_all(4, (const uint8_t *)"STAGE2-OK\n", 10)
        || micros_application_dup2(4, 1, 0, &vfs_result) != MICROS_APPLICATION_CLIENT_OK
        || vfs_result.result != MICROS_VFS_RESULT_OK
        || !close_fd(4)
    ) {
        return 25;
    }
    (void)micros_application_exec(&client, "/bin/ps", ps_argv, 1, ps_env, 1, &pm_result);
    return 26;
}

static bool run_parent(void)
{
    struct micros_application_vfs_result vfs_result;
    struct micros_application_pm_result child;
    struct micros_application_pm_result reaped;
    struct micros_spawn_descriptor_action actions[3];
    static const char *const stage1_argv[] = {"exectest", "stage1"};
    uint32_t cloexec_r;
    uint32_t cloexec_w;
    uint32_t keep_r;
    uint32_t keep_w;
    uint32_t motd_fd;
    uint8_t cloexec_buf[32];
    size_t cloexec_len = 0;
    size_t keep_len = 0;
    uint8_t expected_ps[64];
    size_t expected_ps_len = 0;

    if (
        micros_application_pipe(MICROS_VFS_FD_CLOEXEC, &vfs_result) != MICROS_APPLICATION_CLIENT_OK
        || vfs_result.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    cloexec_r = vfs_result.descriptor;
    cloexec_w = vfs_result.mode;

    if (
        micros_application_pipe(0, &vfs_result) != MICROS_APPLICATION_CLIENT_OK
        || vfs_result.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    keep_r = vfs_result.descriptor;
    keep_w = vfs_result.mode;

    if (
        micros_application_open(&client, "/etc/motd", MICROS_VFS_OPEN_READ, 0, &vfs_result)
            != MICROS_APPLICATION_CLIENT_OK
        || vfs_result.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    motd_fd = vfs_result.descriptor;

    actions[0] = (struct micros_spawn_descriptor_action){
        .operation = MICROS_SPAWN_DESCRIPTOR_DUPLICATE,
        .source = (uint16_t)cloexec_w,
        .destination = 3,
    };
    actions[1] = (struct micros_spawn_descriptor_action){
        .operation = MICROS_SPAWN_DESCRIPTOR_DUPLICATE,
        .source = (uint16_t)keep_w,
        .destination = 4,
    };
    actions[2] = (struct micros_spawn_descriptor_action){
        .operation = MICROS_SPAWN_DESCRIPTOR_DUPLICATE,
        .source = (uint16_t)motd_fd,
        .destination = 5,
    };
    if (
        micros_application_spawn(
            &client, "/sbin/exectest", stage1_argv, 2, NULL, 0, actions, 3, &child
        ) != MICROS_APPLICATION_CLIENT_OK
        || child.result != MICROS_PM_RESULT_OK
        || !close_fd(cloexec_w)
        || !close_fd(keep_w)
        || !close_fd(motd_fd)
    ) {
        return false;
    }

    /* Block reading cloexec_r until stage1 writes PRE-EXEC and exec closes fd 3 -> EOF! */
    for (;;) {
        if (
            micros_application_read(&client, cloexec_r, sizeof(cloexec_buf) - cloexec_len, &vfs_result)
                != MICROS_APPLICATION_CLIENT_OK
            || vfs_result.result != MICROS_VFS_RESULT_OK
        ) {
            return false;
        }
        if (vfs_result.count == 0) {
            break;
        }
        for (size_t i = 0; i < vfs_result.count; ++i) {
            cloexec_buf[cloexec_len++] = client.page[i];
        }
        if (cloexec_len == sizeof(cloexec_buf)) {
            return false;
        }
    }
    if (
        !close_fd(cloexec_r)
        || cloexec_len != 8
        || !micros_text_bytes_equal(cloexec_buf, (const uint8_t *)"PRE-EXEC", 8)
    ) {
        return false;
    }

    /* Read keep_r until stage2 + chained /bin/ps complete and close stdout -> EOF! */
    for (;;) {
        if (
            micros_application_read(&client, keep_r, sizeof(keep_buf) - keep_len, &vfs_result)
                != MICROS_APPLICATION_CLIENT_OK
            || vfs_result.result != MICROS_VFS_RESULT_OK
        ) {
            return false;
        }
        if (vfs_result.count == 0) {
            break;
        }
        for (size_t i = 0; i < vfs_result.count; ++i) {
            keep_buf[keep_len++] = client.page[i];
        }
        if (keep_len == sizeof(keep_buf)) {
            return false;
        }
    }
    if (!close_fd(keep_r)) {
        return false;
    }

    /* Wait for child (which exec'd twice with the same PID) and verify clean exit! */
    if (
        micros_application_wait(child.pid, &reaped) != MICROS_APPLICATION_CLIENT_OK
        || reaped.result != MICROS_PM_RESULT_OK
        || reaped.pid != child.pid
        || reaped.exit_kind != MICROS_PM_EXIT_NORMAL
        || reaped.exit_code != 0
    ) {
        return false;
    }

    /* Build exact expected ps line "<child.pid> <parent_pid> RUN ps\n". */
    if (
        !micros_text_append_u64(expected_ps, sizeof(expected_ps), &expected_ps_len, child.pid)
        || !micros_text_append_string(expected_ps, sizeof(expected_ps), &expected_ps_len, " ")
        || !micros_text_append_u64(expected_ps, sizeof(expected_ps), &expected_ps_len, micros_application_pid)
        || !micros_text_append_string(expected_ps, sizeof(expected_ps), &expected_ps_len, " RUN ps\n")
    ) {
        return false;
    }
    return keep_len >= 10
        && micros_text_bytes_equal(keep_buf, (const uint8_t *)"STAGE2-OK\n", 10)
        && bytes_contain(keep_buf, keep_len, expected_ps, expected_ps_len);
}

int micros_application_main(int argc, char *argv[], char *envp[])
{
    static const uint8_t passed[] = "MICROS_EXEC_PROBE_PASS\n";
    static const uint8_t failed[] = "MICROS_TEST_FAILURE exec-probe\n";

    if (argc == 2 && str_equals(argv[1], "stage1")) {
        return run_stage1();
    }
    if (argc == 3 && str_equals(argv[1], "stage2")) {
        return run_stage2(argc, argv, envp);
    }
    if (argc == 1 && run_parent()) {
        return write_all(1, passed, sizeof(passed) - 1) ? 0 : 1;
    }
    (void)write_all(1, failed, sizeof(failed) - 1);
    return 1;
}

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/vm_dynamic.h"
#include "user/common/text.h"

static struct micros_application_client client;
static volatile uint32_t static_data_marker = UINT32_C(0x11112222);

static bool write_str(uint32_t fd, const char *text)
{
    enum micros_vfs_result result;
    size_t len = 0;

    while (text[len] != '\0') {
        ++len;
    }
    return micros_application_write_all(&client, fd, (const uint8_t *)text, len, &result)
            == MICROS_APPLICATION_CLIENT_OK
        && result == MICROS_VFS_RESULT_OK;
}

static bool close_fd(uint32_t fd)
{
    struct micros_application_vfs_result result;

    return micros_application_close(fd, &result) == MICROS_APPLICATION_CLIENT_OK
        && result.result == MICROS_VFS_RESULT_OK;
}

static bool bytes_equal(const uint8_t *a, const char *b, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (a[i] != (uint8_t)b[i]) {
            return false;
        }
    }
    return true;
}

static void copy_tag(volatile uint8_t *dst, const char *src, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        dst[i] = (uint8_t)src[i];
    }
}

static bool tag_equals(const volatile uint8_t *src, const char *expected, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (src[i] != (uint8_t)expected[i]) {
            return false;
        }
    }
    return true;
}

static bool read_exact(uint32_t fd, uint8_t *out, size_t len)
{
    size_t got = 0;

    while (got < len) {
        struct micros_application_vfs_result res;
        if (
            micros_application_read(&client, fd, len - got, &res)
                != MICROS_APPLICATION_CLIENT_OK
            || res.result != MICROS_VFS_RESULT_OK
            || res.count == 0
            || res.count > len - got
        ) {
            return false;
        }
        for (size_t i = 0; i < (size_t)res.count; ++i) {
            out[got + i] = client.page[i];
        }
        got += (size_t)res.count;
    }
    return true;
}

static bool read_eof(uint32_t fd)
{
    struct micros_application_vfs_result res;

    return micros_application_read(&client, fd, 1, &res) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_VFS_RESULT_OK
        && res.count == 0;
}

static bool scenario_cow_and_shared_offset(uint64_t *dyn_base_out)
{
    struct micros_application_vm_result vm_res;
    struct micros_application_vfs_result vfs_res;
    struct micros_application_pm_result pm_res;
    uint64_t base;
    volatile uint8_t *p0;
    volatile uint8_t *p1;
    volatile uint8_t *p2;
    volatile uint8_t *p3;
    volatile uint32_t stack_marker = UINT32_C(0x33334444);
    uint64_t parent_pid = micros_application_pid;
    uint32_t motd_fd;
    uint32_t pipe_r;
    uint32_t pipe_w;
    uint8_t buf[16];

    /* 1. Map 4 dynamic pages RW (unpopulated -> demand-zero):
     *    p0: RW populated ("PARENT-P0")
     *    p1: populated then PROT_READ ("SHARED-RO")
     *    p2: untouched demand-zero
     *    p3: populated ("HIDDEN-V0") then PROT_NONE (VM_HIDDEN) */
    if (
        micros_application_mmap(
            0, 4 * MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm_res
        ) != MICROS_APPLICATION_CLIENT_OK
        || vm_res.result != MICROS_VM_USER_RESULT_OK
    ) {
        return false;
    }
    base = vm_res.address;
    p0 = (volatile uint8_t *)(uintptr_t)(base + 0 * MICROS_VM_DYNAMIC_PAGE_SIZE);
    p1 = (volatile uint8_t *)(uintptr_t)(base + 1 * MICROS_VM_DYNAMIC_PAGE_SIZE);
    p2 = (volatile uint8_t *)(uintptr_t)(base + 2 * MICROS_VM_DYNAMIC_PAGE_SIZE);
    p3 = (volatile uint8_t *)(uintptr_t)(base + 3 * MICROS_VM_DYNAMIC_PAGE_SIZE);

    copy_tag(p0, "PARENT-P0", 9);
    copy_tag(p1, "SHARED-RO", 9);
    copy_tag(p3, "HIDDEN-V0", 9);

    if (
        micros_application_mprotect(
            base + 1 * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ, &vm_res
        ) != MICROS_APPLICATION_CLIENT_OK
        || vm_res.result != MICROS_VM_USER_RESULT_OK
        || micros_application_mprotect(
            base + 3 * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_NONE, &vm_res
        ) != MICROS_APPLICATION_CLIENT_OK
        || vm_res.result != MICROS_VM_USER_RESULT_OK
    ) {
        return false;
    }

    /* 2. Open /etc/motd ("micros ramfs\n") and read 3 bytes ("mic") -> shared offset = 3. */
    if (
        micros_application_open(
            &client, "/etc/motd", MICROS_VFS_OPEN_READ, 0, &vfs_res
        ) != MICROS_APPLICATION_CLIENT_OK
        || vfs_res.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    motd_fd = vfs_res.descriptor;
    if (!read_exact(motd_fd, buf, 3) || !bytes_equal(buf, "mic", 3)) {
        return false;
    }

    /* 3. Create pipe for child -> parent confirmation. */
    if (
        micros_application_pipe(0, &vfs_res) != MICROS_APPLICATION_CLIENT_OK
        || vfs_res.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    pipe_r = vfs_res.descriptor;
    pipe_w = vfs_res.mode;

    /* 4. Fork! */
    if (
        micros_application_fork(&pm_res) != MICROS_APPLICATION_CLIENT_OK
        || pm_res.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm_res.pid == 0) {
        /* Child (PID 4) */
        if (micros_application_pid == parent_pid || micros_application_pid == 0) {
            micros_application_exit(10);
        }
        static_data_marker = UINT32_C(0xaaaaaaaa);
        stack_marker = UINT32_C(0xbbbbbbbb);
        if (!tag_equals(p0, "PARENT-P0", 9) || !tag_equals(p1, "SHARED-RO", 9)) {
            micros_application_exit(11);
        }
        /* Store to COW p0 triggers hardware store page fault + kernel COW split! */
        copy_tag(p0, "CHILD-P0!", 9);
        if (!tag_equals(p0, "CHILD-P0!", 9)) {
            micros_application_exit(12);
        }
        /* Demand-zero p2 must read zero and accept child write. */
        if (p2[0] != 0 || p2[7] != 0) {
            micros_application_exit(13);
        }
        copy_tag(p2, "CHILD-DZ2", 9);
        /* Un-hide COW p3 -> read intact bytes -> store triggers COW split! */
        if (
            micros_application_mprotect(
                base + 3 * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE,
                MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE, &vm_res
            ) != MICROS_APPLICATION_CLIENT_OK
            || vm_res.result != MICROS_VM_USER_RESULT_OK
            || !tag_equals(p3, "HIDDEN-V0", 9)
        ) {
            micros_application_exit(14);
        }
        copy_tag(p3, "CHILD-HD3", 9);
        if (!tag_equals(p3, "CHILD-HD3", 9)) {
            micros_application_exit(15);
        }
        /* Shared open-file offset on /etc/motd: read "ros " -> advances offset to 7! */
        if (!read_exact(motd_fd, buf, 4) || !bytes_equal(buf, "ros ", 4)) {
            micros_application_exit(16);
        }
        if (!close_fd(pipe_r) || !write_str(pipe_w, "C1") || !close_fd(pipe_w) || !close_fd(motd_fd)) {
            micros_application_exit(17);
        }
        micros_application_exit(41);
    }

    /* Parent (PID 3) */
    uint64_t child_pid = pm_res.pid;
    if (
        micros_application_pid != parent_pid
        || !close_fd(pipe_w)
        || !read_exact(pipe_r, buf, 2)
        || !bytes_equal(buf, "C1", 2)
        || !read_eof(pipe_r)
        || !close_fd(pipe_r)
        || micros_application_wait(child_pid, &pm_res) != MICROS_APPLICATION_CLIENT_OK
        || pm_res.result != MICROS_PM_RESULT_OK
        || pm_res.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm_res.exit_code != 41
    ) {
        return false;
    }
    /* Verify static .data & stack isolation. */
    if (static_data_marker != UINT32_C(0x11112222) || stack_marker != UINT32_C(0x33334444)) {
        return false;
    }
    /* Verify p0 still has parent data, then store promotes sole owner VM_SHARED(1) -> VM_WIRED! */
    if (!tag_equals(p0, "PARENT-P0", 9)) {
        return false;
    }
    copy_tag(p0, "PARENT-UP", 9);
    if (!tag_equals(p0, "PARENT-UP", 9)) {
        return false;
    }
    /* Verify p1 intact and p2 still untouched demand-zero! */
    if (!tag_equals(p1, "SHARED-RO", 9) || p2[0] != 0 || p2[7] != 0) {
        return false;
    }
    copy_tag(p2, "PARENT-DZ", 9);
    /* Verify hidden COW p3 un-hides intact and promotes in place on store! */
    if (
        micros_application_mprotect(
            base + 3 * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE, &vm_res
        ) != MICROS_APPLICATION_CLIENT_OK
        || vm_res.result != MICROS_VM_USER_RESULT_OK
        || !tag_equals(p3, "HIDDEN-V0", 9)
    ) {
        return false;
    }
    copy_tag(p3, "PARENT-HD", 9);
    if (!tag_equals(p3, "PARENT-HD", 9)) {
        return false;
    }
    /* Verify child advanced shared /etc/motd seek offset to 7 -> remainder is "ramfs\n"! */
    if (!read_exact(motd_fd, buf, 6) || !bytes_equal(buf, "ramfs\n", 6) || !close_fd(motd_fd)) {
        return false;
    }
    *dyn_base_out = base;
    return write_str(1, "MICROS_FORK_COW_PASS\n");
}

static bool scenario_fork_exec_pipeline(void)
{
    struct micros_application_vfs_result vfs_res;
    struct micros_application_pm_result pm_res;
    uint32_t out_r;
    uint32_t out_w;
    uint32_t clo_r;
    uint32_t clo_w;
    uint8_t buf[32];

    if (
        micros_application_pipe(0, &vfs_res) != MICROS_APPLICATION_CLIENT_OK
        || vfs_res.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    out_r = vfs_res.descriptor;
    out_w = vfs_res.mode;

    if (
        micros_application_pipe(MICROS_VFS_FD_CLOEXEC, &vfs_res) != MICROS_APPLICATION_CLIENT_OK
        || vfs_res.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    clo_r = vfs_res.descriptor;
    clo_w = vfs_res.mode;

    if (
        micros_application_fork(&pm_res) != MICROS_APPLICATION_CLIENT_OK
        || pm_res.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm_res.pid == 0) {
        /* Child (PID 5): verify FD_CLOEXEC survived fork, dup2 stdout, exec /bin/echo! */
        static const char *const argv[] = {"echo", "fork-exec-ok"};
        static const char *const envp[] = {"PATH=/bin"};

        if (
            micros_application_fcntl(clo_w, MICROS_VFS_FCNTL_GETFD, 0, &vfs_res)
                != MICROS_APPLICATION_CLIENT_OK
            || vfs_res.result != MICROS_VFS_RESULT_OK
            || vfs_res.descriptor != MICROS_VFS_FD_CLOEXEC
            || !close_fd(out_r)
            || !close_fd(clo_r)
            || micros_application_dup2(out_w, 1, 0, &vfs_res) != MICROS_APPLICATION_CLIENT_OK
            || vfs_res.result != MICROS_VFS_RESULT_OK
            || !close_fd(out_w)
        ) {
            micros_application_exit(20);
        }
        (void)micros_application_exec(&client, "/bin/echo", argv, 2, envp, 1, &pm_res);
        micros_application_exit(21);
    }

    uint64_t child_pid = pm_res.pid;
    if (
        !close_fd(out_w)
        || !close_fd(clo_w)
        || !read_eof(clo_r)
        || !close_fd(clo_r)
        || !read_exact(out_r, buf, 13)
        || !bytes_equal(buf, "fork-exec-ok\n", 13)
        || !read_eof(out_r)
        || !close_fd(out_r)
        || micros_application_wait(child_pid, &pm_res) != MICROS_APPLICATION_CLIENT_OK
        || pm_res.result != MICROS_PM_RESULT_OK
        || pm_res.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm_res.exit_code != 0
    ) {
        return false;
    }
    return write_str(1, "MICROS_FORK_EXEC_PIPE_PASS\n");
}

static bool scenario_nested_fork_cow(uint64_t base)
{
    struct micros_application_pm_result pm_res;
    volatile uint8_t *p0 = (volatile uint8_t *)(uintptr_t)base;

    if (
        micros_application_fork(&pm_res) != MICROS_APPLICATION_CLIENT_OK
        || pm_res.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm_res.pid == 0) {
        /* Middle child (PID 6) forks grandchild (PID 7) -> VM_SHARED(3)! */
        if (!tag_equals(p0, "PARENT-UP", 9)) {
            micros_application_exit(30);
        }
        if (
            micros_application_fork(&pm_res) != MICROS_APPLICATION_CLIENT_OK
            || pm_res.result != MICROS_PM_RESULT_OK
        ) {
            micros_application_exit(31);
        }
        if (pm_res.pid == 0) {
            /* Grandchild (PID 7) splits VM_SHARED(3) -> VM_SHARED(2). */
            if (!tag_equals(p0, "PARENT-UP", 9)) {
                micros_application_exit(32);
            }
            copy_tag(p0, "GRAND-P0!", 9);
            if (!tag_equals(p0, "GRAND-P0!", 9)) {
                micros_application_exit(33);
            }
            micros_application_exit(77);
        }
        uint64_t grand_pid = pm_res.pid;
        if (
            micros_application_wait(grand_pid, &pm_res) != MICROS_APPLICATION_CLIENT_OK
            || pm_res.result != MICROS_PM_RESULT_OK
            || pm_res.exit_kind != MICROS_PM_EXIT_NORMAL
            || pm_res.exit_code != 77
            || !tag_equals(p0, "PARENT-UP", 9)
        ) {
            micros_application_exit(34);
        }
        /* Middle child splits VM_SHARED(2) -> VM_SHARED(1). */
        copy_tag(p0, "MIDDLE-P0", 9);
        if (!tag_equals(p0, "MIDDLE-P0", 9)) {
            micros_application_exit(35);
        }
        micros_application_exit(66);
    }

    uint64_t mid_pid = pm_res.pid;
    if (
        micros_application_wait(mid_pid, &pm_res) != MICROS_APPLICATION_CLIENT_OK
        || pm_res.result != MICROS_PM_RESULT_OK
        || pm_res.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm_res.exit_code != 66
        || !tag_equals(p0, "PARENT-UP", 9)
    ) {
        return false;
    }
    return write_str(1, "MICROS_FORK_NESTED_PASS\n");
}

static bool scenario_cow_ro_fault_isolation(uint64_t base)
{
    struct micros_application_pm_result pm_res;
    struct micros_application_vm_result vm_res;
    volatile uint8_t *p1 = (volatile uint8_t *)(uintptr_t)(base + MICROS_VM_DYNAMIC_PAGE_SIZE);

    if (
        micros_application_fork(&pm_res) != MICROS_APPLICATION_CLIENT_OK
        || pm_res.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm_res.pid == 0) {
        /* Child (PID 8): illegal write to PROT_READ COW page must fault-kill child! */
        p1[0] = (uint8_t)'X';
        micros_application_exit(99);
    }

    uint64_t child_pid = pm_res.pid;
    if (
        micros_application_wait(child_pid, &pm_res) != MICROS_APPLICATION_CLIENT_OK
        || pm_res.result != MICROS_PM_RESULT_OK
        || pm_res.exit_kind != MICROS_PM_EXIT_FAULT
        || !tag_equals(p1, "SHARED-RO", 9)
        || micros_application_munmap(base, 4 * MICROS_VM_DYNAMIC_PAGE_SIZE, &vm_res)
            != MICROS_APPLICATION_CLIENT_OK
        || vm_res.result != MICROS_VM_USER_RESULT_OK
    ) {
        return false;
    }
    return write_str(1, "MICROS_FORK_FAULT_PASS\n");
}

int micros_application_main(int argc, char *argv[], char *envp[])
{
    uint64_t dyn_base = 0;

    (void)argc;
    (void)argv;
    (void)envp;
    if (
        !scenario_cow_and_shared_offset(&dyn_base)
        || !scenario_fork_exec_pipeline()
        || !scenario_nested_fork_cow(dyn_base)
        || !scenario_cow_ro_fault_isolation(dyn_base)
    ) {
        (void)write_str(2, "MICROS_FORK_PROBE_FAIL\n");
        return 1;
    }
    return 0;
}

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/ramfs.h"
#include "micros/signal.h"

static struct micros_application_client client;

static bool write_line(const char *text)
{
    size_t len = 0;
    enum micros_vfs_result ignored;

    while (text[len] != '\0') {
        ++len;
    }
    return micros_application_write_all(&client, 1, (const uint8_t *)text, len, &ignored)
        == MICROS_APPLICATION_CLIENT_OK
        && ignored == MICROS_VFS_RESULT_OK;
}

static bool str_eq(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static bool check_uid_gid_groups(void)
{
    struct micros_application_cred_result cred;
    struct micros_application_groups_result grps;
    struct micros_application_pm_result pm;
    static const uint32_t init_groups[2] = {3000, 4000};
    uint64_t child_pid;

    /* 1. Initial credentials are root (0:0, 0 supplementary groups). */
    if (
        micros_application_getcred(&cred) != MICROS_APPLICATION_CLIENT_OK
        || cred.result != MICROS_PM_RESULT_OK
        || cred.ruid != 0 || cred.euid != 0 || cred.suid != 0
        || cred.rgid != 0 || cred.egid != 0 || cred.sgid != 0
        || cred.ngroups != 0
        || micros_application_setgroups(2, init_groups, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_getgroups(&grps) != MICROS_APPLICATION_CLIENT_OK
        || grps.result != MICROS_PM_RESULT_OK
        || grps.ngroups != 2 || grps.groups[0] != 3000 || grps.groups[1] != 4000
    ) {
        return false;
    }

    /* 2. Temporary drop with seteuid(1000) blocks setgroups, then saved UID 0 reclaims root. */
    if (
        micros_application_seteuid(1000, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_getcred(&cred) != MICROS_APPLICATION_CLIENT_OK
        || cred.result != MICROS_PM_RESULT_OK
        || cred.ruid != 0 || cred.euid != 1000 || cred.suid != 0
        || micros_application_setgroups(0, NULL, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_ACCESS
        || micros_application_seteuid(0, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_getcred(&cred) != MICROS_APPLICATION_CLIENT_OK
        || cred.euid != 0
    ) {
        return false;
    }

    /* 3. Fork child inherits supplementary groups, permanently drops to 1000:2000,
     * and verifies privilege escalation attempts fail with ACCESS. */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        if (
            micros_application_getgroups(&grps) != MICROS_APPLICATION_CLIENT_OK
            || grps.result != MICROS_PM_RESULT_OK
            || grps.ngroups != 2 || grps.groups[0] != 3000 || grps.groups[1] != 4000
            || micros_application_setgid(2000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_setuid(1000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_getcred(&cred) != MICROS_APPLICATION_CLIENT_OK
            || cred.result != MICROS_PM_RESULT_OK
            || cred.ruid != 1000 || cred.euid != 1000 || cred.suid != 1000
            || cred.rgid != 2000 || cred.egid != 2000 || cred.sgid != 2000
            || micros_application_setuid(0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_ACCESS
            || micros_application_seteuid(0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_ACCESS
            || micros_application_setgid(0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_ACCESS
            || micros_application_setgroups(0, NULL, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_ACCESS
        ) {
            micros_application_exit(11);
        }
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    if (
        micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }
    return write_line("MICROS_CRED_UID_GID_PASS\n");
}

static bool check_umask_chmod_chown_access(void)
{
    struct micros_application_vfs_result vr;
    struct micros_application_pm_result pm;
    uint32_t fd;
    uint64_t child_pid;

    /* 1. Umask 0077 masks 0666 -> 0600; restore 0022. */
    if (
        micros_application_umask(0077, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || vr.mode != MICROS_VFS_DEFAULT_UMASK
        || micros_application_open(
            &client, "/cmask",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
            0666, &vr
        ) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_close(vr.descriptor, &vr) != MICROS_APPLICATION_CLIENT_OK
        || micros_application_stat(&client, "/cmask", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || vr.mode != (MICROS_RAMFS_MODE_REGULAR | 0600U)
        || vr.uid != 0 || vr.gid != 0
        || micros_application_umask(0022, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || vr.mode != 0077
    ) {
        return false;
    }

    /* 2. Prepare /csecret (0700), /csecret/pub (0644), /csticky (01777), /csgid (02775 :3000),
     * and /cfile (04755 -> chown(1000,2000) clears ISUID -> fchmod 0640). */
    if (
        micros_application_mkdir(&client, "/csecret", 0700, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_open(
            &client, "/csecret/pub",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
            0644, &vr
        ) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_close(vr.descriptor, &vr) != MICROS_APPLICATION_CLIENT_OK
        || micros_application_mkdir(&client, "/csticky", 0777, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_chmod(&client, "/csticky", 01777, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_mkdir(&client, "/csgid", 0777, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_chown(&client, "/csgid", MICROS_CRED_NO_CHANGE, 3000, &vr)
            != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_chmod(&client, "/csgid", 02775, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_open(
            &client, "/cfile",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
            0644, &vr
        ) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    fd = vr.descriptor;
    if (
        micros_application_fchmod(fd, 04755, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_fchown(fd, 1000, 2000, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_fstat(fd, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || vr.mode != (MICROS_RAMFS_MODE_REGULAR | 0755U)
        || vr.uid != 1000 || vr.gid != 2000
        || micros_application_fchmod(fd, 0640, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_close(fd, &vr) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return false;
    }

    /* 3. Fork child C2: real vs effective access(), then drop to 1000:1000 (supp group 3000)
     * and verify traversal denial, owner chgrp to supp group, SGID dir inheritance, sticky create. */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        if (
            micros_application_setreuid(1000, MICROS_CRED_NO_CHANGE, &pm)
                != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_access(&client, "/csecret/pub", MICROS_VFS_R_OK, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_ACCESS
            || micros_application_access(
                &client, "/csecret/pub", MICROS_VFS_R_OK | MICROS_VFS_ACCESS_EACCESS, &vr
            ) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || micros_application_access(
                &client, "/csecret/pub", MICROS_VFS_X_OK | MICROS_VFS_ACCESS_EACCESS, &vr
            ) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_ACCESS
            || micros_application_setgid(1000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_setuid(1000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_stat(&client, "/csecret/missing", &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_ACCESS
            || micros_application_chdir(&client, "/csecret", &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_ACCESS
            || micros_application_chown(&client, "/cfile", 1001, MICROS_CRED_NO_CHANGE, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_ACCESS
            || micros_application_chown(&client, "/cfile", MICROS_CRED_NO_CHANGE, 5000, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_ACCESS
            || micros_application_chown(&client, "/cfile", MICROS_CRED_NO_CHANGE, 3000, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || micros_application_open(
                &client, "/csgid/item",
                MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
                0666, &vr
            ) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || micros_application_close(vr.descriptor, &vr) != MICROS_APPLICATION_CLIENT_OK
            || micros_application_stat(&client, "/csgid/item", &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || vr.uid != 1000 || vr.gid != 3000
            || vr.mode != (MICROS_RAMFS_MODE_REGULAR | 0644U)
            || micros_application_mkdir(&client, "/csgid/sub", 0775, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || micros_application_stat(&client, "/csgid/sub", &vr) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || vr.uid != 1000 || vr.gid != 3000
            || vr.mode != (MICROS_RAMFS_MODE_DIRECTORY | 02755U)
            || micros_application_open(
                &client, "/csticky/mine",
                MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
                0644, &vr
            ) != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || micros_application_close(vr.descriptor, &vr) != MICROS_APPLICATION_CLIENT_OK
        ) {
            micros_application_exit(21);
        }
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    if (
        micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
    ) {
        return false;
    }

    /* 4. Fork child C3 as 1001:2000 (supp group 3000): read via supp group succeeds,
     * write/truncate/chmod/sticky-unlink all fail with ACCESS! */
    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        if (
            micros_application_setgid(2000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_setuid(1001, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_open(&client, "/cfile", MICROS_VFS_OPEN_READ, 0, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || micros_application_close(vr.descriptor, &vr) != MICROS_APPLICATION_CLIENT_OK
            || micros_application_open(&client, "/cfile", MICROS_VFS_OPEN_WRITE, 0, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_ACCESS
            || micros_application_truncate(&client, "/cfile", 0, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_ACCESS
            || micros_application_chmod(&client, "/cfile", 0666, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_ACCESS
            || micros_application_unlink(&client, "/csticky/mine", &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_ACCESS
        ) {
            micros_application_exit(31);
        }
        micros_application_exit(0);
    }
    child_pid = pm.pid;
    if (
        micros_application_wait(child_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
        /* 5. Non-root O_SEARCH/O_EXEC (0111 vs 0666) and utimensat EPERM vs ATIME_NOW|MTIME_NOW */
        || micros_application_chmod(&client, "/csecret/pub", 0111, &vr)
            != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_chmod(&client, "/csecret", 0111, &vr)
            != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_chmod(&client, "/cfile", 0666, &vr)
            != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_seteuid(1001, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    {
        uint32_t xdir_fd = UINT32_MAX;
        uint32_t xfile_fd = UINT32_MAX;
        struct micros_vfs_utimens ut_exp = {
            .atime_ns = 1000, .mtime_ns = 2000,
            .flags = MICROS_VFS_UTIME_ATIME_SET | MICROS_VFS_UTIME_MTIME_SET,
        };
        struct micros_vfs_utimens ut_now = {
            .flags = MICROS_VFS_UTIME_ATIME_NOW | MICROS_VFS_UTIME_MTIME_NOW,
        };
        bool ok = false;

        if (
            micros_application_open(
                &client, "/csecret", MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY, 0, &vr
            ) == MICROS_APPLICATION_CLIENT_OK
            && vr.result == MICROS_VFS_RESULT_ACCESS
            && micros_application_open(
                &client, "/csecret", MICROS_VFS_OPEN_EXEC | MICROS_VFS_OPEN_DIRECTORY, 0, &vr
            ) == MICROS_APPLICATION_CLIENT_OK
            && vr.result == MICROS_VFS_RESULT_OK
        ) {
            xdir_fd = vr.descriptor;
            if (
                micros_application_fcntl(xdir_fd, MICROS_VFS_FCNTL_GETFL, 0, &vr)
                    == MICROS_APPLICATION_CLIENT_OK
                && vr.result == MICROS_VFS_RESULT_OK
                && vr.descriptor == MICROS_VFS_OPEN_EXEC
                && micros_application_getdents(
                    &client, xdir_fd, MICROS_VFS_DIRECTORY_RECORD_SIZE, &vr
                ) == MICROS_APPLICATION_CLIENT_OK
                && vr.result == MICROS_VFS_RESULT_ACCESS
                && micros_application_openat(
                    &client, true, xdir_fd, "pub", MICROS_VFS_OPEN_EXEC, 0, &vr
                ) == MICROS_APPLICATION_CLIENT_OK
                && vr.result == MICROS_VFS_RESULT_OK
            ) {
                xfile_fd = vr.descriptor;
                ok = micros_application_read(&client, xfile_fd, 4, &vr)
                        == MICROS_APPLICATION_CLIENT_OK
                    && vr.result == MICROS_VFS_RESULT_ACCESS
                    && micros_application_open(&client, "/cfile", MICROS_VFS_OPEN_EXEC, 0, &vr)
                        == MICROS_APPLICATION_CLIENT_OK
                    && vr.result == MICROS_VFS_RESULT_ACCESS
                    && micros_application_utimensat(&client, false, 0, "/cfile", false, &ut_exp, &vr)
                        == MICROS_APPLICATION_CLIENT_OK
                    && vr.result == MICROS_VFS_RESULT_PERM
                    && micros_application_utimensat(&client, false, 0, "/cfile", false, &ut_now, &vr)
                        == MICROS_APPLICATION_CLIENT_OK
                    && vr.result == MICROS_VFS_RESULT_OK;
            }
        }
        if (xfile_fd != UINT32_MAX) {
            (void)micros_application_close(xfile_fd, &vr);
        }
        if (xdir_fd != UINT32_MAX) {
            (void)micros_application_close(xdir_fd, &vr);
        }
        if (
            micros_application_seteuid(0, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || !ok
        ) {
            return false;
        }
    }
    if (
        /* Clean up all temporary RAMFS files/dirs as root. */
        micros_application_unlink(&client, "/csticky/mine", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_rmdir(&client, "/csticky", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_rmdir(&client, "/csgid/sub", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_unlink(&client, "/csgid/item", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_rmdir(&client, "/csgid", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_unlink(&client, "/csecret/pub", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_rmdir(&client, "/csecret", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_unlink(&client, "/cfile", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_unlink(&client, "/cmask", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    return write_line("MICROS_CRED_FS_PERMS_PASS\n");
}

static bool check_setuid_exec_and_kill_auth(void)
{
    struct micros_application_vfs_result vr;
    struct micros_application_pm_result pm;
    uint32_t sync_r;
    uint32_t sync_w;
    uint32_t hold_r;
    uint32_t hold_w;
    uint64_t suid_pid;
    uint64_t victim_pid;
    uint64_t attacker_pid;

    /* 1. Real set-UID / set-GID exec: mark /sbin/credtest 06755 (0:777), create /crootonly (0600),
     * fork unprivileged child (1000:2000) -> exec("/sbin/credtest", "suid_check") elevates! */
    if (
        micros_application_open(
            &client, "/crootonly",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE,
            0600, &vr
        ) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_close(vr.descriptor, &vr) != MICROS_APPLICATION_CLIENT_OK
        || micros_application_chown(&client, "/sbin/credtest", 0, 777, &vr)
            != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_chmod(&client, "/sbin/credtest", 06755, &vr)
            != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        static const char *const argv[] = {"credtest", "suid_check"};
        static const char *const envp[] = {"PATH=/bin:/sbin"};

        if (
            micros_application_setgid(2000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_setuid(1000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            /* Verify unprivileged child cannot open /crootonly BEFORE setuid exec! */
            || micros_application_open(&client, "/crootonly", MICROS_VFS_OPEN_READ, 0, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_ACCESS
        ) {
            micros_application_exit(41);
        }
        (void)micros_application_exec(&client, "/sbin/credtest", argv, 2, envp, 1, &pm);
        micros_application_exit(42);
    }
    suid_pid = pm.pid;
    if (
        micros_application_wait(suid_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
        /* Restore /sbin/credtest back to 0:0 0555 and remove /crootonly. */
        || micros_application_chown(&client, "/sbin/credtest", 0, 0, &vr)
            != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_chmod(&client, "/sbin/credtest", 0555, &vr)
            != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || micros_application_unlink(&client, "/crootonly", &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }

    /* 2. Cross-process kill authorization: uid=1000 cannot kill uid=2000 (different session),
     * root parent CAN kill uid=2000! */
    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    sync_r = vr.descriptor;
    sync_w = vr.mode;
    if (
        micros_application_pipe(0, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
    ) {
        return false;
    }
    hold_r = vr.descriptor;
    hold_w = vr.mode;

    if (
        micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)micros_application_close(sync_r, &vr);
        (void)micros_application_close(hold_w, &vr);
        if (
            micros_application_setsid(&pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_setgid(2000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_setuid(2000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_write(&client, sync_w, (const uint8_t *)"V", 1, &vr)
                != MICROS_APPLICATION_CLIENT_OK
        ) {
            micros_application_exit(51);
        }
        (void)micros_application_read(&client, hold_r, 1, &vr);
        micros_application_exit(52);
    }
    victim_pid = pm.pid;
    (void)micros_application_close(sync_w, &vr);
    (void)micros_application_close(hold_r, &vr);
    if (
        micros_application_read(&client, sync_r, 1, &vr) != MICROS_APPLICATION_CLIENT_OK
        || vr.result != MICROS_VFS_RESULT_OK
        || client.page[0] != 'V'
        || micros_application_close(sync_r, &vr) != MICROS_APPLICATION_CLIENT_OK
        || micros_application_fork(&pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    if (pm.pid == 0) {
        (void)micros_application_close(hold_w, &vr);
        if (
            micros_application_setgid(1000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_setuid(1000, &pm) != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_OK
            || micros_application_kill(victim_pid, MICROS_SIGTERM, &pm)
                != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_ACCESS
            || micros_application_kill_group(victim_pid, MICROS_SIGTERM, &pm)
                != MICROS_APPLICATION_CLIENT_OK
            || pm.result != MICROS_PM_RESULT_ACCESS
        ) {
            micros_application_exit(61);
        }
        micros_application_exit(0);
    }
    attacker_pid = pm.pid;
    if (
        micros_application_wait(attacker_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_NORMAL
        || pm.exit_code != 0
        || micros_application_kill(victim_pid, MICROS_SIGKILL, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || micros_application_wait(victim_pid, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
        || pm.exit_kind != MICROS_PM_EXIT_SIGNALED
        || pm.exit_code != MICROS_SIGKILL
        || micros_application_close(hold_w, &vr) != MICROS_APPLICATION_CLIENT_OK
        || micros_application_setgroups(0, NULL, &pm) != MICROS_APPLICATION_CLIENT_OK
        || pm.result != MICROS_PM_RESULT_OK
    ) {
        return false;
    }
    return write_line("MICROS_CRED_SUID_EXEC_KILL_PASS\n");
}

int micros_application_main(int argc, char *argv[], char *envp[])
{
    (void)envp;
    if (argc == 2 && str_eq(argv[1], "suid_check")) {
        struct micros_application_cred_result cred;
        struct micros_application_vfs_result vr;

        if (
            micros_application_getcred(&cred) != MICROS_APPLICATION_CLIENT_OK
            || cred.result != MICROS_PM_RESULT_OK
            || cred.ruid != 1000 || cred.euid != 0 || cred.suid != 0
            || cred.rgid != 2000 || cred.egid != 777 || cred.sgid != 777
            || micros_application_open(&client, "/crootonly", MICROS_VFS_OPEN_READ, 0, &vr)
                != MICROS_APPLICATION_CLIENT_OK
            || vr.result != MICROS_VFS_RESULT_OK
            || micros_application_close(vr.descriptor, &vr) != MICROS_APPLICATION_CLIENT_OK
        ) {
            return 71;
        }
        return 0;
    }
    if (
        !check_uid_gid_groups()
        || !check_umask_chmod_chown_access()
        || !check_setuid_exec_and_kill_auth()
    ) {
        (void)write_line("MICROS_CRED_PROBE_FAIL\n");
        return 1;
    }
    return 0;
}

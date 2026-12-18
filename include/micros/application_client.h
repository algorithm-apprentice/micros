#ifndef MICROS_APPLICATION_CLIENT_H
#define MICROS_APPLICATION_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/blk_crypt.h"
#include "micros/container.h"
#include "micros/pm.h"
#include "micros/signal.h"
#include "micros/spawn.h"
#include "micros/vfs.h"
#include "micros/vm_dynamic.h"

enum micros_application_client_error {
    MICROS_APPLICATION_CLIENT_OK = 0,
    MICROS_APPLICATION_CLIENT_ERROR_ARGUMENT,
    MICROS_APPLICATION_CLIENT_ERROR_RUNTIME,
    MICROS_APPLICATION_CLIENT_ERROR_PROTOCOL,
    MICROS_APPLICATION_CLIENT_ERROR_INVARIANT,
};

struct micros_application_client {
    _Alignas(4096) uint8_t page[4096];
};

struct micros_application_pm_result {
    enum micros_pm_result result;
    enum micros_pm_exit_kind exit_kind;
    int32_t exit_code;
    uint64_t pid;
};

typedef void (*micros_signal_handler_t)(
    uint32_t signo,
    struct micros_signal_frame *frame
);

struct micros_application_sigaction_result {
    enum micros_pm_result result;
    uint32_t flags;
    uint32_t disposition;
    uint32_t reserved;
    uint64_t handler_pc;
    uint64_t restorer_pc;
    uint64_t mask;
};

struct micros_application_sigprocmask_result {
    enum micros_pm_result result;
    uint32_t reserved;
    uint64_t old_mask;
    uint64_t pending_mask;
};

struct micros_application_sigwait_result {
    enum micros_pm_result result;
    uint32_t signo;
    int32_t si_code;
    uint32_t si_pid;
    uint32_t si_uid;
    uint32_t reserved;
    uint64_t si_value;
};

struct micros_application_process_snapshot {
    uint32_t record_count;
    uint32_t reserved;
    struct micros_pm_process_snapshot_record
        records[MICROS_PM_PROCESS_RECORD_CAPACITY];
};

struct micros_application_system_process_snapshot {
    uint32_t record_count;
    uint32_t reserved;
    struct micros_pm_system_snapshot_record
        records[MICROS_PM_PROCESS_RECORD_CAPACITY];
};

struct micros_application_vfs_result {
    enum micros_vfs_result result;
    /* PIPE returns read/write descriptors here and in mode. FCNTL returns its value here. */
    uint32_t descriptor;
    uint32_t mode;
    /* STAT/FSTAT return size here and object identity in position, plus uid/gid below. */
    uint64_t count;
    uint64_t position;
    uint32_t uid;
    uint32_t gid;
};

struct micros_application_cred_result {
    enum micros_pm_result result;
    uint32_t ngroups;
    uint32_t ruid;
    uint32_t euid;
    uint32_t suid;
    uint32_t rgid;
    uint32_t egid;
    uint32_t sgid;
};

struct micros_application_groups_result {
    enum micros_pm_result result;
    uint32_t ngroups;
    uint32_t groups[MICROS_CRED_GROUPS_MAX];
};

struct micros_application_time_result {
    enum micros_pm_result result;
    uint32_t value_u32;
    uint64_t sec;
    uint64_t nsec;
};

struct micros_application_vm_result {
    enum micros_vm_user_result result;
    uint64_t address;
};

enum micros_application_client_error micros_application_spawn(
    struct micros_application_client *client,
    const char *path,
    const char *const arguments[],
    size_t argument_count,
    const char *const environment[],
    size_t environment_count,
    const struct micros_spawn_descriptor_action *descriptor_actions,
    size_t descriptor_action_count,
    struct micros_application_pm_result *result
);

/* Only returns on failure; on success the caller image is replaced without replying. */
enum micros_application_client_error micros_application_exec(
    struct micros_application_client *client,
    const char *path,
    const char *const arguments[],
    size_t argument_count,
    const char *const environment[],
    size_t environment_count,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_fexec(
    struct micros_application_client *client,
    uint32_t descriptor,
    const char *const arguments[],
    size_t argument_count,
    const char *const environment[],
    size_t environment_count,
    struct micros_application_pm_result *result
);

/* Returns child_pid in parent and pid == 0 (with updated micros_application_pid) in child. */
enum micros_application_client_error micros_application_fork(
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_wait(
    uint64_t pid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_process_list(
    struct micros_application_client *client,
    struct micros_application_process_snapshot *snapshot,
    enum micros_pm_result *result
);

enum micros_application_client_error micros_application_system_process_list(
    struct micros_application_client *client,
    struct micros_application_system_process_snapshot *snapshot,
    enum micros_pm_result *result
);

enum micros_application_client_error micros_application_getppid(
    struct micros_application_client *client,
    uint64_t *ppid,
    enum micros_pm_result *result
);

enum micros_application_client_error micros_application_openat(
    struct micros_application_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t flags,
    uint32_t mode,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_open(
    struct micros_application_client *client,
    const char *path,
    uint32_t flags,
    uint32_t mode,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_close(
    uint32_t descriptor,
    struct micros_application_vfs_result *result
);

/* Flags for PIPE, DUP and DUP2 use MICROS_VFS_FD_CLOEXEC / MICROS_VFS_FD_CLOFORK. */
enum micros_application_client_error micros_application_pipe_flags(
    uint32_t fd_flags, uint32_t open_flags, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_pipe(
    uint32_t flags, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_dup(
    uint32_t descriptor, uint32_t minimum, uint32_t flags, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_dup2(
    uint32_t descriptor, uint32_t target, uint32_t flags, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_dup3(
    uint32_t descriptor, uint32_t target, uint32_t flags, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_fcntl(
    uint32_t descriptor, enum micros_vfs_fcntl_command command, uint32_t argument,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_flock(
    uint32_t descriptor, enum micros_vfs_flock_command command,
    enum micros_vfs_lock_type lock_type, enum micros_vfs_seek_whence whence,
    int64_t start, int64_t length, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_poll(
    uint32_t want_in, uint32_t want_out, uint32_t check_valid, uint32_t flags,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_socket_call(
    struct micros_application_client *client,
    uint32_t descriptor_or_domain,
    enum micros_vfs_socket_command command,
    uint32_t argument,
    uint32_t grant_permission,
    size_t grant_length,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_lseek(
    uint32_t descriptor, int64_t offset, enum micros_vfs_seek_whence whence,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_fstat(
    uint32_t descriptor, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_fstat_info(
    struct micros_application_client *client, uint32_t descriptor,
    struct micros_vfs_stat_info *info_out, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_stat(
    struct micros_application_client *client, const char *path, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_lstat(
    struct micros_application_client *client, const char *path, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_statat_info(
    struct micros_application_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, bool nofollow, struct micros_vfs_stat_info *info_out,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_mkdirat(
    struct micros_application_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, uint32_t mode, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_mkdir(
    struct micros_application_client *client, const char *path, uint32_t mode,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_chdir(
    struct micros_application_client *client, const char *path,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_chroot(
    struct micros_application_client *client, const char *path,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_mount(
    struct micros_application_client *client,
    const char *source,
    const char *target,
    const char *fstype,
    uint32_t flags,
    const char *options,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_umount(
    struct micros_application_client *client,
    const char *target,
    uint32_t flags,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_swapon(
    struct micros_application_client *client,
    const char *path,
    uint32_t swapflags,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_swapoff(
    struct micros_application_client *client,
    const char *path,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_blkctl(
    struct micros_application_client *client,
    struct micros_blkctl_wire *wire,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_fchdir(
    uint32_t descriptor, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_mkfifoat(
    struct micros_application_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, uint32_t mode, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_mkfifo(
    struct micros_application_client *client, const char *path, uint32_t mode,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_unlinkat(
    struct micros_application_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, bool remove_dir, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_unlink(
    struct micros_application_client *client, const char *path,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_rmdir(
    struct micros_application_client *client, const char *path,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_renameat(
    struct micros_application_client *client,
    bool has_old_dirfd, uint32_t old_dirfd, const char *old_path,
    bool has_new_dirfd, uint32_t new_dirfd, const char *new_path,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_rename(
    struct micros_application_client *client, const char *old_path, const char *new_path,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_linkat(
    struct micros_application_client *client,
    bool has_old_dirfd, uint32_t old_dirfd, const char *old_path,
    bool has_new_dirfd, uint32_t new_dirfd, const char *new_path,
    bool nofollow, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_link(
    struct micros_application_client *client, const char *old_path, const char *new_path,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_symlinkat(
    struct micros_application_client *client, const char *target,
    bool has_dirfd, uint32_t dirfd, const char *link_path,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_symlink(
    struct micros_application_client *client, const char *target, const char *link_path,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_readlinkat(
    struct micros_application_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, size_t count, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_readlink(
    struct micros_application_client *client, const char *path, size_t count,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_truncate(
    struct micros_application_client *client, const char *path, int64_t length,
    struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_ftruncate(
    uint32_t descriptor, int64_t length, struct micros_application_vfs_result *result
);
enum micros_application_client_error micros_application_fsync(
    uint32_t descriptor, struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_read(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t count,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_read_before(
    struct micros_application_client *client, uint32_t descriptor, size_t count, uint64_t deadline,
    uint8_t interbyte_deciseconds,
    struct micros_application_vfs_result *result
);

/* Data commands transfer bytes at client->page; scalar commands pass an argument. */
enum micros_application_client_error micros_application_tty_ioctl(
    struct micros_application_client *client, uint32_t descriptor, uint32_t command,
    uint64_t argument, size_t count, uint32_t permission,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_write(
    struct micros_application_client *client,
    uint32_t descriptor,
    const uint8_t *bytes,
    size_t count,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_write_all(
    struct micros_application_client *client,
    uint32_t descriptor,
    const uint8_t *bytes,
    size_t count,
    enum micros_vfs_result *result
);

enum micros_application_client_error micros_application_getdents(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t count,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_getdents_posix(
    struct micros_application_client *client,
    uint32_t descriptor,
    size_t count,
    struct micros_application_vfs_result *result
);

/* On success the page address is in result->position. */
enum micros_application_client_error micros_application_map_file(
    uint32_t descriptor, uint64_t offset, struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_unmap_file(
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_mmap(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    struct micros_application_vm_result *result
);

enum micros_application_client_error micros_application_munmap(
    uint64_t address,
    uint64_t length,
    struct micros_application_vm_result *result
);

enum micros_application_client_error micros_application_mprotect(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    struct micros_application_vm_result *result
);

enum micros_application_client_error micros_application_wait_flags(
    uint64_t pid,
    uint32_t flags,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_waitid(
    uint64_t selector,
    uint32_t flags,
    uint32_t *child_uid_out,
    bool *traced_stop_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_kill(
    uint64_t target_pid,
    uint32_t signo,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_sigaction(
    uint32_t signo,
    uint32_t disposition,
    micros_signal_handler_t handler,
    uint64_t sa_mask,
    uint32_t sa_flags,
    struct micros_application_sigaction_result *result
);

enum micros_application_client_error micros_application_sigprocmask(
    uint32_t how,
    uint64_t mask,
    struct micros_application_sigprocmask_result *result
);

enum micros_application_client_error micros_application_sigsuspend(
    uint64_t mask,
    struct micros_application_pm_result *result
);
enum micros_application_client_error micros_application_sigqueue(
    uint64_t target_pid,
    uint32_t signo,
    int32_t si_code,
    uint64_t si_value,
    struct micros_application_pm_result *result
);
enum micros_application_client_error micros_application_sigtimedwait(
    uint64_t wait_set,
    bool has_timeout,
    uint64_t timeout_sec,
    uint64_t timeout_nsec,
    struct micros_application_sigwait_result *result
);

void micros_application_sigreturn(uintptr_t frame_sp);
void micros_application_sigreturn_trampoline(void);

enum micros_application_client_error micros_application_setpgid(
    uint64_t pid,
    uint64_t pgid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_getpgid(
    uint64_t pid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_setsid(
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_getsid(
    uint64_t pid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_tcgetpgrp(
    uint32_t descriptor,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_tiocsctty(
    uint32_t descriptor,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_tcsetpgrp(
    uint32_t descriptor,
    uint64_t pgid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_kill_group(
    uint64_t pgid,
    uint32_t signo,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_kill_all(
    uint32_t signo,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_wait_pgid(
    uint64_t pgid,
    uint32_t flags,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_getcred(
    struct micros_application_cred_result *result
);

enum micros_application_client_error micros_application_setuid(
    uint32_t uid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_seteuid(
    uint32_t euid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_setreuid(
    uint32_t ruid,
    uint32_t euid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_setresuid(
    uint32_t ruid,
    uint32_t euid,
    uint32_t suid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_setgid(
    uint32_t gid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_setegid(
    uint32_t egid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_setregid(
    uint32_t rgid,
    uint32_t egid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_setresgid(
    uint32_t rgid,
    uint32_t egid,
    uint32_t sgid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_getgroups(
    struct micros_application_groups_result *result
);

enum micros_application_client_error micros_application_setgroups(
    uint32_t count,
    const uint32_t *groups,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_umask(
    uint32_t mask,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_fchmodat(
    struct micros_application_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t mode,
    bool nofollow,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_chmod(
    struct micros_application_client *client,
    const char *path,
    uint32_t mode,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_fchmod(
    uint32_t descriptor,
    uint32_t mode,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_fchownat(
    struct micros_application_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t uid,
    uint32_t gid,
    bool nofollow,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_chown(
    struct micros_application_client *client,
    const char *path,
    uint32_t uid,
    uint32_t gid,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_fchown(
    uint32_t descriptor,
    uint32_t uid,
    uint32_t gid,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_faccessat(
    struct micros_application_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t mode,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_access(
    struct micros_application_client *client,
    const char *path,
    uint32_t mode,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_utimensat(
    struct micros_application_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    bool nofollow,
    const struct micros_vfs_utimens *utimens,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_futimens(
    uint32_t descriptor,
    const struct micros_vfs_utimens *utimens,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_clock_gettime(
    uint32_t clock_id,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_clock_settime(
    uint32_t clock_id,
    uint64_t sec,
    uint64_t nsec,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_clock_getres(
    uint32_t clock_id,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_clock_getcpuclockid(
    uint32_t pid,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_nanosleep(
    uint64_t sec,
    uint64_t nsec,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_clock_nanosleep(
    uint32_t clock_id,
    uint32_t flags,
    uint64_t sec,
    uint64_t nsec,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_alarm(
    uint32_t seconds,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_setitimer(
    uint32_t which,
    uint64_t value_ns,
    uint64_t interval_ns,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_getitimer(
    uint32_t which,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_timer_create(
    uint32_t clock_id,
    uint32_t signo,
    struct micros_application_time_result *result
);
enum micros_application_client_error micros_application_timer_create_sival(
    uint32_t clock_id,
    uint32_t signo,
    uint64_t sival,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_timer_settime(
    uint32_t timer_id,
    uint32_t flags,
    uint64_t value_ns,
    uint64_t interval_ns,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_timer_gettime(
    uint32_t timer_id,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_timer_getoverrun(
    uint32_t timer_id,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_timer_delete(
    uint32_t timer_id,
    struct micros_application_time_result *result
);

enum micros_application_client_error micros_application_mmap_backing(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t object_page_offset,
    struct micros_application_vm_result *result
);

enum micros_application_client_error micros_application_vm_populate_page(
    struct micros_application_client *client,
    uint64_t virtual_address,
    uint32_t flags,
    struct micros_application_vm_result *result
);

enum micros_application_client_error micros_application_vm_msync_check(
    uint64_t address,
    uint64_t length,
    struct micros_application_vm_result *result
);

enum micros_application_client_error micros_application_vm_mlock(
    uint64_t address,
    uint64_t length,
    struct micros_application_vm_result *result
);

enum micros_application_client_error micros_application_vm_munlock(
    uint64_t address,
    uint64_t length,
    struct micros_application_vm_result *result
);

enum micros_application_client_error micros_application_vm_mlockall(
    uint32_t flags,
    struct micros_application_vm_result *result
);

enum micros_application_client_error micros_application_vm_munlockall(
    struct micros_application_vm_result *result
);

enum micros_application_client_error micros_application_map_auth_pin(
    uint32_t descriptor,
    uint32_t flags,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_map_unpin(
    uint32_t pin_id,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_map_pread(
    struct micros_application_client *client,
    uint32_t descriptor,
    uint32_t flags,
    int64_t offset,
    size_t count,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_map_pwrite(
    struct micros_application_client *client,
    uint32_t descriptor,
    uint32_t flags,
    int64_t offset,
    const uint8_t *bytes,
    size_t count,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_map_populate(
    uint32_t pin_id,
    uint32_t flags,
    int64_t file_offset,
    uint64_t virtual_address,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_wait_rusage(
    uint64_t selector,
    uint32_t flags,
    struct micros_pm_rusage_snapshot *rusage_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_getrusage(
    uint32_t who,
    struct micros_pm_rusage_snapshot *rusage_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_times(
    uint64_t *utime_ns,
    uint64_t *stime_ns,
    uint64_t *cutime_ns,
    uint64_t *cstime_ns,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_getrlimit(
    uint32_t resource,
    uint64_t *cur_out,
    uint64_t *max_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_setrlimit(
    uint32_t resource,
    uint64_t cur,
    uint64_t max,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_ptrace(
    uint32_t request,
    uint64_t pid,
    uint64_t addr,
    uint64_t data,
    struct micros_user_context *regs_io,
    uint64_t *word_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_shutdown(
    uint32_t action,
    uint32_t flags,
    uint32_t grace_ms,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_sync(
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_statvfs(
    struct micros_application_client *client,
    const char *path,
    struct micros_vfs_statvfs *out,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_fstatvfs(
    struct micros_application_client *client,
    uint32_t descriptor,
    struct micros_vfs_statvfs *out,
    struct micros_application_vfs_result *result
);

enum micros_application_client_error micros_application_getpriority(
    uint32_t which,
    uint64_t who,
    int32_t *nice_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_setpriority(
    uint32_t which,
    uint64_t who,
    int32_t value,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_get_affinity(
    uint64_t pid,
    uint64_t *mask_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_set_affinity(
    uint64_t pid,
    uint64_t cpu_mask,
    uint64_t *effective_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_load_info(
    struct micros_load_info *info_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_sysconf_info(
    struct micros_load_info *info_out,
    struct micros_application_pm_result *result
);

struct micros_application_service_status {
    uint64_t pid;
    micros_endpoint_t endpoint;
    uint32_t instance_id;
    uint8_t rs_state;
    uint8_t restart_count;
    uint8_t max_restarts;
    uint8_t state_policy;
};

struct micros_rs_hw_policy;

enum micros_application_client_error micros_application_service_up(
    const char *label,
    const char *path,
    const char *const argv[],
    size_t argc,
    uint8_t max_restarts,
    uint8_t state_policy,
    struct micros_application_service_status *status_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_service_up_hw(
    const char *label,
    const char *path,
    const char *const argv[],
    size_t argc,
    uint8_t max_restarts,
    uint8_t state_policy,
    const struct micros_rs_hw_policy *hw_policy,
    struct micros_application_service_status *status_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_service_control(
    uint32_t op,
    const char *label,
    struct micros_application_service_status *status_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_pm_sandbox(
    uint32_t op,
    uint32_t subflags,
    uint32_t promises,
    uint32_t exec_promises,
    uint32_t *flags_out,
    uint32_t *promises_out,
    uint32_t *exec_promises_out,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_vfs_unveil(
    struct micros_application_client *client,
    const char *path,
    uint32_t perms,
    uint32_t flags,
    struct micros_application_vfs_result *result
);

struct micros_application_container_info {
    uint64_t ns_pid;
    uint64_t ns_ppid;
    uint8_t uts_ns;
    uint8_t pid_ns;
    uint8_t mnt_ns;
    uint8_t cgroup_id;
    uint8_t pending_pid_ns;
    uint8_t hostname_len;
    uint8_t net_ns;
    uint8_t reserved;
};

enum micros_application_client_error micros_application_container_unshare(
    uint32_t clone_flags,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_container_setns(
    uint32_t nstype,
    uint32_t ns_id,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_container_get_info(
    struct micros_application_container_info *info_out,
    char *hostname_out,
    size_t hostname_cap,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_container_sethostname(
    const char *name,
    size_t len,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_container_cgroup_create(
    const char *name,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_container_cgroup_delete(
    const char *name,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_container_cgroup_set_limit(
    const char *name,
    uint32_t limit_kind,
    uint64_t value,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_container_cgroup_attach(
    const char *name,
    uint64_t pid,
    struct micros_application_pm_result *result
);

enum micros_application_client_error micros_application_container_cgroup_query(
    struct micros_cgroup_snapshot *snapshot_out,
    struct micros_application_pm_result *result
);

#endif

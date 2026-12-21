#ifndef APPLICATION_CLIENT_H
#define APPLICATION_CLIENT_H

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

enum app_client_error {
    APP_CLIENT_OK = 0,
    APP_CLIENT_ERROR_ARGUMENT,
    APP_CLIENT_ERROR_RUNTIME,
    APP_CLIENT_ERROR_PROTOCOL,
    APP_CLIENT_ERROR_INVARIANT,
};

struct app_client {
    _Alignas(4096) uint8_t page[4096];
};

struct app_pm_result {
    enum pm_result result;
    enum pm_exit_kind exit_kind;
    int32_t exit_code;
    uint64_t pid;
};

typedef void (*signal_handler_t)(
    uint32_t signo,
    struct signal_frame *frame
);

struct app_sigaction_result {
    enum pm_result result;
    uint32_t flags;
    uint32_t disposition;
    uint32_t reserved;
    uint64_t handler_pc;
    uint64_t restorer_pc;
    uint64_t mask;
};

struct app_sigprocmask_result {
    enum pm_result result;
    uint32_t reserved;
    uint64_t old_mask;
    uint64_t pending_mask;
};

struct app_sigwait_result {
    enum pm_result result;
    uint32_t signo;
    int32_t si_code;
    uint32_t si_pid;
    uint32_t si_uid;
    uint32_t reserved;
    uint64_t si_value;
};

struct app_process_snapshot {
    uint32_t record_count;
    uint32_t reserved;
    struct pm_process_snapshot_record
        records[PM_PROCESS_RECORD_CAPACITY];
};

struct app_system_process_snapshot {
    uint32_t record_count;
    uint32_t reserved;
    struct pm_system_snapshot_record
        records[PM_PROCESS_RECORD_CAPACITY];
};

struct app_vfs_result {
    enum vfs_result result;
    /* PIPE returns read/write descriptors here and in mode. FCNTL returns its value here. */
    uint32_t descriptor;
    uint32_t mode;
    /* STAT/FSTAT return size here and object identity in position, plus uid/gid below. */
    uint64_t count;
    uint64_t position;
    uint32_t uid;
    uint32_t gid;
};

struct app_cred_result {
    enum pm_result result;
    uint32_t ngroups;
    uint32_t ruid;
    uint32_t euid;
    uint32_t suid;
    uint32_t rgid;
    uint32_t egid;
    uint32_t sgid;
};

struct app_groups_result {
    enum pm_result result;
    uint32_t ngroups;
    uint32_t groups[PM_CRED_GROUPS_MAX];
};

struct app_time_result {
    enum pm_result result;
    uint32_t value_u32;
    uint64_t sec;
    uint64_t nsec;
};

struct app_vm_result {
    enum vm_user_result result;
    uint64_t address;
};

enum app_client_error app_spawn(
    struct app_client *client,
    const char *path,
    const char *const arguments[],
    size_t argument_count,
    const char *const environment[],
    size_t environment_count,
    const struct spawn_descriptor_action *descriptor_actions,
    size_t descriptor_action_count,
    struct app_pm_result *result
);

/* Only returns on failure; on success the caller image is replaced without replying. */
enum app_client_error app_exec(
    struct app_client *client,
    const char *path,
    const char *const arguments[],
    size_t argument_count,
    const char *const environment[],
    size_t environment_count,
    struct app_pm_result *result
);

enum app_client_error app_fexec(
    struct app_client *client,
    uint32_t descriptor,
    const char *const arguments[],
    size_t argument_count,
    const char *const environment[],
    size_t environment_count,
    struct app_pm_result *result
);

/* Returns child_pid in parent and pid == 0 (with updated micros_application_pid) in child. */
enum app_client_error app_fork(
    struct app_pm_result *result
);

enum app_client_error app_wait(
    uint64_t pid,
    struct app_pm_result *result
);

enum app_client_error app_process_list(
    struct app_client *client,
    struct app_process_snapshot *snapshot,
    enum pm_result *result
);

enum app_client_error app_system_process_list(
    struct app_client *client,
    struct app_system_process_snapshot *snapshot,
    enum pm_result *result
);

enum app_client_error app_getppid(
    struct app_client *client,
    uint64_t *ppid,
    enum pm_result *result
);

enum app_client_error app_openat(
    struct app_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t flags,
    uint32_t mode,
    struct app_vfs_result *result
);

enum app_client_error app_open(
    struct app_client *client,
    const char *path,
    uint32_t flags,
    uint32_t mode,
    struct app_vfs_result *result
);

enum app_client_error app_close(
    uint32_t descriptor,
    struct app_vfs_result *result
);

/* Flags for PIPE, DUP and DUP2 use MICROS_VFS_FD_CLOEXEC / MICROS_VFS_FD_CLOFORK. */
enum app_client_error app_pipe_flags(
    uint32_t fd_flags, uint32_t open_flags, struct app_vfs_result *result
);
enum app_client_error app_pipe(
    uint32_t flags, struct app_vfs_result *result
);
enum app_client_error app_dup(
    uint32_t descriptor, uint32_t minimum, uint32_t flags, struct app_vfs_result *result
);
enum app_client_error app_dup2(
    uint32_t descriptor, uint32_t target, uint32_t flags, struct app_vfs_result *result
);
enum app_client_error app_dup3(
    uint32_t descriptor, uint32_t target, uint32_t flags, struct app_vfs_result *result
);
enum app_client_error app_fcntl(
    uint32_t descriptor, enum vfs_fcntl_command command, uint32_t argument,
    struct app_vfs_result *result
);
enum app_client_error app_flock(
    uint32_t descriptor, enum vfs_flock_command command,
    enum vfs_lock_type lock_type, enum vfs_seek_whence whence,
    int64_t start, int64_t length, struct app_vfs_result *result
);
enum app_client_error app_poll(
    uint32_t want_in, uint32_t want_out, uint32_t check_valid, uint32_t flags,
    struct app_vfs_result *result
);
enum app_client_error app_socket_call(
    struct app_client *client,
    uint32_t descriptor_or_domain,
    enum vfs_socket_command command,
    uint32_t argument,
    uint32_t grant_permission,
    size_t grant_length,
    struct app_vfs_result *result
);
enum app_client_error app_lseek(
    uint32_t descriptor, int64_t offset, enum vfs_seek_whence whence,
    struct app_vfs_result *result
);
enum app_client_error app_fstat(
    uint32_t descriptor, struct app_vfs_result *result
);
enum app_client_error app_fstat_info(
    struct app_client *client, uint32_t descriptor,
    struct vfs_stat_info *info_out, struct app_vfs_result *result
);
enum app_client_error app_stat(
    struct app_client *client, const char *path, struct app_vfs_result *result
);
enum app_client_error app_lstat(
    struct app_client *client, const char *path, struct app_vfs_result *result
);
enum app_client_error app_statat_info(
    struct app_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, bool nofollow, struct vfs_stat_info *info_out,
    struct app_vfs_result *result
);
enum app_client_error app_mkdirat(
    struct app_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, uint32_t mode, struct app_vfs_result *result
);
enum app_client_error app_mkdir(
    struct app_client *client, const char *path, uint32_t mode,
    struct app_vfs_result *result
);
enum app_client_error app_chdir(
    struct app_client *client, const char *path,
    struct app_vfs_result *result
);
enum app_client_error app_chroot(
    struct app_client *client, const char *path,
    struct app_vfs_result *result
);
enum app_client_error app_mount(
    struct app_client *client,
    const char *source,
    const char *target,
    const char *fstype,
    uint32_t flags,
    const char *options,
    struct app_vfs_result *result
);
enum app_client_error app_umount(
    struct app_client *client,
    const char *target,
    uint32_t flags,
    struct app_vfs_result *result
);

enum app_client_error app_swapon(
    struct app_client *client,
    const char *path,
    uint32_t swapflags,
    struct app_vfs_result *result
);

enum app_client_error app_swapoff(
    struct app_client *client,
    const char *path,
    struct app_vfs_result *result
);
enum app_client_error app_blkctl(
    struct app_client *client,
    struct blkctl_wire *wire,
    struct app_vfs_result *result
);
enum app_client_error app_fchdir(
    uint32_t descriptor, struct app_vfs_result *result
);
enum app_client_error app_mkfifoat(
    struct app_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, uint32_t mode, struct app_vfs_result *result
);
enum app_client_error app_mkfifo(
    struct app_client *client, const char *path, uint32_t mode,
    struct app_vfs_result *result
);
enum app_client_error app_unlinkat(
    struct app_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, bool remove_dir, struct app_vfs_result *result
);
enum app_client_error app_unlink(
    struct app_client *client, const char *path,
    struct app_vfs_result *result
);
enum app_client_error app_rmdir(
    struct app_client *client, const char *path,
    struct app_vfs_result *result
);
enum app_client_error app_renameat(
    struct app_client *client,
    bool has_old_dirfd, uint32_t old_dirfd, const char *old_path,
    bool has_new_dirfd, uint32_t new_dirfd, const char *new_path,
    struct app_vfs_result *result
);
enum app_client_error app_rename(
    struct app_client *client, const char *old_path, const char *new_path,
    struct app_vfs_result *result
);
enum app_client_error app_linkat(
    struct app_client *client,
    bool has_old_dirfd, uint32_t old_dirfd, const char *old_path,
    bool has_new_dirfd, uint32_t new_dirfd, const char *new_path,
    bool nofollow, struct app_vfs_result *result
);
enum app_client_error app_link(
    struct app_client *client, const char *old_path, const char *new_path,
    struct app_vfs_result *result
);
enum app_client_error app_symlinkat(
    struct app_client *client, const char *target,
    bool has_dirfd, uint32_t dirfd, const char *link_path,
    struct app_vfs_result *result
);
enum app_client_error app_symlink(
    struct app_client *client, const char *target, const char *link_path,
    struct app_vfs_result *result
);
enum app_client_error app_readlinkat(
    struct app_client *client, bool has_dirfd, uint32_t dirfd,
    const char *path, size_t count, struct app_vfs_result *result
);
enum app_client_error app_readlink(
    struct app_client *client, const char *path, size_t count,
    struct app_vfs_result *result
);
enum app_client_error app_truncate(
    struct app_client *client, const char *path, int64_t length,
    struct app_vfs_result *result
);
enum app_client_error app_ftruncate(
    uint32_t descriptor, int64_t length, struct app_vfs_result *result
);
enum app_client_error app_fsync(
    uint32_t descriptor, struct app_vfs_result *result
);

enum app_client_error app_read(
    struct app_client *client,
    uint32_t descriptor,
    size_t count,
    struct app_vfs_result *result
);

enum app_client_error app_read_before(
    struct app_client *client, uint32_t descriptor, size_t count, uint64_t deadline,
    uint8_t interbyte_deciseconds,
    struct app_vfs_result *result
);

/* Data commands transfer bytes at client->page; scalar commands pass an argument. */
enum app_client_error app_tty_ioctl(
    struct app_client *client, uint32_t descriptor, uint32_t command,
    uint64_t argument, size_t count, uint32_t permission,
    struct app_vfs_result *result
);

enum app_client_error app_write(
    struct app_client *client,
    uint32_t descriptor,
    const uint8_t *bytes,
    size_t count,
    struct app_vfs_result *result
);

enum app_client_error app_write_all(
    struct app_client *client,
    uint32_t descriptor,
    const uint8_t *bytes,
    size_t count,
    enum vfs_result *result
);

enum app_client_error app_getdents(
    struct app_client *client,
    uint32_t descriptor,
    size_t count,
    struct app_vfs_result *result
);

enum app_client_error app_getdents_posix(
    struct app_client *client,
    uint32_t descriptor,
    size_t count,
    struct app_vfs_result *result
);

/* On success the page address is in result->position. */
enum app_client_error app_map_file(
    uint32_t descriptor, uint64_t offset, struct app_vfs_result *result
);

enum app_client_error app_unmap_file(
    struct app_vfs_result *result
);

enum app_client_error app_mmap(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    struct app_vm_result *result
);

enum app_client_error app_munmap(
    uint64_t address,
    uint64_t length,
    struct app_vm_result *result
);

enum app_client_error app_mprotect(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    struct app_vm_result *result
);

enum app_client_error app_wait_flags(
    uint64_t pid,
    uint32_t flags,
    struct app_pm_result *result
);

enum app_client_error app_waitid(
    uint64_t selector,
    uint32_t flags,
    uint32_t *child_uid_out,
    bool *traced_stop_out,
    struct app_pm_result *result
);

enum app_client_error app_kill(
    uint64_t target_pid,
    uint32_t signo,
    struct app_pm_result *result
);

enum app_client_error app_sigaction(
    uint32_t signo,
    uint32_t disposition,
    signal_handler_t handler,
    uint64_t sa_mask,
    uint32_t sa_flags,
    struct app_sigaction_result *result
);

enum app_client_error app_sigprocmask(
    uint32_t how,
    uint64_t mask,
    struct app_sigprocmask_result *result
);

enum app_client_error app_sigsuspend(
    uint64_t mask,
    struct app_pm_result *result
);
enum app_client_error app_sigqueue(
    uint64_t target_pid,
    uint32_t signo,
    int32_t si_code,
    uint64_t si_value,
    struct app_pm_result *result
);
enum app_client_error app_sigtimedwait(
    uint64_t wait_set,
    bool has_timeout,
    uint64_t timeout_sec,
    uint64_t timeout_nsec,
    struct app_sigwait_result *result
);

void app_sigreturn(uintptr_t frame_sp);
void app_sigreturn_trampoline(void);

enum app_client_error app_setpgid(
    uint64_t pid,
    uint64_t pgid,
    struct app_pm_result *result
);

enum app_client_error app_getpgid(
    uint64_t pid,
    struct app_pm_result *result
);

enum app_client_error app_setsid(
    struct app_pm_result *result
);

enum app_client_error app_getsid(
    uint64_t pid,
    struct app_pm_result *result
);

enum app_client_error app_tcgetpgrp(
    uint32_t descriptor,
    struct app_pm_result *result
);

enum app_client_error app_tiocsctty(
    uint32_t descriptor,
    struct app_pm_result *result
);

enum app_client_error app_tcsetpgrp(
    uint32_t descriptor,
    uint64_t pgid,
    struct app_pm_result *result
);

enum app_client_error app_kill_group(
    uint64_t pgid,
    uint32_t signo,
    struct app_pm_result *result
);

enum app_client_error app_kill_all(
    uint32_t signo,
    struct app_pm_result *result
);

enum app_client_error app_wait_pgid(
    uint64_t pgid,
    uint32_t flags,
    struct app_pm_result *result
);

enum app_client_error app_getcred(
    struct app_cred_result *result
);

enum app_client_error app_setuid(
    uint32_t uid,
    struct app_pm_result *result
);

enum app_client_error app_seteuid(
    uint32_t euid,
    struct app_pm_result *result
);

enum app_client_error app_setreuid(
    uint32_t ruid,
    uint32_t euid,
    struct app_pm_result *result
);

enum app_client_error app_setresuid(
    uint32_t ruid,
    uint32_t euid,
    uint32_t suid,
    struct app_pm_result *result
);

enum app_client_error app_setgid(
    uint32_t gid,
    struct app_pm_result *result
);

enum app_client_error app_setegid(
    uint32_t egid,
    struct app_pm_result *result
);

enum app_client_error app_setregid(
    uint32_t rgid,
    uint32_t egid,
    struct app_pm_result *result
);

enum app_client_error app_setresgid(
    uint32_t rgid,
    uint32_t egid,
    uint32_t sgid,
    struct app_pm_result *result
);

enum app_client_error app_getgroups(
    struct app_groups_result *result
);

enum app_client_error app_setgroups(
    uint32_t count,
    const uint32_t *groups,
    struct app_pm_result *result
);

enum app_client_error app_umask(
    uint32_t mask,
    struct app_vfs_result *result
);

enum app_client_error app_fchmodat(
    struct app_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t mode,
    bool nofollow,
    struct app_vfs_result *result
);

enum app_client_error app_chmod(
    struct app_client *client,
    const char *path,
    uint32_t mode,
    struct app_vfs_result *result
);

enum app_client_error app_fchmod(
    uint32_t descriptor,
    uint32_t mode,
    struct app_vfs_result *result
);

enum app_client_error app_fchownat(
    struct app_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t uid,
    uint32_t gid,
    bool nofollow,
    struct app_vfs_result *result
);

enum app_client_error app_chown(
    struct app_client *client,
    const char *path,
    uint32_t uid,
    uint32_t gid,
    struct app_vfs_result *result
);

enum app_client_error app_fchown(
    uint32_t descriptor,
    uint32_t uid,
    uint32_t gid,
    struct app_vfs_result *result
);

enum app_client_error app_faccessat(
    struct app_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    uint32_t mode,
    struct app_vfs_result *result
);

enum app_client_error app_access(
    struct app_client *client,
    const char *path,
    uint32_t mode,
    struct app_vfs_result *result
);

enum app_client_error app_utimensat(
    struct app_client *client,
    bool has_dirfd,
    uint32_t dirfd,
    const char *path,
    bool nofollow,
    const struct vfs_utimens *utimens,
    struct app_vfs_result *result
);

enum app_client_error app_futimens(
    uint32_t descriptor,
    const struct vfs_utimens *utimens,
    struct app_vfs_result *result
);

enum app_client_error app_clock_gettime(
    uint32_t clock_id,
    struct app_time_result *result
);

enum app_client_error app_clock_settime(
    uint32_t clock_id,
    uint64_t sec,
    uint64_t nsec,
    struct app_time_result *result
);

enum app_client_error app_clock_getres(
    uint32_t clock_id,
    struct app_time_result *result
);

enum app_client_error app_clock_getcpuclockid(
    uint32_t pid,
    struct app_time_result *result
);

enum app_client_error app_nanosleep(
    uint64_t sec,
    uint64_t nsec,
    struct app_time_result *result
);

enum app_client_error app_clock_nanosleep(
    uint32_t clock_id,
    uint32_t flags,
    uint64_t sec,
    uint64_t nsec,
    struct app_time_result *result
);

enum app_client_error app_alarm(
    uint32_t seconds,
    struct app_time_result *result
);

enum app_client_error app_setitimer(
    uint32_t which,
    uint64_t value_ns,
    uint64_t interval_ns,
    struct app_time_result *result
);

enum app_client_error app_getitimer(
    uint32_t which,
    struct app_time_result *result
);

enum app_client_error app_timer_create(
    uint32_t clock_id,
    uint32_t signo,
    struct app_time_result *result
);
enum app_client_error app_timer_create_sival(
    uint32_t clock_id,
    uint32_t signo,
    uint64_t sival,
    struct app_time_result *result
);

enum app_client_error app_timer_settime(
    uint32_t timer_id,
    uint32_t flags,
    uint64_t value_ns,
    uint64_t interval_ns,
    struct app_time_result *result
);

enum app_client_error app_timer_gettime(
    uint32_t timer_id,
    struct app_time_result *result
);

enum app_client_error app_timer_getoverrun(
    uint32_t timer_id,
    struct app_time_result *result
);

enum app_client_error app_timer_delete(
    uint32_t timer_id,
    struct app_time_result *result
);

enum app_client_error app_mmap_backing(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t object_page_offset,
    struct app_vm_result *result
);

enum app_client_error app_vm_populate_page(
    struct app_client *client,
    uint64_t virtual_address,
    uint32_t flags,
    struct app_vm_result *result
);

enum app_client_error app_vm_msync_check(
    uint64_t address,
    uint64_t length,
    struct app_vm_result *result
);

enum app_client_error app_vm_mlock(
    uint64_t address,
    uint64_t length,
    struct app_vm_result *result
);

enum app_client_error app_vm_munlock(
    uint64_t address,
    uint64_t length,
    struct app_vm_result *result
);

enum app_client_error app_vm_mlockall(
    uint32_t flags,
    struct app_vm_result *result
);

enum app_client_error app_vm_munlockall(
    struct app_vm_result *result
);

enum app_client_error app_map_auth_pin(
    uint32_t descriptor,
    uint32_t flags,
    struct app_vfs_result *result
);

enum app_client_error app_map_unpin(
    uint32_t pin_id,
    struct app_vfs_result *result
);

enum app_client_error app_map_pread(
    struct app_client *client,
    uint32_t descriptor,
    uint32_t flags,
    int64_t offset,
    size_t count,
    struct app_vfs_result *result
);

enum app_client_error app_map_pwrite(
    struct app_client *client,
    uint32_t descriptor,
    uint32_t flags,
    int64_t offset,
    const uint8_t *bytes,
    size_t count,
    struct app_vfs_result *result
);

enum app_client_error app_map_populate(
    uint32_t pin_id,
    uint32_t flags,
    int64_t file_offset,
    uint64_t virtual_address,
    struct app_vfs_result *result
);

enum app_client_error app_wait_rusage(
    uint64_t selector,
    uint32_t flags,
    struct pm_rusage_snapshot *rusage_out,
    struct app_pm_result *result
);

enum app_client_error app_getrusage(
    uint32_t who,
    struct pm_rusage_snapshot *rusage_out,
    struct app_pm_result *result
);

enum app_client_error app_times(
    uint64_t *utime_ns,
    uint64_t *stime_ns,
    uint64_t *cutime_ns,
    uint64_t *cstime_ns,
    struct app_pm_result *result
);

enum app_client_error app_getrlimit(
    uint32_t resource,
    uint64_t *cur_out,
    uint64_t *max_out,
    struct app_pm_result *result
);

enum app_client_error app_setrlimit(
    uint32_t resource,
    uint64_t cur,
    uint64_t max,
    struct app_pm_result *result
);

enum app_client_error app_ptrace(
    uint32_t request,
    uint64_t pid,
    uint64_t addr,
    uint64_t data,
    struct user_context *regs_io,
    uint64_t *word_out,
    struct app_pm_result *result
);

enum app_client_error app_shutdown(
    uint32_t action,
    uint32_t flags,
    uint32_t grace_ms,
    struct app_pm_result *result
);

enum app_client_error app_sync(
    struct app_vfs_result *result
);

enum app_client_error app_statvfs(
    struct app_client *client,
    const char *path,
    struct vfs_statvfs *out,
    struct app_vfs_result *result
);

enum app_client_error app_fstatvfs(
    struct app_client *client,
    uint32_t descriptor,
    struct vfs_statvfs *out,
    struct app_vfs_result *result
);

enum app_client_error app_getpriority(
    uint32_t which,
    uint64_t who,
    int32_t *nice_out,
    struct app_pm_result *result
);

enum app_client_error app_setpriority(
    uint32_t which,
    uint64_t who,
    int32_t value,
    struct app_pm_result *result
);

enum app_client_error app_get_affinity(
    uint64_t pid,
    uint64_t *mask_out,
    struct app_pm_result *result
);

enum app_client_error app_set_affinity(
    uint64_t pid,
    uint64_t cpu_mask,
    uint64_t *effective_out,
    struct app_pm_result *result
);

enum app_client_error app_load_info(
    struct micros_load_info *info_out,
    struct app_pm_result *result
);

enum app_client_error app_sysconf_info(
    struct micros_load_info *info_out,
    struct app_pm_result *result
);

struct app_service_status {
    uint64_t pid;
    endpoint_t endpoint;
    uint32_t instance_id;
    uint32_t update_count;
    uint32_t lu_abort_reason;
    uint8_t rs_state;
    uint8_t restart_count;
    uint8_t max_restarts;
    uint8_t state_policy;
};

struct rs_hw_policy;

enum app_client_error app_service_up(
    const char *label,
    const char *path,
    const char *const argv[],
    size_t argc,
    uint8_t max_restarts,
    uint8_t state_policy,
    struct app_service_status *status_out,
    struct app_pm_result *result
);

enum app_client_error app_service_up_hw(
    const char *label,
    const char *path,
    const char *const argv[],
    size_t argc,
    uint8_t max_restarts,
    uint8_t state_policy,
    const struct rs_hw_policy *hw_policy,
    struct app_service_status *status_out,
    struct app_pm_result *result
);

enum app_client_error app_service_update_hw(
    const char *label,
    const char *path,
    const char *const argv[],
    size_t argc,
    uint32_t timeout_ms,
    uint8_t lu_flags,
    const struct rs_hw_policy *hw_policy,
    struct app_service_status *status_out,
    struct app_pm_result *result
);

enum app_client_error app_service_control(
    uint32_t op,
    const char *label,
    struct app_service_status *status_out,
    struct app_pm_result *result
);

enum app_client_error app_service_lu_await(
    void *buf,
    size_t buf_cap,
    size_t *len_out,
    uint32_t *ver_out,
    uint32_t *outcome_out,
    struct app_pm_result *result
);

enum app_client_error app_service_lu_handoff(
    const void *buf,
    size_t len,
    uint32_t version,
    uint32_t *outcome_out,
    struct app_pm_result *result
);

enum app_client_error app_service_lu_refuse(
    uint32_t reason,
    struct app_pm_result *result
);

enum app_client_error app_service_lu_commit(
    bool commit_ok,
    uint32_t fail_code,
    uint32_t *outcome_out,
    struct app_pm_result *result
);

enum app_client_error app_pm_sandbox(
    uint32_t op,
    uint32_t subflags,
    uint32_t promises,
    uint32_t exec_promises,
    uint32_t *flags_out,
    uint32_t *promises_out,
    uint32_t *exec_promises_out,
    struct app_pm_result *result
);

enum app_client_error app_vfs_unveil(
    struct app_client *client,
    const char *path,
    uint32_t perms,
    uint32_t flags,
    struct app_vfs_result *result
);

struct app_container_info {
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

enum app_client_error app_container_unshare(
    uint32_t clone_flags,
    struct app_pm_result *result
);

enum app_client_error app_container_setns(
    uint32_t nstype,
    uint32_t ns_id,
    struct app_pm_result *result
);

enum app_client_error app_container_get_info(
    struct app_container_info *info_out,
    char *hostname_out,
    size_t hostname_cap,
    struct app_pm_result *result
);

enum app_client_error app_container_sethostname(
    const char *name,
    size_t len,
    struct app_pm_result *result
);

enum app_client_error app_container_cgroup_create(
    const char *name,
    struct app_pm_result *result
);

enum app_client_error app_container_cgroup_delete(
    const char *name,
    struct app_pm_result *result
);

enum app_client_error app_container_cgroup_set_limit(
    const char *name,
    uint32_t limit_kind,
    uint64_t value,
    struct app_pm_result *result
);

enum app_client_error app_container_cgroup_attach(
    const char *name,
    uint64_t pid,
    struct app_pm_result *result
);

enum app_client_error app_container_cgroup_query(
    struct cgroup_snapshot *snapshot_out,
    struct app_pm_result *result
);

#endif

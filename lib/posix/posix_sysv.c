#include "lib/posix/posix_internal.h"
#include "lib/posix/posix_sysv_core.h"

#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

_Static_assert(IPC_CREAT == MICROS_SYSV_IPC_CREAT, "IPC_CREAT mismatch");
_Static_assert(IPC_EXCL == MICROS_SYSV_IPC_EXCL, "IPC_EXCL mismatch");
_Static_assert(IPC_NOWAIT == MICROS_SYSV_IPC_NOWAIT, "IPC_NOWAIT mismatch");
_Static_assert(SEM_UNDO == MICROS_SYSV_SEM_UNDO, "SEM_UNDO mismatch");
_Static_assert(MSG_NOERROR == MICROS_SYSV_MSG_NOERROR, "MSG_NOERROR mismatch");
_Static_assert(IPC_RMID == MICROS_SYSV_IPC_RMID, "IPC_RMID mismatch");
_Static_assert(IPC_SET == MICROS_SYSV_IPC_SET, "IPC_SET mismatch");
_Static_assert(IPC_STAT == MICROS_SYSV_IPC_STAT, "IPC_STAT mismatch");

#define SYSV_REG_PATH "/.sysv_reg"

enum {
    SYSV_ATTACH_MAX = 16,
    SYSV_UNDO_MAX = 16,
    SYSV_WAIT_SLICE_NS = 20000000,
};

union sysv_semun {
    int val;
    struct semid_ds *buf;
    unsigned short *array;
};

struct sysv_shm_attach {
    bool in_use;
    int32_t shmid;
    void *addr;
    size_t len;
};

struct sysv_exec_saved_attach {
    bool detached;
    int32_t shmid;
};

struct sysv_sem_undo_rec {
    bool in_use;
    int32_t semid;
    int32_t adj[MICROS_SYSV_SEM_SET_MAX];
    uint16_t gen[MICROS_SYSV_SEM_SET_MAX];
};

/*
 * Lock ordering invariant: ALWAYS acquire sysv_local_lock BEFORE sysv_reg->lock.
 * Never acquire sysv_local_lock while holding sysv_reg->lock.
 */
static struct micros_sysv_registry *sysv_reg;
static uint64_t sysv_reg_ino;
static uint32_t sysv_local_lock;
static struct sysv_shm_attach sysv_attaches[SYSV_ATTACH_MAX];
static struct sysv_sem_undo_rec sysv_undos[SYSV_UNDO_MAX];
static struct sysv_exec_saved_attach sysv_exec_saved[SYSV_ATTACH_MAX];
static bool sysv_exec_detached_reg;

static void sysv_spin_lock(uint32_t *lk)
{
    for (uint32_t spins = 0U;;) {
        uint32_t expected = 0U;

        if (__atomic_compare_exchange_n(
                lk, &expected, 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED
            )) {
            return;
        }
        if (++spins >= 64U) {
            spins = 0U;
            (void)micros_runtime_thread_yield();
        }
    }
}

static void sysv_spin_unlock(uint32_t *lk)
{
    __atomic_store_n(lk, 0U, __ATOMIC_RELEASE);
}

static void sysv_format_obj_path(const char *prefix, int32_t id, char out[48])
{
    (void)snprintf(out, 48, "%s%d", prefix, (int)id);
}

static void sysv_cred_now(struct micros_sysv_cred *cred)
{
    cred->euid = (uint32_t)geteuid();
    cred->egid = (uint32_t)getegid();
    cred->pid = (int32_t)getpid();
    cred->reserved = 0U;
    cred->now_sec = (int64_t)time(NULL);
}

static void sysv_copy_perm_out(const struct micros_sysv_perm *src, struct ipc_perm *dst)
{
    dst->uid = (uid_t)src->uid;
    dst->gid = (gid_t)src->gid;
    dst->cuid = (uid_t)src->cuid;
    dst->cgid = (gid_t)src->cgid;
    dst->mode = (mode_t)src->mode;
}

static void sysv_deliver_pending_signals(void)
{
    if (
        micros_posix_pthread_hooks != NULL
        && micros_posix_pthread_hooks->deliver_pending_signals != NULL
    ) {
        micros_posix_pthread_hooks->deliver_pending_signals();
    }
}

static void sysv_reg_add_pid_locked(struct micros_sysv_registry *r, int32_t pid)
{
    int free_idx = -1;
    uint32_t live = 0U;

    for (size_t i = 0; i < MICROS_SYSV_PROC_MAX; ++i) {
        if (r->attached_pids[i] == pid) {
            return;
        }
        if (r->attached_pids[i] == 0 && free_idx < 0) {
            free_idx = (int)i;
        }
    }
    if (free_idx >= 0) {
        r->attached_pids[free_idx] = pid;
        ++r->attached_procs;
        return;
    }
    /* Table full: prune dead PIDs before recording the new process. */
    for (size_t i = 0; i < MICROS_SYSV_PROC_MAX; ++i) {
        int32_t p = r->attached_pids[i];

        if (p == 0 || (kill((pid_t)p, 0) == -1 && errno == ESRCH)) {
            r->attached_pids[i] = 0;
            if (free_idx < 0) {
                free_idx = (int)i;
            }
        } else {
            ++live;
        }
    }
    if (free_idx >= 0) {
        r->attached_pids[free_idx] = pid;
        ++live;
    } else {
        ++live;
    }
    r->attached_procs = live;
}

static uint32_t sysv_reg_remove_pid_and_prune_locked(
    struct micros_sysv_registry *r,
    int32_t my_pid
)
{
    uint32_t live = 0U;

    for (size_t i = 0; i < MICROS_SYSV_PROC_MAX; ++i) {
        int32_t p = r->attached_pids[i];

        if (p == 0) {
            continue;
        }
        if (p == my_pid || (kill((pid_t)p, 0) == -1 && errno == ESRCH)) {
            r->attached_pids[i] = 0;
        } else {
            ++live;
        }
    }
    r->attached_procs = live;
    return live;
}

static struct micros_sysv_registry *sysv_acquire_reg_both_locked(void);
static struct micros_sysv_registry *sysv_acquire_reg_locked(void);

static void sysv_atfork_prepare(void)
{
    sysv_spin_lock(&sysv_local_lock);
}

static void sysv_atfork_parent(void)
{
    sysv_spin_unlock(&sysv_local_lock);
}

static void sysv_atfork_child(void)
{
    __atomic_store_n(&sysv_local_lock, 0U, __ATOMIC_RELAXED);
    memset(sysv_undos, 0, sizeof(sysv_undos));
    memset(sysv_exec_saved, 0, sizeof(sysv_exec_saved));
    sysv_exec_detached_reg = false;
    if (sysv_reg != NULL) {
        sysv_spin_lock(&sysv_reg->lock);
        if (sysv_reg->magic == MICROS_SYSV_REG_MAGIC) {
            sysv_reg_add_pid_locked(sysv_reg, (int32_t)getpid());
            for (size_t i = 0; i < SYSV_ATTACH_MAX; ++i) {
                if (sysv_attaches[i].in_use) {
                    if (sysv_attaches[i].addr != NULL) {
                        struct micros_sysv_shm_entry *e =
                            micros_sysv_shm_find(sysv_reg, sysv_attaches[i].shmid);
                        if (e != NULL) {
                            ++e->nattch;
                        }
                    } else {
                        sysv_attaches[i].in_use = false;
                    }
                }
            }
        }
        sysv_spin_unlock(&sysv_reg->lock);
    }
}

static void sysv_pre_exec_prepare(void)
{
    struct micros_sysv_cred cred;
    char path[48];
    void *flush_addrs[SYSV_ATTACH_MAX];
    size_t flush_lens[SYSV_ATTACH_MAX];
    size_t flush_count = 0U;
    struct micros_sysv_registry *reg_to_sync = NULL;
    bool unlinked_reg = false;

    sysv_spin_lock(&sysv_local_lock);
    if (sysv_reg == NULL) {
        sysv_spin_unlock(&sysv_local_lock);
        return;
    }
    for (size_t i = 0; i < SYSV_ATTACH_MAX; ++i) {
        if (sysv_attaches[i].in_use && sysv_attaches[i].addr != NULL) {
            flush_addrs[flush_count] = sysv_attaches[i].addr;
            flush_lens[flush_count] = sysv_attaches[i].len;
            ++flush_count;
        }
    }
    sysv_spin_unlock(&sysv_local_lock);

    /* Flush dirty pages on attached SHM segments before exec tears down mappings. */
    for (size_t i = 0; i < flush_count; ++i) {
        (void)msync(flush_addrs[i], flush_lens[i], MS_SYNC);
    }

    sysv_cred_now(&cred);
    sysv_spin_lock(&sysv_local_lock);
    if (sysv_reg != NULL) {
        struct micros_sysv_registry *reg = sysv_reg;

        memset(sysv_exec_saved, 0, sizeof(sysv_exec_saved));
        sysv_exec_detached_reg = false;
        sysv_spin_lock(&reg->lock);
        if (reg->magic == MICROS_SYSV_REG_MAGIC) {
            for (size_t i = 0; i < SYSV_ATTACH_MAX; ++i) {
                if (!sysv_attaches[i].in_use || sysv_attaches[i].addr == NULL) {
                    continue;
                }
                bool unlink_now = false;
                int32_t id = sysv_attaches[i].shmid;

                (void)micros_sysv_shm_detach_core(reg, id, &cred, &unlink_now);
                if (unlink_now) {
                    sysv_attaches[i].in_use = false;
                    sysv_attaches[i].addr = NULL;
                    sysv_format_obj_path("/.sysv_shm_", id, path);
                    (void)unlink(path);
                } else {
                    sysv_exec_saved[i].detached = true;
                    sysv_exec_saved[i].shmid = id;
                }
            }
            if (
                sysv_reg_remove_pid_and_prune_locked(reg, cred.pid) == 0U
                && reg->active_shm == 0U
                && reg->active_sem == 0U
                && reg->active_msg == 0U
            ) {
                reg->magic = 0U;
                (void)unlink(SYSV_REG_PATH);
                unlinked_reg = true;
            }
            sysv_exec_detached_reg = true;
            reg_to_sync = reg;
        }
        sysv_spin_unlock(&reg->lock);
    }
    sysv_spin_unlock(&sysv_local_lock);

    /* Flush live shared registry to VFS after unlock so sole-attacher exec preserves IPC state. */
    if (reg_to_sync != NULL && !unlinked_reg) {
        (void)msync(reg_to_sync, MICROS_SYSV_REG_BYTES, MS_SYNC);
    }
}

static void sysv_exec_failed_restore(void)
{
    int saved_err = errno;
    struct micros_sysv_registry *reg;

    sysv_spin_lock(&sysv_local_lock);
    if (!sysv_exec_detached_reg) {
        sysv_spin_unlock(&sysv_local_lock);
        errno = saved_err;
        return;
    }
    sysv_exec_detached_reg = false;
    sysv_spin_unlock(&sysv_local_lock);

    reg = sysv_acquire_reg_both_locked();
    if (reg != NULL) {
        sysv_reg_add_pid_locked(reg, (int32_t)getpid());
        for (size_t i = 0; i < SYSV_ATTACH_MAX; ++i) {
            if (sysv_exec_saved[i].detached) {
                struct micros_sysv_shm_entry *e =
                    micros_sysv_shm_find(reg, sysv_exec_saved[i].shmid);

                if (e != NULL) {
                    ++e->nattch;
                }
                sysv_exec_saved[i].detached = false;
            }
        }
        sysv_spin_unlock(&reg->lock);
        sysv_spin_unlock(&sysv_local_lock);
    }
    errno = saved_err;
}

static void sysv_exit_cleanup(void)
{
    struct micros_sysv_cred cred;
    char path[48];
    int32_t detach_ids[SYSV_ATTACH_MAX];
    size_t detach_count = 0U;
    struct micros_sysv_registry *reg_to_unmap = NULL;

    /* Snapshot and unmap attached SHM segments first so _exit/_Exit flushes dirty pages. */
    for (size_t i = 0; i < SYSV_ATTACH_MAX; ++i) {
        if (sysv_attaches[i].in_use) {
            void *addr = sysv_attaches[i].addr;
            size_t len = sysv_attaches[i].len;
            int32_t id = sysv_attaches[i].shmid;

            sysv_attaches[i].in_use = false;
            sysv_attaches[i].addr = NULL;
            if (addr != NULL) {
                (void)munmap(addr, len);
            }
            detach_ids[detach_count++] = id;
        }
    }
    if (sysv_reg == NULL) {
        return;
    }
    sysv_cred_now(&cred);
    reg_to_unmap = sysv_reg;
    sysv_spin_lock(&reg_to_unmap->lock);
    if (reg_to_unmap->magic == MICROS_SYSV_REG_MAGIC) {
        /* 1. Apply SEM_UNDO adjustments (honoring cross-process SETVAL/SETALL undo_gen). */
        for (size_t i = 0; i < SYSV_UNDO_MAX; ++i) {
            if (!sysv_undos[i].in_use) {
                continue;
            }
            struct micros_sysv_sem_entry *s =
                micros_sysv_sem_find(reg_to_unmap, sysv_undos[i].semid);

            if (s != NULL) {
                bool changed = false;

                for (uint32_t j = 0; j < s->nsems; ++j) {
                    int32_t adj = sysv_undos[i].adj[j];

                    if (adj != 0 && s->elems[j].undo_gen == sysv_undos[i].gen[j]) {
                        int32_t nv = s->elems[j].val + adj;

                        if (nv < 0) {
                            nv = 0;
                        } else if (nv > MICROS_SYSV_SEMVMX) {
                            nv = MICROS_SYSV_SEMVMX;
                        }
                        s->elems[j].val = nv;
                        s->elems[j].pid = cred.pid;
                        changed = true;
                    }
                }
                if (changed) {
                    s->otime = cred.now_sec;
                    __atomic_fetch_add(&s->wait_seq, 1U, __ATOMIC_RELEASE);
                    (void)micros_runtime_futex_wake(
                        &s->wait_seq, UINT32_MAX, MICROS_FUTEX_SHARED, NULL
                    );
                }
            }
            sysv_undos[i].in_use = false;
        }
        /* 2. Decrement shm_nattch for remaining attached segments. */
        for (size_t i = 0; i < detach_count; ++i) {
            bool unlink_now = false;
            int32_t id = detach_ids[i];

            (void)micros_sysv_shm_detach_core(reg_to_unmap, id, &cred, &unlink_now);
            if (unlink_now) {
                sysv_format_obj_path("/.sysv_shm_", id, path);
                (void)unlink(path);
            }
        }
        /* 3. Release registry attachment; unlink while still holding lock if idle & empty. */
        if (
            sysv_reg_remove_pid_and_prune_locked(reg_to_unmap, cred.pid) == 0U
            && reg_to_unmap->active_shm == 0U
            && reg_to_unmap->active_sem == 0U
            && reg_to_unmap->active_msg == 0U
        ) {
            reg_to_unmap->magic = 0U;
            (void)unlink(SYSV_REG_PATH);
        }
    }
    sysv_reg = NULL;
    sysv_reg_ino = 0U;
    sysv_spin_unlock(&reg_to_unmap->lock);
    (void)munmap(reg_to_unmap, MICROS_SYSV_REG_BYTES);
}

static void sysv_publish_atfork_hooks(void)
{
    if (__atomic_load_n(&micros_posix_sysv_atfork_prepare_hook, __ATOMIC_ACQUIRE) == NULL) {
        __atomic_store_n(&micros_posix_sysv_atfork_child_hook, sysv_atfork_child, __ATOMIC_RELEASE);
        __atomic_store_n(
            &micros_posix_sysv_atfork_parent_hook, sysv_atfork_parent, __ATOMIC_RELEASE
        );
        __atomic_store_n(
            &micros_posix_sysv_atfork_prepare_hook, sysv_atfork_prepare, __ATOMIC_RELEASE
        );
    }
}

static struct micros_sysv_registry *sysv_acquire_reg_both_locked(void)
{
    sysv_publish_atfork_hooks();
    for (int attempt = 0; attempt < 32; ++attempt) {
        sysv_spin_lock(&sysv_local_lock);
        if (sysv_reg != NULL) {
            struct micros_sysv_registry *r = sysv_reg;

            sysv_spin_lock(&r->lock);
            if (r->magic == MICROS_SYSV_REG_MAGIC) {
                return r;
            }
            sysv_spin_unlock(&r->lock);
            (void)munmap(r, MICROS_SYSV_REG_BYTES);
            sysv_reg = NULL;
            sysv_reg_ino = 0U;
        }
        {
            bool created = false;
            int fd = open(
                SYSV_REG_PATH, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0666
            );

            if (fd >= 0) {
                created = true;
                (void)fchmod(fd, 0666);
            } else if (errno == EEXIST) {
                fd = open(SYSV_REG_PATH, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
                if (fd < 0 && errno == ENOENT) {
                    sysv_spin_unlock(&sysv_local_lock);
                    (void)sched_yield();
                    continue;
                }
            }
            if (fd < 0) {
                sysv_spin_unlock(&sysv_local_lock);
                return NULL;
            }
            if (created) {
                if (ftruncate(fd, (off_t)MICROS_SYSV_REG_BYTES) != 0) {
                    (void)close(fd);
                    (void)unlink(SYSV_REG_PATH);
                    sysv_spin_unlock(&sysv_local_lock);
                    return NULL;
                }
            }
            struct stat st;

            if (fstat(fd, &st) != 0) {
                (void)close(fd);
                if (created) {
                    (void)unlink(SYSV_REG_PATH);
                }
                sysv_spin_unlock(&sysv_local_lock);
                return NULL;
            }
            if (!created) {
                for (
                    int tries = 0;
                    tries < 64 && st.st_size < (off_t)MICROS_SYSV_REG_BYTES;
                    ++tries
                ) {
                    (void)sched_yield();
                    if (fstat(fd, &st) != 0) {
                        st.st_size = 0;
                        break;
                    }
                }
                if (st.st_size < (off_t)MICROS_SYSV_REG_BYTES) {
                    (void)close(fd);
                    sysv_spin_unlock(&sysv_local_lock);
                    (void)sched_yield();
                    continue;
                }
            }
            void *mapped = mmap(
                NULL, MICROS_SYSV_REG_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0
            );
            (void)close(fd);
            if (mapped == MAP_FAILED) {
                if (created) {
                    (void)unlink(SYSV_REG_PATH);
                }
                sysv_spin_unlock(&sysv_local_lock);
                return NULL;
            }
            struct micros_sysv_registry *r = (struct micros_sysv_registry *)mapped;

            if (created) {
                micros_sysv_registry_init(r);
            } else {
                bool ready = false;

                for (int tries = 0; tries < 256; ++tries) {
                    if (__atomic_load_n(&r->ready, __ATOMIC_ACQUIRE) != 0U) {
                        ready = true;
                        break;
                    }
                    (void)sched_yield();
                }
                if (!ready) {
                    (void)munmap(r, MICROS_SYSV_REG_BYTES);
                    sysv_spin_unlock(&sysv_local_lock);
                    (void)sched_yield();
                    continue;
                }
            }
            sysv_spin_lock(&r->lock);
            struct stat live_st;

            if (
                r->magic != MICROS_SYSV_REG_MAGIC
                || stat(SYSV_REG_PATH, &live_st) != 0
                || live_st.st_ino != st.st_ino
            ) {
                sysv_spin_unlock(&r->lock);
                (void)munmap(r, MICROS_SYSV_REG_BYTES);
                sysv_spin_unlock(&sysv_local_lock);
                (void)sched_yield();
                continue;
            }
            sysv_reg_add_pid_locked(r, (int32_t)getpid());
            sysv_reg = r;
            sysv_reg_ino = (uint64_t)st.st_ino;
            __atomic_store_n(&micros_posix_sysv_exit_hook, sysv_exit_cleanup, __ATOMIC_RELEASE);
            __atomic_store_n(
                &micros_posix_sysv_exec_failed_hook, sysv_exec_failed_restore, __ATOMIC_RELEASE
            );
            __atomic_store_n(
                &micros_posix_sysv_pre_exec_hook, sysv_pre_exec_prepare, __ATOMIC_RELEASE
            );
            return r;
        }
    }
    return NULL;
}

static struct micros_sysv_registry *sysv_acquire_reg_locked(void)
{
    struct micros_sysv_registry *r = sysv_acquire_reg_both_locked();

    if (r != NULL) {
        sysv_spin_unlock(&sysv_local_lock);
    }
    return r;
}

static void sysv_clear_undo_for_semid_locked(int32_t semid, int semnum)
{
    for (size_t i = 0; i < SYSV_UNDO_MAX; ++i) {
        if (sysv_undos[i].in_use && sysv_undos[i].semid == semid) {
            if (semnum < 0) {
                memset(&sysv_undos[i], 0, sizeof(sysv_undos[i]));
            } else if (semnum < MICROS_SYSV_SEM_SET_MAX) {
                sysv_undos[i].adj[semnum] = 0;
            }
        }
    }
}

/* ==================== ftok ==================== */

key_t ftok(const char *path, int id)
{
    struct stat st;

    if (path == NULL || stat(path, &st) != 0) {
        if (path == NULL) {
            errno = EINVAL;
        }
        return (key_t)-1;
    }
    return (key_t)micros_sysv_ftok_key((uint64_t)st.st_dev, (uint64_t)st.st_ino, id);
}

/* ==================== SHM ==================== */

int shmget(key_t key, size_t size, int shmflg)
{
    struct micros_sysv_registry *reg;
    struct micros_sysv_cred cred;
    int32_t id = 0;
    bool created = false;
    int rc;

    sysv_cred_now(&cred);
    reg = sysv_acquire_reg_locked();
    if (reg == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    rc = micros_sysv_shmget_core(reg, (int32_t)key, size, shmflg, &cred, &id, &created);
    if (rc == 0 && created) {
        char path[48];
        int fd;

        sysv_format_obj_path("/.sysv_shm_", id, path);
        fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0666);
        if (fd >= 0) {
            (void)fchmod(fd, 0666);
        }
        if (fd < 0 || ftruncate(fd, (off_t)size) != 0) {
            int save = errno;
            bool ignored = false;

            if (fd >= 0) {
                (void)close(fd);
            }
            (void)unlink(path);
            (void)micros_sysv_shm_mark_rmid(reg, id, &cred, &ignored);
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(save != 0 ? save : ENOMEM);
        }
        (void)close(fd);
    }
    sysv_spin_unlock(&reg->lock);
    if (rc != 0) {
        return micros_posix_set_errno(rc);
    }
    return (int)id;
}

void *shmat(int shmid, const void *shmaddr, int shmflg)
{
    struct micros_sysv_registry *reg;
    struct micros_sysv_shm_entry *e;
    struct micros_sysv_cred cred;
    bool rdonly = (shmflg & SHM_RDONLY) != 0;
    uintptr_t req_addr = (uintptr_t)shmaddr;
    size_t segsz = 0U;
    char path[48];
    int fd;
    void *mapped;
    int aslot = -1;

    if (req_addr != 0U) {
        if ((shmflg & SHM_RND) != 0) {
            req_addr &= ~(uintptr_t)(SHMLBA - 1U);
            if (req_addr == 0U) {
                errno = EINVAL;
                return (void *)-1;
            }
        } else if ((req_addr % (uintptr_t)SHMLBA) != 0U) {
            errno = EINVAL;
            return (void *)-1;
        }
    }
    sysv_cred_now(&cred);
    reg = sysv_acquire_reg_both_locked();
    if (reg == NULL) {
        errno = ENOMEM;
        return (void *)-1;
    }
    e = micros_sysv_shm_find(reg, (int32_t)shmid);
    if (e == NULL) {
        sysv_spin_unlock(&reg->lock);
        sysv_spin_unlock(&sysv_local_lock);
        errno = EINVAL;
        return (void *)-1;
    }
    if (!micros_sysv_perm_check(&e->perm, &cred, rdonly ? 4U : 6U)) {
        sysv_spin_unlock(&reg->lock);
        sysv_spin_unlock(&sysv_local_lock);
        errno = EACCES;
        return (void *)-1;
    }
    /* Reserve local attachment slot BEFORE calling mmap (protects MAP_FIXED from clobber). */
    for (size_t i = 0; i < SYSV_ATTACH_MAX; ++i) {
        if (!sysv_attaches[i].in_use) {
            aslot = (int)i;
            break;
        }
    }
    if (aslot < 0) {
        sysv_spin_unlock(&reg->lock);
        sysv_spin_unlock(&sysv_local_lock);
        errno = EMFILE;
        return (void *)-1;
    }
    segsz = (size_t)e->segsz;
    sysv_attaches[aslot] = (struct sysv_shm_attach){
        .in_use = true,
        .shmid = (int32_t)shmid,
        .addr = NULL,
        .len = segsz,
    };
    ++e->nattch;
    e->lpid = cred.pid;
    e->atime = cred.now_sec;
    sysv_spin_unlock(&reg->lock);
    sysv_spin_unlock(&sysv_local_lock);

    sysv_format_obj_path("/.sysv_shm_", (int32_t)shmid, path);
    fd = open(path, (rdonly ? O_RDONLY : O_RDWR) | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        int save = errno;
        bool unlink_now = false;

        sysv_spin_lock(&sysv_local_lock);
        sysv_attaches[aslot].in_use = false;
        sysv_spin_lock(&reg->lock);
        (void)micros_sysv_shm_detach_core(reg, (int32_t)shmid, &cred, &unlink_now);
        sysv_spin_unlock(&reg->lock);
        sysv_spin_unlock(&sysv_local_lock);
        if (unlink_now) {
            (void)unlink(path);
        }
        errno = save;
        return (void *)-1;
    }
    mapped = mmap(
        (void *)req_addr,
        segsz,
        rdonly ? PROT_READ : (PROT_READ | PROT_WRITE),
        MAP_SHARED | (req_addr != 0U ? MAP_FIXED : 0),
        fd,
        0
    );
    (void)close(fd);
    if (mapped == MAP_FAILED) {
        int save = errno;
        bool unlink_now = false;

        sysv_spin_lock(&sysv_local_lock);
        sysv_attaches[aslot].in_use = false;
        sysv_spin_lock(&reg->lock);
        (void)micros_sysv_shm_detach_core(reg, (int32_t)shmid, &cred, &unlink_now);
        sysv_spin_unlock(&reg->lock);
        sysv_spin_unlock(&sysv_local_lock);
        if (unlink_now) {
            (void)unlink(path);
        }
        errno = save;
        return (void *)-1;
    }
    sysv_spin_lock(&sysv_local_lock);
    sysv_attaches[aslot].addr = mapped;
    sysv_spin_unlock(&sysv_local_lock);
    return mapped;
}

int shmdt(const void *shmaddr)
{
    int32_t shmid = 0;
    size_t len = 0U;
    bool found = false;
    struct micros_sysv_cred cred;
    struct micros_sysv_registry *reg;
    bool unlink_now = false;

    if (shmaddr == NULL) {
        return micros_posix_set_errno(EINVAL);
    }
    sysv_publish_atfork_hooks();
    sysv_spin_lock(&sysv_local_lock);
    for (size_t i = 0; i < SYSV_ATTACH_MAX; ++i) {
        if (sysv_attaches[i].in_use && sysv_attaches[i].addr == shmaddr) {
            shmid = sysv_attaches[i].shmid;
            len = sysv_attaches[i].len;
            sysv_attaches[i].in_use = false;
            sysv_attaches[i].addr = NULL;
            found = true;
            break;
        }
    }
    sysv_spin_unlock(&sysv_local_lock);
    if (!found) {
        return micros_posix_set_errno(EINVAL);
    }
    (void)munmap((void *)(uintptr_t)shmaddr, len);
    sysv_cred_now(&cred);
    reg = sysv_acquire_reg_locked();
    if (reg != NULL) {
        (void)micros_sysv_shm_detach_core(reg, shmid, &cred, &unlink_now);
        sysv_spin_unlock(&reg->lock);
        if (unlink_now) {
            char path[48];

            sysv_format_obj_path("/.sysv_shm_", shmid, path);
            (void)unlink(path);
        }
    }
    return 0;
}

int shmctl(int shmid, int cmd, struct shmid_ds *buf)
{
    struct micros_sysv_registry *reg;
    struct micros_sysv_shm_entry *e;
    struct micros_sysv_cred cred;

    sysv_cred_now(&cred);
    reg = sysv_acquire_reg_locked();
    if (reg == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    if (cmd == IPC_RMID) {
        bool unlink_now = false;
        int rc = micros_sysv_shm_mark_rmid(reg, (int32_t)shmid, &cred, &unlink_now);

        sysv_spin_unlock(&reg->lock);
        if (rc != 0) {
            return micros_posix_set_errno(rc);
        }
        if (unlink_now) {
            char path[48];

            sysv_format_obj_path("/.sysv_shm_", (int32_t)shmid, path);
            (void)unlink(path);
        }
        return 0;
    }
    e = micros_sysv_shm_find(reg, (int32_t)shmid);
    if (e == NULL) {
        sysv_spin_unlock(&reg->lock);
        return micros_posix_set_errno(EINVAL);
    }
    if (cmd == IPC_STAT) {
        if (buf == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_check(&e->perm, &cred, 4U)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EACCES);
        }
        memset(buf, 0, sizeof(*buf));
        sysv_copy_perm_out(&e->perm, &buf->shm_perm);
        buf->shm_segsz = (size_t)e->segsz;
        buf->shm_lpid = (pid_t)e->lpid;
        buf->shm_cpid = (pid_t)e->cpid;
        buf->shm_nattch = (shmatt_t)e->nattch;
        buf->shm_atime = (time_t)e->atime;
        buf->shm_dtime = (time_t)e->dtime;
        buf->shm_ctime = (time_t)e->ctime;
        sysv_spin_unlock(&reg->lock);
        return 0;
    }
    if (cmd == IPC_SET) {
        if (buf == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_is_owner_or_root(&e->perm, &cred)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EPERM);
        }
        e->perm.uid = (uint32_t)buf->shm_perm.uid;
        e->perm.gid = (uint32_t)buf->shm_perm.gid;
        e->perm.mode = (uint32_t)(buf->shm_perm.mode & 0777U);
        e->ctime = cred.now_sec;
        sysv_spin_unlock(&reg->lock);
        return 0;
    }
    sysv_spin_unlock(&reg->lock);
    return micros_posix_set_errno(EINVAL);
}

/* ==================== SEM ==================== */

int semget(key_t key, int nsems, int semflg)
{
    struct micros_sysv_registry *reg;
    struct micros_sysv_cred cred;
    int32_t id = 0;
    int rc;

    sysv_cred_now(&cred);
    reg = sysv_acquire_reg_locked();
    if (reg == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    rc = micros_sysv_semget_core(reg, (int32_t)key, nsems, semflg, &cred, &id);
    sysv_spin_unlock(&reg->lock);
    if (rc != 0) {
        return micros_posix_set_errno(rc);
    }
    return (int)id;
}

static int sysv_prepare_undo_slot_locked(
    struct micros_sysv_registry *reg,
    struct micros_sysv_sem_entry *e,
    int32_t semid,
    int32_t existing_out[MICROS_SYSV_SEM_SET_MAX]
)
{
    int slot = -1;

    memset(existing_out, 0, sizeof(int32_t) * MICROS_SYSV_SEM_SET_MAX);
    for (size_t i = 0; i < SYSV_UNDO_MAX; ++i) {
        if (sysv_undos[i].in_use && sysv_undos[i].semid == semid) {
            slot = (int)i;
            break;
        }
        if (!sysv_undos[i].in_use && slot < 0) {
            slot = (int)i;
        }
    }
    if (slot < 0) {
        /* Prune entries belonging to semaphore sets removed by any process. */
        for (size_t i = 0; i < SYSV_UNDO_MAX; ++i) {
            if (sysv_undos[i].in_use && micros_sysv_sem_find(reg, sysv_undos[i].semid) == NULL) {
                memset(&sysv_undos[i], 0, sizeof(sysv_undos[i]));
                if (slot < 0) {
                    slot = (int)i;
                }
            }
        }
    }
    if (slot < 0) {
        return -1;
    }
    if (sysv_undos[slot].in_use && sysv_undos[slot].semid == semid) {
        for (uint32_t j = 0; j < e->nsems; ++j) {
            if (sysv_undos[slot].gen[j] != e->elems[j].undo_gen) {
                sysv_undos[slot].adj[j] = 0;
                sysv_undos[slot].gen[j] = e->elems[j].undo_gen;
            }
            existing_out[j] = sysv_undos[slot].adj[j];
        }
    }
    return slot;
}

int semop(int semid, struct sembuf *sops, size_t nsops)
{
    struct micros_sysv_semop_spec specs[MICROS_SYSV_SEM_SET_MAX * 2U];
    int32_t existing_undo[MICROS_SYSV_SEM_SET_MAX];
    int32_t undo_deltas[MICROS_SYSV_SEM_SET_MAX];
    struct micros_sysv_registry *reg;
    struct micros_sysv_cred cred;
    sig_atomic_t sig_epoch;
    bool has_undo = false;
    bool waited = false;

    if (nsops == 0U) {
        return 0;
    }
    if (sops == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    if (nsops > MICROS_SYSV_SEM_SET_MAX * 2U) {
        return micros_posix_set_errno(E2BIG);
    }
    for (size_t i = 0; i < nsops; ++i) {
        specs[i] = (struct micros_sysv_semop_spec){
            .sem_num = sops[i].sem_num,
            .sem_op = sops[i].sem_op,
            .sem_flg = sops[i].sem_flg,
        };
        if ((sops[i].sem_flg & SEM_UNDO) != 0 && sops[i].sem_op != 0) {
            has_undo = true;
        }
    }
    sig_epoch = micros_posix_signal_epoch;
    for (;;) {
        struct micros_sysv_sem_entry *e;
        struct micros_sysv_semop_block blk;
        bool woke = false;
        int uslot = -1;
        int rc;

        sysv_cred_now(&cred);
        reg = sysv_acquire_reg_both_locked();
        if (reg == NULL) {
            return micros_posix_set_errno(ENOMEM);
        }
        e = micros_sysv_sem_find(reg, (int32_t)semid);
        if (e == NULL) {
            sysv_spin_unlock(&reg->lock);
            sysv_spin_unlock(&sysv_local_lock);
            return micros_posix_set_errno(waited ? EIDRM : EINVAL);
        }
        if (has_undo) {
            uslot = sysv_prepare_undo_slot_locked(reg, e, (int32_t)semid, existing_undo);
            if (uslot < 0) {
                sysv_spin_unlock(&reg->lock);
                sysv_spin_unlock(&sysv_local_lock);
                return micros_posix_set_errno(ENOSPC);
            }
        }
        rc = micros_sysv_semop_try(
            reg,
            (int32_t)semid,
            specs,
            nsops,
            &cred,
            has_undo ? existing_undo : NULL,
            undo_deltas,
            &blk,
            &woke
        );
        if (rc == 0) {
            const uint32_t *wptr = woke ? &e->wait_seq : NULL;

            if (has_undo && uslot >= 0) {
                if (!sysv_undos[uslot].in_use) {
                    memset(&sysv_undos[uslot], 0, sizeof(sysv_undos[uslot]));
                    sysv_undos[uslot].in_use = true;
                    sysv_undos[uslot].semid = (int32_t)semid;
                }
                for (uint32_t j = 0; j < e->nsems; ++j) {
                    sysv_undos[uslot].adj[j] = existing_undo[j] + undo_deltas[j];
                    sysv_undos[uslot].gen[j] = e->elems[j].undo_gen;
                }
            }
            sysv_spin_unlock(&reg->lock);
            sysv_spin_unlock(&sysv_local_lock);
            if (wptr != NULL) {
                (void)micros_runtime_futex_wake(wptr, UINT32_MAX, MICROS_FUTEX_SHARED, NULL);
            }
            return 0;
        }
        sysv_spin_unlock(&sysv_local_lock);
        if (rc != MICROS_POSIX_EAGAIN) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(rc);
        }
        if (blk.nowait) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EAGAIN);
        }
        {
            uint16_t wait_idx = blk.sem_num;
            bool wait_zero = blk.is_zero;
            uint32_t observed = __atomic_load_n(&e->wait_seq, __ATOMIC_ACQUIRE);

            if (wait_zero) {
                ++e->elems[wait_idx].zcnt;
            } else {
                ++e->elems[wait_idx].ncnt;
            }
            sysv_spin_unlock(&reg->lock);

            micros_runtime_result_t fw = micros_runtime_futex_wait(
                &e->wait_seq, observed, SYSV_WAIT_SLICE_NS, MICROS_FUTEX_SHARED
            );
            waited = true;
            sysv_deliver_pending_signals();

            sysv_spin_lock(&reg->lock);
            bool removed = (e->id != (int32_t)semid || e->removed != 0U || !e->in_use);

            if (!removed) {
                if (wait_zero && e->elems[wait_idx].zcnt > 0U) {
                    --e->elems[wait_idx].zcnt;
                } else if (!wait_zero && e->elems[wait_idx].ncnt > 0U) {
                    --e->elems[wait_idx].ncnt;
                }
            }
            sysv_spin_unlock(&reg->lock);

            if (removed) {
                return micros_posix_set_errno(EIDRM);
            }
            if (fw == MICROS_SYSCALL_ABI_INTERRUPTED || micros_posix_signal_epoch != sig_epoch) {
                return micros_posix_set_errno(EINTR);
            }
        }
    }
}

int semctl(int semid, int semnum, int cmd, ...)
{
    struct micros_sysv_registry *reg;
    struct micros_sysv_sem_entry *e;
    struct micros_sysv_cred cred;
    bool hold_local = (cmd == IPC_RMID || cmd == SETVAL || cmd == SETALL);
    va_list ap;

    sysv_cred_now(&cred);
    reg = hold_local ? sysv_acquire_reg_both_locked() : sysv_acquire_reg_locked();
    if (reg == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    if (cmd == IPC_RMID) {
        uint32_t slot = (uint32_t)semid & 0xffU;
        int rc = micros_sysv_sem_mark_rmid(reg, (int32_t)semid, &cred);
        const uint32_t *wptr = (rc == 0 && slot < MICROS_SYSV_SEM_MAX)
            ? &reg->sem[slot].wait_seq : NULL;

        if (rc == 0) {
            sysv_clear_undo_for_semid_locked((int32_t)semid, -1);
        }
        sysv_spin_unlock(&reg->lock);
        sysv_spin_unlock(&sysv_local_lock);
        if (rc != 0) {
            return micros_posix_set_errno(rc);
        }
        if (wptr != NULL) {
            (void)micros_runtime_futex_wake(wptr, UINT32_MAX, MICROS_FUTEX_SHARED, NULL);
        }
        return 0;
    }
    e = micros_sysv_sem_find(reg, (int32_t)semid);
    if (e == NULL) {
        sysv_spin_unlock(&reg->lock);
        if (hold_local) {
            sysv_spin_unlock(&sysv_local_lock);
        }
        return micros_posix_set_errno(EINVAL);
    }
    switch (cmd) {
    case IPC_STAT: {
        union sysv_semun arg;

        va_start(ap, cmd);
        arg = va_arg(ap, union sysv_semun);
        va_end(ap);
        if (arg.buf == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_check(&e->perm, &cred, 4U)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EACCES);
        }
        memset(arg.buf, 0, sizeof(*arg.buf));
        sysv_copy_perm_out(&e->perm, &arg.buf->sem_perm);
        arg.buf->sem_nsems = (unsigned short)e->nsems;
        arg.buf->sem_otime = (time_t)e->otime;
        arg.buf->sem_ctime = (time_t)e->ctime;
        sysv_spin_unlock(&reg->lock);
        return 0;
    }
    case IPC_SET: {
        union sysv_semun arg;

        va_start(ap, cmd);
        arg = va_arg(ap, union sysv_semun);
        va_end(ap);
        if (arg.buf == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_is_owner_or_root(&e->perm, &cred)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EPERM);
        }
        e->perm.uid = (uint32_t)arg.buf->sem_perm.uid;
        e->perm.gid = (uint32_t)arg.buf->sem_perm.gid;
        e->perm.mode = (uint32_t)(arg.buf->sem_perm.mode & 0777U);
        e->ctime = cred.now_sec;
        sysv_spin_unlock(&reg->lock);
        return 0;
    }
    case GETVAL:
    case GETPID:
    case GETNCNT:
    case GETZCNT: {
        int res;

        if (semnum < 0 || (uint32_t)semnum >= e->nsems) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EINVAL);
        }
        if (!micros_sysv_perm_check(&e->perm, &cred, 4U)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EACCES);
        }
        if (cmd == GETVAL) {
            res = (int)e->elems[semnum].val;
        } else if (cmd == GETPID) {
            res = (int)e->elems[semnum].pid;
        } else if (cmd == GETNCNT) {
            res = (int)e->elems[semnum].ncnt;
        } else {
            res = (int)e->elems[semnum].zcnt;
        }
        sysv_spin_unlock(&reg->lock);
        return res;
    }
    case SETVAL: {
        union sysv_semun arg;

        va_start(ap, cmd);
        arg = va_arg(ap, union sysv_semun);
        va_end(ap);
        if (semnum < 0 || (uint32_t)semnum >= e->nsems) {
            sysv_spin_unlock(&reg->lock);
            sysv_spin_unlock(&sysv_local_lock);
            return micros_posix_set_errno(EINVAL);
        }
        if (arg.val < 0 || arg.val > MICROS_SYSV_SEMVMX) {
            sysv_spin_unlock(&reg->lock);
            sysv_spin_unlock(&sysv_local_lock);
            return micros_posix_set_errno(ERANGE);
        }
        if (!micros_sysv_perm_check(&e->perm, &cred, 2U)) {
            sysv_spin_unlock(&reg->lock);
            sysv_spin_unlock(&sysv_local_lock);
            return micros_posix_set_errno(EACCES);
        }
        e->elems[semnum].val = (int32_t)arg.val;
        e->elems[semnum].pid = cred.pid;
        ++e->elems[semnum].undo_gen;
        e->ctime = cred.now_sec;
        __atomic_fetch_add(&e->wait_seq, 1U, __ATOMIC_RELEASE);
        const uint32_t *wptr = &e->wait_seq;
        sysv_clear_undo_for_semid_locked((int32_t)semid, semnum);
        sysv_spin_unlock(&reg->lock);
        sysv_spin_unlock(&sysv_local_lock);
        (void)micros_runtime_futex_wake(wptr, UINT32_MAX, MICROS_FUTEX_SHARED, NULL);
        return 0;
    }
    case GETALL: {
        union sysv_semun arg;

        va_start(ap, cmd);
        arg = va_arg(ap, union sysv_semun);
        va_end(ap);
        if (arg.array == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_check(&e->perm, &cred, 4U)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EACCES);
        }
        for (uint32_t j = 0; j < e->nsems; ++j) {
            arg.array[j] = (unsigned short)e->elems[j].val;
        }
        sysv_spin_unlock(&reg->lock);
        return 0;
    }
    case SETALL: {
        union sysv_semun arg;

        va_start(ap, cmd);
        arg = va_arg(ap, union sysv_semun);
        va_end(ap);
        if (arg.array == NULL) {
            sysv_spin_unlock(&reg->lock);
            sysv_spin_unlock(&sysv_local_lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_check(&e->perm, &cred, 2U)) {
            sysv_spin_unlock(&reg->lock);
            sysv_spin_unlock(&sysv_local_lock);
            return micros_posix_set_errno(EACCES);
        }
        for (uint32_t j = 0; j < e->nsems; ++j) {
            if (arg.array[j] > MICROS_SYSV_SEMVMX) {
                sysv_spin_unlock(&reg->lock);
                sysv_spin_unlock(&sysv_local_lock);
                return micros_posix_set_errno(ERANGE);
            }
        }
        for (uint32_t j = 0; j < e->nsems; ++j) {
            e->elems[j].val = (int32_t)arg.array[j];
            e->elems[j].pid = cred.pid;
            ++e->elems[j].undo_gen;
        }
        e->ctime = cred.now_sec;
        __atomic_fetch_add(&e->wait_seq, 1U, __ATOMIC_RELEASE);
        const uint32_t *wptr = &e->wait_seq;
        sysv_clear_undo_for_semid_locked((int32_t)semid, -1);
        sysv_spin_unlock(&reg->lock);
        sysv_spin_unlock(&sysv_local_lock);
        (void)micros_runtime_futex_wake(wptr, UINT32_MAX, MICROS_FUTEX_SHARED, NULL);
        return 0;
    }
    default:
        sysv_spin_unlock(&reg->lock);
        return micros_posix_set_errno(EINVAL);
    }
}

/* ==================== MSG ==================== */

static struct micros_sysv_msg_ring *sysv_map_msg_ring(int32_t msqid, bool create)
{
    char path[48];
    int fd;
    void *mapped;

    sysv_format_obj_path("/.sysv_msg_", msqid, path);
    fd = open(
        path,
        create ? (O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW)
               : (O_RDWR | O_CLOEXEC | O_NOFOLLOW),
        0666
    );
    if (fd < 0) {
        return NULL;
    }
    if (create) {
        (void)fchmod(fd, 0666);
        if (ftruncate(fd, (off_t)MICROS_SYSV_MSG_RING_BYTES) != 0) {
            (void)close(fd);
            (void)unlink(path);
            return NULL;
        }
    }
    mapped = mmap(
        NULL, MICROS_SYSV_MSG_RING_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0
    );
    (void)close(fd);
    if (mapped == MAP_FAILED) {
        if (create) {
            (void)unlink(path);
        }
        return NULL;
    }
    if (create) {
        micros_sysv_msg_ring_init((struct micros_sysv_msg_ring *)mapped);
    }
    return (struct micros_sysv_msg_ring *)mapped;
}

int msgget(key_t key, int msgflg)
{
    struct micros_sysv_registry *reg;
    struct micros_sysv_cred cred;
    int32_t id = 0;
    bool created = false;
    int rc;

    sysv_cred_now(&cred);
    reg = sysv_acquire_reg_locked();
    if (reg == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    rc = micros_sysv_msgget_core(reg, (int32_t)key, msgflg, &cred, &id, &created);
    if (rc == 0 && created) {
        struct micros_sysv_msg_ring *ring = sysv_map_msg_ring(id, true);

        if (ring == NULL) {
            (void)micros_sysv_msg_mark_rmid(reg, id, &cred);
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(ENOMEM);
        }
        (void)munmap(ring, MICROS_SYSV_MSG_RING_BYTES);
    }
    sysv_spin_unlock(&reg->lock);
    if (rc != 0) {
        return micros_posix_set_errno(rc);
    }
    return (int)id;
}

int msgsnd(int msqid, const void *msgp, size_t msgsz, int msgflg)
{
    long mtype = 0;
    const void *payload;
    struct micros_sysv_registry *reg;
    struct micros_sysv_cred cred;
    struct micros_sysv_msg_ring *ring;
    sig_atomic_t sig_epoch;
    bool waited = false;

    if (msgp == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    memcpy(&mtype, msgp, sizeof(mtype));
    if (mtype <= 0 || msgsz > MICROS_SYSV_MSG_MAX_BYTES) {
        return micros_posix_set_errno(EINVAL);
    }
    payload = (const uint8_t *)msgp + sizeof(long);
    sig_epoch = micros_posix_signal_epoch;
    for (;;) {
        int rc;

        sysv_cred_now(&cred);
        reg = sysv_acquire_reg_locked();
        if (reg == NULL) {
            return micros_posix_set_errno(ENOMEM);
        }
        struct micros_sysv_msg_entry *e = micros_sysv_msg_find(reg, (int32_t)msqid);

        if (e == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(waited ? EIDRM : EINVAL);
        }
        ring = sysv_map_msg_ring((int32_t)msqid, false);
        if (ring == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EIDRM);
        }
        rc = micros_sysv_msgsnd_try(reg, ring, (int32_t)msqid, (int64_t)mtype, payload, msgsz, &cred);
        (void)munmap(ring, MICROS_SYSV_MSG_RING_BYTES);
        if (rc == 0) {
            const uint32_t *wptr = &e->wait_seq;

            sysv_spin_unlock(&reg->lock);
            (void)micros_runtime_futex_wake(wptr, UINT32_MAX, MICROS_FUTEX_SHARED, NULL);
            return 0;
        }
        if (rc != MICROS_POSIX_EAGAIN || (msgflg & IPC_NOWAIT) != 0) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(rc);
        }
        uint32_t observed = __atomic_load_n(&e->wait_seq, __ATOMIC_ACQUIRE);

        sysv_spin_unlock(&reg->lock);
        micros_runtime_result_t fw = micros_runtime_futex_wait(
            &e->wait_seq, observed, SYSV_WAIT_SLICE_NS, MICROS_FUTEX_SHARED
        );
        waited = true;
        sysv_deliver_pending_signals();

        sysv_spin_lock(&reg->lock);
        bool removed = (e->id != (int32_t)msqid || e->removed != 0U || !e->in_use);
        sysv_spin_unlock(&reg->lock);
        if (removed) {
            return micros_posix_set_errno(EIDRM);
        }
        if (fw == MICROS_SYSCALL_ABI_INTERRUPTED || micros_posix_signal_epoch != sig_epoch) {
            return micros_posix_set_errno(EINTR);
        }
    }
}

ssize_t msgrcv(int msqid, void *msgp, size_t msgsz, long msgtyp, int msgflg)
{
    void *payload_out;
    struct micros_sysv_registry *reg;
    struct micros_sysv_cred cred;
    struct micros_sysv_msg_ring *ring;
    sig_atomic_t sig_epoch;
    bool waited = false;

    if (msgp == NULL) {
        return micros_posix_set_errno(EFAULT);
    }
    payload_out = (uint8_t *)msgp + sizeof(long);
    sig_epoch = micros_posix_signal_epoch;
    for (;;) {
        int64_t out_type = 0;
        size_t out_len = 0U;
        int rc;

        sysv_cred_now(&cred);
        reg = sysv_acquire_reg_locked();
        if (reg == NULL) {
            return micros_posix_set_errno(ENOMEM);
        }
        struct micros_sysv_msg_entry *e = micros_sysv_msg_find(reg, (int32_t)msqid);

        if (e == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(waited ? EIDRM : EINVAL);
        }
        ring = sysv_map_msg_ring((int32_t)msqid, false);
        if (ring == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EIDRM);
        }
        rc = micros_sysv_msgrcv_try(
            reg, ring, (int32_t)msqid, (int64_t)msgtyp, msgflg,
            payload_out, msgsz, &cred, &out_type, &out_len
        );
        (void)munmap(ring, MICROS_SYSV_MSG_RING_BYTES);
        if (rc == 0) {
            long mt = (long)out_type;
            const uint32_t *wptr = &e->wait_seq;

            memcpy(msgp, &mt, sizeof(mt));
            sysv_spin_unlock(&reg->lock);
            (void)micros_runtime_futex_wake(wptr, UINT32_MAX, MICROS_FUTEX_SHARED, NULL);
            return (ssize_t)out_len;
        }
        if (rc != MICROS_POSIX_ENOMSG || (msgflg & IPC_NOWAIT) != 0) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(rc);
        }
        uint32_t observed = __atomic_load_n(&e->wait_seq, __ATOMIC_ACQUIRE);

        sysv_spin_unlock(&reg->lock);
        micros_runtime_result_t fw = micros_runtime_futex_wait(
            &e->wait_seq, observed, SYSV_WAIT_SLICE_NS, MICROS_FUTEX_SHARED
        );
        waited = true;
        sysv_deliver_pending_signals();

        sysv_spin_lock(&reg->lock);
        bool removed = (e->id != (int32_t)msqid || e->removed != 0U || !e->in_use);
        sysv_spin_unlock(&reg->lock);
        if (removed) {
            return micros_posix_set_errno(EIDRM);
        }
        if (fw == MICROS_SYSCALL_ABI_INTERRUPTED || micros_posix_signal_epoch != sig_epoch) {
            return micros_posix_set_errno(EINTR);
        }
    }
}

int msgctl(int msqid, int cmd, struct msqid_ds *buf)
{
    struct micros_sysv_registry *reg;
    struct micros_sysv_msg_entry *e;
    struct micros_sysv_cred cred;

    sysv_cred_now(&cred);
    reg = sysv_acquire_reg_locked();
    if (reg == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    if (cmd == IPC_RMID) {
        uint32_t slot = (uint32_t)msqid & 0xffU;
        int rc = micros_sysv_msg_mark_rmid(reg, (int32_t)msqid, &cred);
        const uint32_t *wptr = (rc == 0 && slot < MICROS_SYSV_MSG_MAX)
            ? &reg->msg[slot].wait_seq : NULL;

        sysv_spin_unlock(&reg->lock);
        if (rc != 0) {
            return micros_posix_set_errno(rc);
        }
        {
            char path[48];

            sysv_format_obj_path("/.sysv_msg_", (int32_t)msqid, path);
            (void)unlink(path);
        }
        if (wptr != NULL) {
            (void)micros_runtime_futex_wake(wptr, UINT32_MAX, MICROS_FUTEX_SHARED, NULL);
        }
        return 0;
    }
    e = micros_sysv_msg_find(reg, (int32_t)msqid);
    if (e == NULL) {
        sysv_spin_unlock(&reg->lock);
        return micros_posix_set_errno(EINVAL);
    }
    if (cmd == IPC_STAT) {
        if (buf == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_check(&e->perm, &cred, 4U)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EACCES);
        }
        memset(buf, 0, sizeof(*buf));
        sysv_copy_perm_out(&e->perm, &buf->msg_perm);
        buf->msg_qnum = (msgqnum_t)e->qnum;
        buf->msg_qbytes = (msglen_t)e->qbytes;
        buf->msg_lspid = (pid_t)e->lspid;
        buf->msg_lrpid = (pid_t)e->lrpid;
        buf->msg_stime = (time_t)e->stime;
        buf->msg_rtime = (time_t)e->rtime;
        buf->msg_ctime = (time_t)e->ctime;
        sysv_spin_unlock(&reg->lock);
        return 0;
    }
    if (cmd == IPC_SET) {
        if (buf == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_is_owner_or_root(&e->perm, &cred)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EPERM);
        }
        if (buf->msg_qbytes > MICROS_SYSV_MSG_DEFAULT_QBYTES
            || (buf->msg_qbytes > e->qbytes && cred.euid != 0U)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EPERM);
        }
        e->perm.uid = (uint32_t)buf->msg_perm.uid;
        e->perm.gid = (uint32_t)buf->msg_perm.gid;
        e->perm.mode = (uint32_t)(buf->msg_perm.mode & 0777U);
        e->qbytes = (uint32_t)buf->msg_qbytes;
        e->ctime = cred.now_sec;
        sysv_spin_unlock(&reg->lock);
        return 0;
    }
    sysv_spin_unlock(&reg->lock);
    return micros_posix_set_errno(EINVAL);
}

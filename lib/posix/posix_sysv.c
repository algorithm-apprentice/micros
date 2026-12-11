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

struct sysv_shm_attach {
    bool in_use;
    int32_t shmid;
    void *addr;
    size_t len;
};

struct sysv_sem_undo_rec {
    bool in_use;
    int32_t semid;
    int32_t adj[MICROS_SYSV_SEM_SET_MAX];
};

static struct micros_sysv_registry *sysv_reg;
static uint64_t sysv_reg_ino;
static uint32_t sysv_local_lock;
static struct sysv_shm_attach sysv_attaches[SYSV_ATTACH_MAX];
static struct sysv_sem_undo_rec sysv_undos[SYSV_UNDO_MAX];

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

static void sysv_reg_add_pid_locked(struct micros_sysv_registry *r, int32_t pid)
{
    for (size_t i = 0; i < MICROS_SYSV_PROC_MAX; ++i) {
        if (r->attached_pids[i] == pid) {
            return;
        }
    }
    for (size_t i = 0; i < MICROS_SYSV_PROC_MAX; ++i) {
        if (r->attached_pids[i] == 0) {
            r->attached_pids[i] = pid;
            ++r->attached_procs;
            return;
        }
    }
    ++r->attached_procs;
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

static void sysv_atfork_child(void)
{
    __atomic_store_n(&sysv_local_lock, 0U, __ATOMIC_RELAXED);
    memset(sysv_undos, 0, sizeof(sysv_undos));
    if (sysv_reg != NULL) {
        sysv_spin_lock(&sysv_reg->lock);
        if (sysv_reg->magic == MICROS_SYSV_REG_MAGIC) {
            sysv_reg_add_pid_locked(sysv_reg, (int32_t)getpid());
            for (size_t i = 0; i < SYSV_ATTACH_MAX; ++i) {
                if (sysv_attaches[i].in_use) {
                    struct micros_sysv_shm_entry *e =
                        micros_sysv_shm_find(sysv_reg, sysv_attaches[i].shmid);
                    if (e != NULL) {
                        ++e->nattch;
                    }
                }
            }
        }
        sysv_spin_unlock(&sysv_reg->lock);
    }
}

static void sysv_exit_cleanup(void)
{
    struct micros_sysv_cred cred;
    char path[48];
    bool unlink_reg = false;
    struct micros_sysv_registry *reg_to_unmap = NULL;

    if (sysv_reg == NULL) {
        return;
    }
    sysv_cred_now(&cred);
    sysv_spin_lock(&sysv_reg->lock);
    if (sysv_reg->magic == MICROS_SYSV_REG_MAGIC) {
        /* 1. Apply SEM_UNDO adjustments and wake any blocked waiters. */
        for (size_t i = 0; i < SYSV_UNDO_MAX; ++i) {
            if (!sysv_undos[i].in_use) {
                continue;
            }
            struct micros_sysv_sem_entry *s =
                micros_sysv_sem_find(sysv_reg, sysv_undos[i].semid);

            if (s != NULL) {
                bool changed = false;

                for (uint32_t j = 0; j < s->nsems; ++j) {
                    int32_t adj = sysv_undos[i].adj[j];

                    if (adj != 0) {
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
        for (size_t i = 0; i < SYSV_ATTACH_MAX; ++i) {
            if (!sysv_attaches[i].in_use) {
                continue;
            }
            bool unlink_now = false;
            int32_t id = sysv_attaches[i].shmid;

            (void)micros_sysv_shm_detach_core(sysv_reg, id, &cred, &unlink_now);
            sysv_attaches[i].in_use = false;
            if (unlink_now) {
                sysv_format_obj_path("/.sysv_shm_", id, path);
                (void)unlink(path);
            }
        }
        /* 3. Release registry attachment; unlink backing file if completely idle & empty. */
        if (
            sysv_reg_remove_pid_and_prune_locked(sysv_reg, cred.pid) == 0U
            && sysv_reg->active_shm == 0U
            && sysv_reg->active_sem == 0U
            && sysv_reg->active_msg == 0U
        ) {
            sysv_reg->magic = 0U;
            unlink_reg = true;
        }
    }
    sysv_spin_unlock(&sysv_reg->lock);
    reg_to_unmap = sysv_reg;
    sysv_reg = NULL;
    sysv_reg_ino = 0U;
    if (unlink_reg) {
        (void)unlink(SYSV_REG_PATH);
    }
    (void)munmap(reg_to_unmap, MICROS_SYSV_REG_BYTES);
}

static struct micros_sysv_registry *sysv_acquire_reg_locked(void)
{
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (sysv_reg != NULL) {
            sysv_spin_lock(&sysv_reg->lock);
            if (sysv_reg->magic == MICROS_SYSV_REG_MAGIC) {
                return sysv_reg;
            }
            sysv_spin_unlock(&sysv_reg->lock);
            (void)munmap(sysv_reg, MICROS_SYSV_REG_BYTES);
            sysv_reg = NULL;
            sysv_reg_ino = 0U;
        }
        sysv_spin_lock(&sysv_local_lock);
        if (sysv_reg == NULL) {
            bool created = false;
            int fd = open(
                SYSV_REG_PATH, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0666
            );

            if (fd >= 0) {
                created = true;
            } else if (errno == EEXIST) {
                fd = open(SYSV_REG_PATH, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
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
                sysv_spin_unlock(&sysv_local_lock);
                return NULL;
            }
            if (!created) {
                for (int tries = 0; tries < 64 && st.st_size < (off_t)MICROS_SYSV_REG_BYTES; ++tries) {
                    (void)sched_yield();
                    if (fstat(fd, &st) != 0) {
                        break;
                    }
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
                for (int tries = 0; tries < 256; ++tries) {
                    if (__atomic_load_n(&r->ready, __ATOMIC_ACQUIRE) != 0U) {
                        break;
                    }
                    (void)sched_yield();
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
                continue;
            }
            sysv_reg_add_pid_locked(r, (int32_t)getpid());
            sysv_reg = r;
            sysv_reg_ino = (uint64_t)st.st_ino;
            micros_posix_sysv_exit_hook = sysv_exit_cleanup;
            micros_posix_sysv_atfork_child_hook = sysv_atfork_child;
            sysv_spin_unlock(&sysv_local_lock);
            return r;
        }
        sysv_spin_unlock(&sysv_local_lock);
    }
    return NULL;
}

static void sysv_record_undo(int32_t semid, const int32_t deltas[MICROS_SYSV_SEM_SET_MAX])
{
    bool any = false;

    for (uint32_t j = 0; j < MICROS_SYSV_SEM_SET_MAX; ++j) {
        if (deltas[j] != 0) {
            any = true;
            break;
        }
    }
    if (!any) {
        return;
    }
    sysv_spin_lock(&sysv_local_lock);
    int slot = -1;

    for (size_t i = 0; i < SYSV_UNDO_MAX; ++i) {
        if (sysv_undos[i].in_use && sysv_undos[i].semid == semid) {
            slot = (int)i;
            break;
        }
        if (!sysv_undos[i].in_use && slot < 0) {
            slot = (int)i;
        }
    }
    if (slot >= 0) {
        if (!sysv_undos[slot].in_use) {
            memset(&sysv_undos[slot], 0, sizeof(sysv_undos[slot]));
            sysv_undos[slot].in_use = true;
            sysv_undos[slot].semid = semid;
        }
        for (uint32_t j = 0; j < MICROS_SYSV_SEM_SET_MAX; ++j) {
            sysv_undos[slot].adj[j] += deltas[j];
        }
    }
    sysv_spin_unlock(&sysv_local_lock);
}

static void sysv_clear_undo_for_semid(int32_t semid, int semnum)
{
    sysv_spin_lock(&sysv_local_lock);
    for (size_t i = 0; i < SYSV_UNDO_MAX; ++i) {
        if (sysv_undos[i].in_use && sysv_undos[i].semid == semid) {
            if (semnum < 0) {
                memset(&sysv_undos[i], 0, sizeof(sysv_undos[i]));
            } else if (semnum < MICROS_SYSV_SEM_SET_MAX) {
                sysv_undos[i].adj[semnum] = 0;
            }
        }
    }
    sysv_spin_unlock(&sysv_local_lock);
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
        if (fd < 0 || ftruncate(fd, (off_t)size) != 0) {
            int save = fd < 0 ? errno : errno;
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
        } else if ((req_addr % (uintptr_t)SHMLBA) != 0U) {
            errno = EINVAL;
            return (void *)-1;
        }
    }
    sysv_cred_now(&cred);
    reg = sysv_acquire_reg_locked();
    if (reg == NULL) {
        errno = ENOMEM;
        return (void *)-1;
    }
    e = micros_sysv_shm_find(reg, (int32_t)shmid);
    if (e == NULL) {
        sysv_spin_unlock(&reg->lock);
        errno = EINVAL;
        return (void *)-1;
    }
    if (!micros_sysv_perm_check(&e->perm, &cred, rdonly ? 4U : 6U)) {
        sysv_spin_unlock(&reg->lock);
        errno = EACCES;
        return (void *)-1;
    }
    segsz = (size_t)e->segsz;
    ++e->nattch;
    e->lpid = cred.pid;
    e->atime = cred.now_sec;
    sysv_spin_unlock(&reg->lock);

    sysv_format_obj_path("/.sysv_shm_", (int32_t)shmid, path);
    fd = open(path, (rdonly ? O_RDONLY : O_RDWR) | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        int save = errno;
        bool unlink_now = false;

        sysv_spin_lock(&reg->lock);
        (void)micros_sysv_shm_detach_core(reg, (int32_t)shmid, &cred, &unlink_now);
        sysv_spin_unlock(&reg->lock);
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

        sysv_spin_lock(&reg->lock);
        (void)micros_sysv_shm_detach_core(reg, (int32_t)shmid, &cred, &unlink_now);
        sysv_spin_unlock(&reg->lock);
        if (unlink_now) {
            (void)unlink(path);
        }
        errno = save;
        return (void *)-1;
    }
    sysv_spin_lock(&sysv_local_lock);
    for (size_t i = 0; i < SYSV_ATTACH_MAX; ++i) {
        if (!sysv_attaches[i].in_use) {
            sysv_attaches[i] = (struct sysv_shm_attach){
                .in_use = true,
                .shmid = (int32_t)shmid,
                .addr = mapped,
                .len = segsz,
            };
            aslot = (int)i;
            break;
        }
    }
    sysv_spin_unlock(&sysv_local_lock);
    if (aslot < 0) {
        bool unlink_now = false;

        (void)munmap(mapped, segsz);
        sysv_spin_lock(&reg->lock);
        (void)micros_sysv_shm_detach_core(reg, (int32_t)shmid, &cred, &unlink_now);
        sysv_spin_unlock(&reg->lock);
        if (unlink_now) {
            (void)unlink(path);
        }
        errno = EMFILE;
        return (void *)-1;
    }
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
    sysv_spin_lock(&sysv_local_lock);
    for (size_t i = 0; i < SYSV_ATTACH_MAX; ++i) {
        if (sysv_attaches[i].in_use && sysv_attaches[i].addr == shmaddr) {
            shmid = sysv_attaches[i].shmid;
            len = sysv_attaches[i].len;
            sysv_attaches[i].in_use = false;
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

int semop(int semid, struct sembuf *sops, size_t nsops)
{
    struct micros_sysv_semop_spec specs[MICROS_SYSV_SEM_SET_MAX * 2U];
    int32_t undo_deltas[MICROS_SYSV_SEM_SET_MAX];
    struct micros_sysv_registry *reg;
    struct micros_sysv_cred cred;
    sig_atomic_t sig_epoch;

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
    }
    sig_epoch = micros_posix_signal_epoch;
    for (;;) {
        bool woke = false;
        int rc;

        sysv_cred_now(&cred);
        reg = sysv_acquire_reg_locked();
        if (reg == NULL) {
            return micros_posix_set_errno(ENOMEM);
        }
        rc = micros_sysv_semop_try(reg, (int32_t)semid, specs, nsops, &cred, undo_deltas, &woke);
        if (rc == 0) {
            struct micros_sysv_sem_entry *e = micros_sysv_sem_find(reg, (int32_t)semid);
            const uint32_t *wptr = (woke && e != NULL) ? &e->wait_seq : NULL;

            sysv_spin_unlock(&reg->lock);
            sysv_record_undo((int32_t)semid, undo_deltas);
            if (wptr != NULL) {
                (void)micros_runtime_futex_wake(wptr, UINT32_MAX, MICROS_FUTEX_SHARED, NULL);
            }
            return 0;
        }
        if (rc != MICROS_POSIX_EAGAIN) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(rc);
        }
        /* Check if any blocking operation requested IPC_NOWAIT. */
        {
            struct micros_sysv_sem_entry *e = micros_sysv_sem_find(reg, (int32_t)semid);
            int wait_idx = -1;
            bool wait_zero = false;

            if (e == NULL) {
                sysv_spin_unlock(&reg->lock);
                return micros_posix_set_errno(EIDRM);
            }
            for (size_t i = 0; i < nsops; ++i) {
                uint16_t n = specs[i].sem_num;

                if (
                    (specs[i].sem_op < 0 && e->elems[n].val < -specs[i].sem_op)
                    || (specs[i].sem_op == 0 && e->elems[n].val != 0)
                ) {
                    if ((specs[i].sem_flg & IPC_NOWAIT) != 0) {
                        sysv_spin_unlock(&reg->lock);
                        return micros_posix_set_errno(EAGAIN);
                    }
                    if (wait_idx < 0) {
                        wait_idx = (int)n;
                        wait_zero = (specs[i].sem_op == 0);
                    }
                }
            }
            if (wait_idx < 0) {
                wait_idx = (int)specs[0].sem_num;
                wait_zero = (specs[0].sem_op == 0);
            }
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

            sysv_spin_lock(&reg->lock);
            if (wait_zero && e->elems[wait_idx].zcnt > 0U) {
                --e->elems[wait_idx].zcnt;
            } else if (!wait_zero && e->elems[wait_idx].ncnt > 0U) {
                --e->elems[wait_idx].ncnt;
            }
            bool removed = (e->id != (int32_t)semid || e->removed != 0U || !e->in_use);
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
    va_list ap;

    sysv_cred_now(&cred);
    reg = sysv_acquire_reg_locked();
    if (reg == NULL) {
        return micros_posix_set_errno(ENOMEM);
    }
    if (cmd == IPC_RMID) {
        uint32_t slot = (uint32_t)semid & 0xffU;
        int rc = micros_sysv_sem_mark_rmid(reg, (int32_t)semid, &cred);
        const uint32_t *wptr = (rc == 0 && slot < MICROS_SYSV_SEM_MAX)
            ? &reg->sem[slot].wait_seq : NULL;

        sysv_spin_unlock(&reg->lock);
        if (rc != 0) {
            return micros_posix_set_errno(rc);
        }
        sysv_clear_undo_for_semid((int32_t)semid, -1);
        if (wptr != NULL) {
            (void)micros_runtime_futex_wake(wptr, UINT32_MAX, MICROS_FUTEX_SHARED, NULL);
        }
        return 0;
    }
    e = micros_sysv_sem_find(reg, (int32_t)semid);
    if (e == NULL) {
        sysv_spin_unlock(&reg->lock);
        return micros_posix_set_errno(EINVAL);
    }
    switch (cmd) {
    case IPC_STAT: {
        struct semid_ds *buf;

        va_start(ap, cmd);
        buf = va_arg(ap, struct semid_ds *);
        va_end(ap);
        if (buf == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_check(&e->perm, &cred, 4U)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EACCES);
        }
        memset(buf, 0, sizeof(*buf));
        sysv_copy_perm_out(&e->perm, &buf->sem_perm);
        buf->sem_nsems = (unsigned short)e->nsems;
        buf->sem_otime = (time_t)e->otime;
        buf->sem_ctime = (time_t)e->ctime;
        sysv_spin_unlock(&reg->lock);
        return 0;
    }
    case IPC_SET: {
        struct semid_ds *buf;

        va_start(ap, cmd);
        buf = va_arg(ap, struct semid_ds *);
        va_end(ap);
        if (buf == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_is_owner_or_root(&e->perm, &cred)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EPERM);
        }
        e->perm.uid = (uint32_t)buf->sem_perm.uid;
        e->perm.gid = (uint32_t)buf->sem_perm.gid;
        e->perm.mode = (uint32_t)(buf->sem_perm.mode & 0777U);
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
        int val;

        va_start(ap, cmd);
        val = va_arg(ap, int);
        va_end(ap);
        if (semnum < 0 || (uint32_t)semnum >= e->nsems) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EINVAL);
        }
        if (val < 0 || val > MICROS_SYSV_SEMVMX) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(ERANGE);
        }
        if (!micros_sysv_perm_check(&e->perm, &cred, 2U)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EACCES);
        }
        e->elems[semnum].val = (int32_t)val;
        e->elems[semnum].pid = cred.pid;
        e->ctime = cred.now_sec;
        __atomic_fetch_add(&e->wait_seq, 1U, __ATOMIC_RELEASE);
        const uint32_t *wptr = &e->wait_seq;
        sysv_spin_unlock(&reg->lock);
        sysv_clear_undo_for_semid((int32_t)semid, semnum);
        (void)micros_runtime_futex_wake(wptr, UINT32_MAX, MICROS_FUTEX_SHARED, NULL);
        return 0;
    }
    case GETALL: {
        unsigned short *arr;

        va_start(ap, cmd);
        arr = va_arg(ap, unsigned short *);
        va_end(ap);
        if (arr == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_check(&e->perm, &cred, 4U)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EACCES);
        }
        for (uint32_t j = 0; j < e->nsems; ++j) {
            arr[j] = (unsigned short)e->elems[j].val;
        }
        sysv_spin_unlock(&reg->lock);
        return 0;
    }
    case SETALL: {
        unsigned short *arr;

        va_start(ap, cmd);
        arr = va_arg(ap, unsigned short *);
        va_end(ap);
        if (arr == NULL) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EFAULT);
        }
        if (!micros_sysv_perm_check(&e->perm, &cred, 2U)) {
            sysv_spin_unlock(&reg->lock);
            return micros_posix_set_errno(EACCES);
        }
        for (uint32_t j = 0; j < e->nsems; ++j) {
            if (arr[j] > MICROS_SYSV_SEMVMX) {
                sysv_spin_unlock(&reg->lock);
                return micros_posix_set_errno(ERANGE);
            }
        }
        for (uint32_t j = 0; j < e->nsems; ++j) {
            e->elems[j].val = (int32_t)arr[j];
            e->elems[j].pid = cred.pid;
        }
        e->ctime = cred.now_sec;
        __atomic_fetch_add(&e->wait_seq, 1U, __ATOMIC_RELEASE);
        const uint32_t *wptr = &e->wait_seq;
        sysv_spin_unlock(&reg->lock);
        sysv_clear_undo_for_semid((int32_t)semid, -1);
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
    if (create && ftruncate(fd, (off_t)MICROS_SYSV_MSG_RING_BYTES) != 0) {
        (void)close(fd);
        (void)unlink(path);
        return NULL;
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
            return micros_posix_set_errno(EINVAL);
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
            return micros_posix_set_errno(EINVAL);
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

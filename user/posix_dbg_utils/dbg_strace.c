#include "user/posix_dbg_utils/dbg_core.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>

enum {
    STRACE_GRANT_CACHE_CAP = 16,
    STRACE_STATS_CAP = 64,
    STRACE_PTRACE_O_TRACESYSGOOD = 1,
    STRACE_EV_ENTRY = 1,
    STRACE_EV_EXIT = 2,
};

struct strace_grant_entry {
    uint32_t token;
    uint64_t va;
    uint64_t len;
};

struct strace_stat_entry {
    char name[32];
    uint64_t calls;
    uint64_t errors;
    uint64_t total_ns;
};

struct strace_state {
    const struct dbg_target_ops *ops;
    FILE *out;
    pid_t pid;
    bool attached;
    bool summary_only;
    bool quiet;
    uint64_t max_events;
    const char *filter;
    struct strace_grant_entry grants[STRACE_GRANT_CACHE_CAP];
    size_t grant_next;
    struct strace_stat_entry stats[STRACE_STATS_CAP];
    size_t stat_count;

    bool in_call;
    uint64_t entry_a7;
    uint64_t entry_a0;
    uint64_t entry_a1;
    uint64_t entry_a2;
    uint64_t entry_a3;
    uint32_t entry_msg_type;
    uint8_t entry_msg[64];
    bool entry_msg_valid;
    uint64_t entry_ns;
    char pending_name[32];
    char pending_args[192];
    char scratch[96];
    uint8_t peek_buf[64];
};

static uint64_t now_monotonic_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static bool peek_bytes(
    const struct dbg_target_ops *ops,
    pid_t pid,
    uint64_t addr,
    uint8_t *out,
    size_t len
)
{
    if (ops == NULL || ops->peek == NULL || addr == 0U || len == 0U) {
        return false;
    }
    size_t pos = 0U;

    while (pos < len) {
        uint64_t cur = addr + pos;
        uint64_t aligned = cur & ~UINT64_C(7);
        size_t off = (size_t)(cur - aligned);
        size_t chunk = 8U - off;
        uint64_t word = 0U;

        if (chunk > len - pos) {
            chunk = len - pos;
        }
        if (ops->peek(ops->ctx, pid, aligned, &word, false) != 0) {
            return false;
        }
        uint8_t wb[8];

        dbg_w64(wb, word);
        memcpy(out + pos, wb + off, chunk);
        pos += chunk;
    }
    return true;
}

static void grant_cache_put(struct strace_state *st, uint32_t token, uint64_t va, uint64_t len)
{
    if (token == 0U || va == 0U || len == 0U) {
        return;
    }
    for (size_t i = 0U; i < STRACE_GRANT_CACHE_CAP; ++i) {
        if (st->grants[i].token == token) {
            st->grants[i].va = va;
            st->grants[i].len = len;
            return;
        }
    }
    st->grants[st->grant_next] = (struct strace_grant_entry){
        .token = token,
        .va = va,
        .len = len,
    };
    st->grant_next = (st->grant_next + 1U) % STRACE_GRANT_CACHE_CAP;
}

static void grant_cache_del(struct strace_state *st, uint32_t token)
{
    for (size_t i = 0U; i < STRACE_GRANT_CACHE_CAP; ++i) {
        if (st->grants[i].token == token) {
            st->grants[i].token = 0U;
        }
    }
}

static bool grant_cache_find(
    const struct strace_state *st,
    uint32_t token,
    uint64_t *va_out,
    uint64_t *len_out
)
{
    if (token == 0U) {
        return false;
    }
    for (size_t i = 0U; i < STRACE_GRANT_CACHE_CAP; ++i) {
        if (st->grants[i].token == token) {
            *va_out = st->grants[i].va;
            *len_out = st->grants[i].len;
            return true;
        }
    }
    return false;
}

static void format_quoted_preview(
    const uint8_t *src,
    size_t len,
    bool stop_at_nul,
    char *dst,
    size_t cap
)
{
    size_t p = 0U;

    if (cap < 4U) {
        if (cap > 0U) dst[0] = '\0';
        return;
    }
    dst[p++] = '"';
    for (size_t i = 0U; i < len && p + 6U < cap; ++i) {
        uint8_t c = src[i];

        if (stop_at_nul && c == 0U) {
            break;
        }
        if (c == '\n') {
            dst[p++] = '\\';
            dst[p++] = 'n';
        } else if (c == '\r') {
            dst[p++] = '\\';
            dst[p++] = 'r';
        } else if (c == '\t') {
            dst[p++] = '\\';
            dst[p++] = 't';
        } else if (c == '"' || c == '\\') {
            dst[p++] = '\\';
            dst[p++] = (char)c;
        } else if (c >= 32U && c < 127U) {
            dst[p++] = (char)c;
        } else {
            int n = snprintf(dst + p, cap - p - 2U, "\\x%02x", (unsigned)c);
            if (n > 0) p += (size_t)n;
        }
    }
    dst[p++] = '"';
    dst[p] = '\0';
}

static const char *raw_syscall_name(uint64_t op)
{
    switch (op) {
    case 1:  return "SEND";
    case 2:  return "RECEIVE";
    case 3:  return "CALL";
    case 4:  return "REPLY";
    case 5:  return "REPLY_RECEIVE";
    case 6:  return "NOTIFY";
    case 7:  return "GRANT_CREATE";
    case 8:  return "GRANT_REVOKE";
    case 9:  return "GRANT_COPY_FROM";
    case 10: return "GRANT_COPY_TO";
    case 15: return "GRANT_VALIDATE";
    case 21: return "SENDNB";
    case 22: return "SENDA";
    case 23: return "IPC_FILTER";
    case 24: return "GRANT_EXT";
    case 25: return "THREAD_CONTROL";
    default: return "SYSCALL";
    }
}

static const char *ipc_msg_name(uint32_t mtype)
{
    switch (mtype) {
    /* PM (0x0001xxxx) */
    case 0x00010001U: return "PM:EXIT";
    case 0x00010002U: return "PM:WAIT";
    case 0x00010004U: return "PM:SPAWN";
    case 0x00010005U: return "PM:PROCESS_LIST";
    case 0x00010006U: return "PM:EXEC";
    case 0x00010007U: return "PM:FORK";
    case 0x00010008U: return "PM:KILL";
    case 0x00010009U: return "PM:SIGACTION";
    case 0x0001000aU: return "PM:SIGPROCMASK";
    case 0x0001000bU: return "PM:SIGSUSPEND";
    case 0x0001000cU: return "PM:SIGRETURN";
    case 0x0001000dU: return "PM:SETPGID";
    case 0x0001000eU: return "PM:GETPGID";
    case 0x0001000fU: return "PM:SETSID";
    case 0x00010010U: return "PM:GETSID";
    case 0x00010011U: return "PM:TCGETPGRP";
    case 0x00010012U: return "PM:TCSETPGRP";
    case 0x00010013U: return "PM:GETCRED";
    case 0x00010014U: return "PM:SETUID";
    case 0x00010015U: return "PM:SETGID";
    case 0x00010016U: return "PM:GROUPS";
    case 0x00010017U: return "PM:CLOCK";
    case 0x00010018U: return "PM:NANOSLEEP";
    case 0x00010019U: return "PM:ITIMER";
    case 0x0001001aU: return "PM:TIMER";
    case 0x0001001bU: return "PM:TIOCSCTTY";
    case 0x0001001cU: return "PM:GETRUSAGE";
    case 0x0001001dU: return "PM:RLIMIT";
    case 0x0001001eU: return "PM:PTRACE";
    case 0x0001001fU: return "PM:SHUTDOWN";
    case 0x00010020U: return "PM:LOAD_INFO";
    case 0x00010021U: return "PM:SIGQUEUE";
    case 0x00010022U: return "PM:SIGTIMEDWAIT";
    case 0x00010023U: return "PM:PRIORITY";
    case 0x00010024U: return "PM:SERVICE";
    /* VFS (0x0004xxxx) */
    case 0x00040001U: return "VFS:OPEN";
    case 0x00040002U: return "VFS:CLOSE";
    case 0x00040003U: return "VFS:READ";
    case 0x00040004U: return "VFS:WRITE";
    case 0x00040005U: return "VFS:GETDENTS";
    case 0x00040006U: return "VFS:MKDIR";
    case 0x00040007U: return "VFS:CHDIR";
    case 0x0004000dU: return "VFS:PIPE";
    case 0x0004000eU: return "VFS:DUP";
    case 0x0004000fU: return "VFS:DUP2";
    case 0x00040010U: return "VFS:FCNTL";
    case 0x00040011U: return "VFS:LSEEK";
    case 0x00040012U: return "VFS:FSTAT";
    case 0x00040013U: return "VFS:STAT";
    case 0x00040014U: return "VFS:UNLINK";
    case 0x00040015U: return "VFS:RMDIR";
    case 0x00040016U: return "VFS:RENAME";
    case 0x00040017U: return "VFS:TRUNCATE";
    case 0x00040018U: return "VFS:FTRUNCATE";
    case 0x00040019U: return "VFS:LINK";
    case 0x0004001aU: return "VFS:MKFIFO";
    case 0x0004001bU: return "VFS:FSYNC";
    case 0x0004001cU: return "VFS:UMASK";
    case 0x0004001dU: return "VFS:CHMOD";
    case 0x0004001eU: return "VFS:FCHMOD";
    case 0x0004001fU: return "VFS:CHOWN";
    case 0x00040020U: return "VFS:FCHOWN";
    case 0x00040021U: return "VFS:ACCESS";
    case 0x00040022U: return "VFS:TTY_IOCTL";
    case 0x00040023U: return "VFS:SYMLINK";
    case 0x00040024U: return "VFS:READLINK";
    case 0x00040025U: return "VFS:FLOCK";
    case 0x00040026U: return "VFS:POLL";
    case 0x00040028U: return "VFS:SOCKET";
    case 0x00040029U: return "VFS:SYNC";
    case 0x0004002aU: return "VFS:STATVFS";
    case 0x0004002bU: return "VFS:FSTATVFS";
    case 0x0004002cU: return "VFS:FCHDIR";
    case 0x0004002dU: return "VFS:UTIMENS";
    case 0x0004002eU: return "VFS:FUTIMENS";
    case 0x0004002fU: return "VFS:CHROOT";
    /* VM (0x0005xxxx) */
    case 0x00050010U: return "VM:MMAP";
    case 0x00050011U: return "VM:MUNMAP";
    case 0x00050012U: return "VM:MPROTECT";
    case 0x00050015U: return "VM:MSYNC";
    case 0x00050017U: return "VM:MLOCK";
    case 0x00050018U: return "VM:MUNLOCK";
    case 0x00050019U: return "VM:MLOCKALL";
    case 0x0005001aU: return "VM:MUNLOCKALL";
    default:          return NULL;
    }
}

static bool filter_matches(const char *filter, const char *name)
{
    if (filter == NULL || filter[0] == '\0' || strcmp(filter, "all") == 0) {
        return true;
    }
    const char *p = filter;

    while (*p != '\0') {
        const char *comma = strchr(p, ',');
        size_t flen = comma != NULL ? (size_t)(comma - p) : strlen(p);

        if (flen > 0U) {
            /* Case-insensitive substring match against syscall/IPC name (e.g. "vfs", "write", "open") */
            size_t nlen = strlen(name);

            for (size_t i = 0U; i + flen <= nlen; ++i) {
                bool eq = true;

                for (size_t j = 0U; j < flen; ++j) {
                    if (tolower((unsigned char)name[i + j]) != tolower((unsigned char)p[j])) {
                        eq = false;
                        break;
                    }
                }
                if (eq) {
                    return true;
                }
            }
        }
        if (comma == NULL) {
            break;
        }
        p = comma + 1;
    }
    return false;
}

static void record_stat(struct strace_state *st, const char *name, bool is_err, uint64_t dt_ns)
{
    for (size_t i = 0U; i < st->stat_count; ++i) {
        if (strcmp(st->stats[i].name, name) == 0) {
            ++st->stats[i].calls;
            if (is_err) ++st->stats[i].errors;
            st->stats[i].total_ns += dt_ns;
            return;
        }
    }
    if (st->stat_count < STRACE_STATS_CAP) {
        struct strace_stat_entry *e = &st->stats[st->stat_count++];

        (void)snprintf(e->name, sizeof(e->name), "%s", name);
        e->calls = 1U;
        e->errors = is_err ? 1U : 0U;
        e->total_ns = dt_ns;
    }
}

static void decode_entry(struct strace_state *st, const struct dbg_regs *regs)
{
    st->in_call = true;
    st->entry_a7 = regs->a7;
    st->entry_a0 = regs->a0;
    st->entry_a1 = regs->a1;
    st->entry_a2 = regs->a2;
    st->entry_a3 = regs->a3;
    st->entry_msg_type = 0U;
    st->entry_msg_valid = false;
    st->entry_ns = now_monotonic_ns();
    st->pending_name[0] = '\0';
    st->pending_args[0] = '\0';

    if (regs->a7 == 3U && regs->a1 != 0U
        && peek_bytes(st->ops, st->pid, regs->a1, st->entry_msg, 64U)) {
        st->entry_msg_valid = true;
        st->entry_msg_type = dbg_r32(st->entry_msg + 4U);
        const char *mname = ipc_msg_name(st->entry_msg_type);
        const uint8_t *pl = st->entry_msg + 16U;

        if (mname != NULL) {
            (void)snprintf(st->pending_name, sizeof(st->pending_name), "%s", mname);
        } else {
            (void)snprintf(st->pending_name, sizeof(st->pending_name),
                           "CALL(0x%08x)", st->entry_msg_type);
        }

        if (st->entry_msg_type == 0x00040001U) { /* VFS:OPEN */
            uint32_t grant = dbg_r32(pl + 8U);
            uint32_t plen = dbg_r32(pl + 12U);
            uint32_t flags = dbg_r32(pl + 24U);
            uint32_t mode = dbg_r32(pl + 28U);
            uint64_t gva = 0U;
            uint64_t glen = 0U;

            if (grant_cache_find(st, grant, &gva, &glen)) {
                size_t rlen = plen < sizeof(st->peek_buf) ? plen : sizeof(st->peek_buf);

                if (rlen > 0U && peek_bytes(st->ops, st->pid, gva, st->peek_buf, rlen)) {
                    format_quoted_preview(st->peek_buf, rlen, true, st->scratch, sizeof(st->scratch));
                    (void)snprintf(st->pending_args, sizeof(st->pending_args),
                                   "%s, flags=0x%x, mode=0%o", st->scratch, flags, mode);
                    return;
                }
            }
            (void)snprintf(st->pending_args, sizeof(st->pending_args),
                           "grant=%u, flags=0x%x, mode=0%o", grant, flags, mode);
            return;
        }
        if (st->entry_msg_type == 0x00040002U) { /* VFS:CLOSE */
            (void)snprintf(st->pending_args, sizeof(st->pending_args), "fd=%u", dbg_r32(pl + 8U));
            return;
        }
        if (st->entry_msg_type == 0x00040003U || st->entry_msg_type == 0x00040004U) {
            uint32_t fd = dbg_r32(pl + 8U);
            uint32_t grant = dbg_r32(pl + 12U);
            uint32_t cnt = dbg_r32(pl + 24U);
            uint64_t gva = 0U;
            uint64_t glen = 0U;

            if (st->entry_msg_type == 0x00040004U && grant_cache_find(st, grant, &gva, &glen)) {
                size_t rlen = cnt < 32U ? cnt : 32U;

                if (rlen > 0U && peek_bytes(st->ops, st->pid, gva, st->peek_buf, rlen)) {
                    format_quoted_preview(st->peek_buf, rlen, false, st->scratch, sizeof(st->scratch));
                    (void)snprintf(st->pending_args, sizeof(st->pending_args),
                                   "fd=%u, %s, %u", fd, st->scratch, cnt);
                    return;
                }
            }
            (void)snprintf(st->pending_args, sizeof(st->pending_args), "fd=%u, len=%u", fd, cnt);
            return;
        }
        if (
            st->entry_msg_type == 0x00040013U /* STAT */
            || st->entry_msg_type == 0x00040006U /* MKDIR */
            || st->entry_msg_type == 0x00040007U /* CHDIR */
            || st->entry_msg_type == 0x00040014U /* UNLINK */
            || st->entry_msg_type == 0x00040015U /* RMDIR */
            || st->entry_msg_type == 0x00040021U /* ACCESS */
            || st->entry_msg_type == 0x0004002fU /* CHROOT */
        ) {
            uint32_t grant = dbg_r32(pl + 8U);
            uint32_t plen = dbg_r32(pl + 12U);
            uint64_t gva = 0U;
            uint64_t glen = 0U;

            if (grant_cache_find(st, grant, &gva, &glen)) {
                size_t rlen = plen < sizeof(st->peek_buf) ? plen : sizeof(st->peek_buf);

                if (rlen > 0U && peek_bytes(st->ops, st->pid, gva, st->peek_buf, rlen)) {
                    format_quoted_preview(st->peek_buf, rlen, true, st->scratch, sizeof(st->scratch));
                    (void)snprintf(st->pending_args, sizeof(st->pending_args), "%s", st->scratch);
                    return;
                }
            }
        }
        if (st->entry_msg_type == 0x00010001U) { /* PM:EXIT */
            (void)snprintf(st->pending_args, sizeof(st->pending_args),
                           "status=%d", (int32_t)dbg_r32(pl + 8U));
            return;
        }
        if (st->entry_msg_type == 0x00010002U) { /* PM:WAIT */
            (void)snprintf(st->pending_args, sizeof(st->pending_args),
                           "pid=%" PRIu64 ", flags=0x%x", dbg_r64(pl + 8U), dbg_r32(pl + 4U));
            return;
        }
        if (st->entry_msg_type == 0x00010008U) { /* PM:KILL */
            (void)snprintf(st->pending_args, sizeof(st->pending_args),
                           "target=%" PRIu64 ", sig=%u", dbg_r64(pl + 8U), dbg_r32(pl + 4U));
            return;
        }
        if (st->entry_msg_type == 0x00050010U) { /* VM:MMAP */
            (void)snprintf(st->pending_args, sizeof(st->pending_args),
                           "addr=0x%" PRIx64 ", len=%" PRIu64 ", prot=0x%x, flags=0x%x",
                           dbg_r64(pl + 8U), dbg_r64(pl + 16U), dbg_r32(pl + 24U), dbg_r32(pl + 28U));
            return;
        }
        if (st->entry_msg_type == 0x00050011U) { /* VM:MUNMAP */
            (void)snprintf(st->pending_args, sizeof(st->pending_args),
                           "addr=0x%" PRIx64 ", len=%" PRIu64, dbg_r64(pl + 8U), dbg_r64(pl + 16U));
            return;
        }
        (void)snprintf(st->pending_args, sizeof(st->pending_args),
                       "ep=%" PRIu64 ", flags=0x%x", regs->a0, dbg_r32(pl + 4U));
        return;
    }

    (void)snprintf(st->pending_name, sizeof(st->pending_name), "%s", raw_syscall_name(regs->a7));
    if (regs->a7 == 7U) { /* GRANT_CREATE */
        (void)snprintf(st->pending_args, sizeof(st->pending_args),
                       "ep=%" PRIu64 ", addr=0x%" PRIx64 ", len=%" PRIu64 ", perm=0x%" PRIx64,
                       regs->a0, regs->a1, regs->a2, regs->a3);
    } else if (regs->a7 == 8U) { /* GRANT_REVOKE */
        (void)snprintf(st->pending_args, sizeof(st->pending_args), "grant=%" PRIu64, regs->a0);
    } else {
        (void)snprintf(st->pending_args, sizeof(st->pending_args),
                       "0x%" PRIx64 ", 0x%" PRIx64 ", 0x%" PRIx64, regs->a0, regs->a1, regs->a2);
    }
}

static void decode_exit(struct strace_state *st, const struct dbg_regs *regs)
{
    uint64_t dt_ns = 0U;
    uint64_t t1 = now_monotonic_ns();
    int64_t raw_ret = (int64_t)regs->a0;
    bool is_err = raw_ret < 0;
    char retbuf[64];

    if (!st->in_call) {
        return;
    }
    if (t1 >= st->entry_ns) {
        dt_ns = t1 - st->entry_ns;
    }
    st->in_call = false;

    if (st->entry_a7 == 7U && raw_ret >= 0) {
        grant_cache_put(st, (uint32_t)raw_ret, st->entry_a1, st->entry_a2);
    } else if (st->entry_a7 == 8U) {
        grant_cache_del(st, (uint32_t)st->entry_a0);
    }

    (void)snprintf(retbuf, sizeof(retbuf), "%" PRId64, raw_ret);
    if (st->entry_a7 == 3U && st->entry_msg_valid && raw_ret == 0
        && st->entry_a1 != 0U
        && peek_bytes(st->ops, st->pid, st->entry_a1, st->peek_buf, 64U)) {
        const uint8_t *pl = st->peek_buf + 16U;
        int32_t svc_rc = (int32_t)dbg_r32(pl + 8U);

        is_err = svc_rc < 0;
        if (svc_rc < 0) {
            (void)snprintf(retbuf, sizeof(retbuf), "%d (err)", svc_rc);
        } else if (st->entry_msg_type == 0x00040001U || st->entry_msg_type == 0x0004000eU
                   || st->entry_msg_type == 0x0004000fU) {
            (void)snprintf(retbuf, sizeof(retbuf), "%u", dbg_r32(pl + 16U));
        } else if (st->entry_msg_type == 0x00040003U || st->entry_msg_type == 0x00040004U) {
            (void)snprintf(retbuf, sizeof(retbuf), "%" PRIu64, dbg_r64(pl + 24U));
        } else if (st->entry_msg_type == 0x00010007U || st->entry_msg_type == 0x00010002U) {
            (void)snprintf(retbuf, sizeof(retbuf), "%" PRIu64, dbg_r64(pl + 16U));
        } else if (st->entry_msg_type == 0x00050010U) {
            (void)snprintf(retbuf, sizeof(retbuf), "0x%" PRIx64, dbg_r64(pl + 16U));
        } else {
            (void)snprintf(retbuf, sizeof(retbuf), "0");
        }
    }

    if (!filter_matches(st->filter, st->pending_name)) {
        return;
    }
    record_stat(st, st->pending_name, is_err, dt_ns);
    if (!st->summary_only) {
        fprintf(st->out, "[pid %ld] %s(%s) = %s\n",
                (long)st->pid, st->pending_name, st->pending_args, retbuf);
    }
}

static void print_summary(const struct strace_state *st)
{
    uint64_t tot_calls = 0U;
    uint64_t tot_errs = 0U;
    uint64_t tot_ns = 0U;

    fprintf(st->out, "%% time     usecs/call     calls    errors syscall\n");
    fprintf(st->out, "------ -------------- --------- --------- ----------------\n");
    for (size_t i = 0U; i < st->stat_count; ++i) {
        tot_calls += st->stats[i].calls;
        tot_errs += st->stats[i].errors;
        tot_ns += st->stats[i].total_ns;
    }
    for (size_t i = 0U; i < st->stat_count; ++i) {
        const struct strace_stat_entry *e = &st->stats[i];
        uint64_t pct = tot_ns > 0U ? (e->total_ns * 100U) / tot_ns : 0U;
        uint64_t avg_us = e->calls > 0U ? (e->total_ns / e->calls) / 1000U : 0U;

        fprintf(st->out, "%5" PRIu64 "%% %14" PRIu64 " %9" PRIu64 " %9" PRIu64 " %s\n",
                pct, avg_us, e->calls, e->errors, e->name);
    }
    fprintf(st->out, "------ -------------- --------- --------- ----------------\n");
    fprintf(st->out, "  100%% %14" PRIu64 " %9" PRIu64 " %9" PRIu64 " total\n",
            tot_calls > 0U ? (tot_ns / tot_calls) / 1000U : 0U, tot_calls, tot_errs);
}

int dbg_strace_run(
    const struct dbg_target_ops *ops,
    int argc,
    char **argv,
    FILE *out_stream
)
{
    struct strace_state *st = (struct strace_state *)calloc(1U, sizeof(*st));
    const char *out_path = NULL;
    FILE *opened_out = NULL;
    pid_t attach_pid = 0;
    int argi = 1;
    int exit_rc = 0;

    if (st == NULL) {
        return 1;
    }
    st->ops = ops;
    st->out = out_stream != NULL ? out_stream : stderr;

    while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
        const char *a = argv[argi];

        if (strcmp(a, "--") == 0) {
            ++argi;
            break;
        }
        if (strcmp(a, "-c") == 0) {
            st->summary_only = true;
            ++argi;
        } else if (strcmp(a, "-q") == 0) {
            st->quiet = true;
            ++argi;
        } else if (strcmp(a, "-e") == 0 && argi + 1 < argc) {
            st->filter = argv[argi + 1];
            argi += 2;
        } else if (strcmp(a, "-o") == 0 && argi + 1 < argc) {
            out_path = argv[argi + 1];
            argi += 2;
        } else if (strcmp(a, "-p") == 0 && argi + 1 < argc) {
            char *endp = NULL;
            long p = strtol(argv[argi + 1], &endp, 10);

            if (endp == argv[argi + 1] || *endp != '\0' || p <= 0) {
                fprintf(stderr, "strace: invalid pid '%s'\n", argv[argi + 1]);
                free(st);
                return 2;
            }
            attach_pid = (pid_t)p;
            argi += 2;
        } else if (strcmp(a, "-n") == 0 && argi + 1 < argc) {
            char *endp = NULL;
            unsigned long n = strtoul(argv[argi + 1], &endp, 10);

            if (endp == argv[argi + 1] || *endp != '\0') {
                fprintf(stderr, "strace: invalid count '%s'\n", argv[argi + 1]);
                free(st);
                return 2;
            }
            st->max_events = (uint64_t)n;
            argi += 2;
        } else {
            fprintf(stderr, "usage: strace [-cq] [-e filter] [-n count] [-o file] [-p pid | cmd ...]\n");
            free(st);
            return 2;
        }
    }
    if ((attach_pid == 0 && argi >= argc) || (attach_pid != 0 && argi < argc) || ops == NULL) {
        fprintf(stderr, "usage: strace [-cq] [-e filter] [-n count] [-o file] [-p pid | cmd ...]\n");
        free(st);
        return 2;
    }
    if (out_path != NULL) {
        opened_out = fopen(out_path, "w");
        if (opened_out == NULL) {
            fprintf(stderr, "strace: cannot open '%s': %s\n", out_path, strerror(errno));
            free(st);
            return 1;
        }
        st->out = opened_out;
    }

    if (attach_pid != 0) {
        if (ops->attach(ops->ctx, attach_pid) != 0) {
            fprintf(stderr, "strace: attach pid %ld failed: %s\n", (long)attach_pid, strerror(errno));
            exit_rc = 1;
            goto cleanup;
        }
        st->pid = attach_pid;
        st->attached = true;
        if (!st->quiet) {
            fprintf(st->out, "strace: Process %ld attached\n", (long)st->pid);
        }
    } else {
        st->pid = ops->spawn_traced(ops->ctx, &argv[argi]);
        if (st->pid < 0) {
            fprintf(stderr, "strace: spawn failed: %s\n", strerror(errno));
            exit_rc = 1;
            goto cleanup;
        }
    }

    int wstatus = 0;

    if (ops->wait_stop(ops->ctx, st->pid, &wstatus) != st->pid || !WIFSTOPPED(wstatus)) {
        if (WIFEXITED(wstatus)) {
            exit_rc = WEXITSTATUS(wstatus);
        } else {
            exit_rc = 1;
        }
        goto cleanup;
    }
    (void)ops->setoptions(ops->ctx, st->pid, STRACE_PTRACE_O_TRACESYSGOOD);

    uint64_t completed = 0U;
    int resume_sig = 0;

    for (;;) {
        if (ops->cont(ops->ctx, st->pid, resume_sig, true) != 0) {
            break;
        }
        resume_sig = 0;
        if (ops->wait_stop(ops->ctx, st->pid, &wstatus) != st->pid) {
            break;
        }
        if (WIFEXITED(wstatus)) {
            if (st->in_call && filter_matches(st->filter, st->pending_name)) {
                record_stat(st, st->pending_name, false, 0U);
                if (!st->summary_only) {
                    fprintf(st->out, "[pid %ld] %s(%s) = ?\n",
                            (long)st->pid, st->pending_name, st->pending_args);
                }
            }
            if (!st->quiet && !st->summary_only) {
                fprintf(st->out, "+++ exited with %d +++\n", WEXITSTATUS(wstatus));
            }
            exit_rc = WEXITSTATUS(wstatus);
            break;
        }
        if (WIFSIGNALED(wstatus)) {
            if (!st->quiet && !st->summary_only) {
                fprintf(st->out, "+++ killed by signal %d%s +++\n",
                        WTERMSIG(wstatus), WCOREDUMP(wstatus) ? " (core dumped)" : "");
            }
            exit_rc = 128 + WTERMSIG(wstatus);
            break;
        }
        if (!WIFSTOPPED(wstatus)) {
            continue;
        }
        int sig = WSTOPSIG(wstatus);
        unsigned long ev = 0U;

        (void)ops->geteventmsg(ops->ctx, st->pid, &ev);
        if (sig == (SIGTRAP | 0x80) || ev == STRACE_EV_ENTRY || ev == STRACE_EV_EXIT) {
            struct dbg_regs regs;

            memset(&regs, 0, sizeof(regs));
            if (ops->getregs(ops->ctx, st->pid, &regs) == 0) {
                if (ev == STRACE_EV_ENTRY) {
                    decode_entry(st, &regs);
                } else if (ev == STRACE_EV_EXIT) {
                    decode_exit(st, &regs);
                    ++completed;
                    if (st->max_events > 0U && completed >= st->max_events) {
                        (void)ops->detach(ops->ctx, st->pid, 0);
                        if (st->attached && !st->quiet) {
                            fprintf(st->out, "strace: Process %ld detached\n", (long)st->pid);
                        }
                        break;
                    }
                }
            }
        } else {
            if (sig == SIGTRAP && st->in_call && st->entry_a7 == 3U
                && st->entry_msg_valid && st->entry_msg_type == 0x00010006U) {
                /* Post-exec SIGTRAP completes PM:EXEC */
                if (filter_matches(st->filter, st->pending_name)) {
                    record_stat(st, st->pending_name, false, 0U);
                    if (!st->summary_only) {
                        fprintf(st->out, "[pid %ld] %s(%s) = 0\n",
                                (long)st->pid, st->pending_name, st->pending_args);
                    }
                }
                st->in_call = false;
                continue;
            }
            if (!st->summary_only) {
                fprintf(st->out, "--- signal %d ---\n", sig);
            }
            resume_sig = sig;
        }
    }
    if (st->summary_only) {
        print_summary(st);
    }

cleanup:
    if (opened_out != NULL) {
        fclose(opened_out);
    }
    free(st);
    return exit_rc;
}

int dbg_cmd_strace(int argc, char **argv)
{
    return dbg_strace_run(dbg_live_target_ops(), argc, argv, stderr);
}

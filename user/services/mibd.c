#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "micros/mib.h"
#include "micros/sandbox.h"
#include "micros/sef.h"

/*
 * Dynamic RS-supervised independent user-space MIB (sysctl) service
 * (/sbin/mibd, ADR-0270). Serves /var/run/mib.sock over AF_UNIX with
 * VFS-authenticated SO_PEERCRED root enforcement and full SEF Live Update.
 */
static struct mib_state g_mib;
static struct mib_lu_state g_lu_buf;
static char g_proc_buf[2048];
static struct mib_req g_client_req;
static struct mib_resp g_client_resp;

static bool read_file_small(const char *path, char *buf, size_t cap)
{
    int fd;
    ssize_t n;

    if (cap < 2U) {
        return false;
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    n = read(fd, buf, cap - 1U);
    (void)close(fd);
    if (n < 0) {
        return false;
    }
    buf[n] = '\0';
    return true;
}

static bool write_file_small(const char *path, const char *text, size_t len)
{
    int fd = open(path, O_WRONLY | O_TRUNC);
    ssize_t n;

    if (fd < 0) {
        return false;
    }
    n = write(fd, text, len);
    (void)close(fd);
    return n == (ssize_t)len;
}

static void trim_trailing_nl(char *s)
{
    size_t n = strlen(s);

    while (n > 0U && (s[n - 1U] == '\n' || s[n - 1U] == '\r')) {
        s[--n] = '\0';
    }
}

static bool parse_meminfo_kb(const char *key, uint64_t *bytes_out)
{
    const char *p;
    size_t klen = strlen(key);

    if (!read_file_small("/proc/meminfo", g_proc_buf, sizeof(g_proc_buf))) {
        return false;
    }
    p = g_proc_buf;
    while (*p != '\0') {
        if (strncmp(p, key, klen) == 0 && p[klen] == ':') {
            char *end = NULL;
            unsigned long long kb = strtoull(p + klen + 1U, &end, 10);

            if (end != p + klen + 1U) {
                *bytes_out = (uint64_t)kb * UINT64_C(1024);
                return true;
            }
        }
        while (*p != '\0' && *p != '\n') {
            ++p;
        }
        if (*p == '\n') {
            ++p;
        }
    }
    return false;
}

static bool read_proc_u64(const char *path, uint64_t *val_out)
{
    char buf[64];
    char *end = NULL;
    unsigned long long v;

    if (!read_file_small(path, buf, sizeof(buf))) {
        return false;
    }
    v = strtoull(buf, &end, 10);
    if (end == buf) {
        return false;
    }
    *val_out = (uint64_t)v;
    return true;
}

static bool read_platform_field(const char *field, char *out, size_t cap)
{
    const char *p;
    size_t flen = strlen(field);

    if (!read_file_small("/proc/platform", g_proc_buf, sizeof(g_proc_buf))) {
        return false;
    }
    p = g_proc_buf;
    while (*p != '\0') {
        const char *eol = p;

        while (*eol != '\0' && *eol != '\n') {
            ++eol;
        }
        if (
            (size_t)(eol - p) > flen
            && strncmp(p, field, flen) == 0
            && (p[flen] == ' ' || p[flen] == '\t' || p[flen] == ':')
        ) {
            const char *colon = p + flen;

            while (colon < eol && *colon != ':') {
                ++colon;
            }
            if (colon < eol && *colon == ':') {
                const char *v = colon + 1;
                size_t i = 0U;

                while (v < eol && (*v == ' ' || *v == '\t')) {
                    ++v;
                }
                while (v + i < eol && v[i] != '\r' && i + 1U < cap) {
                    out[i] = v[i];
                    ++i;
                }
                out[i] = '\0';
                return i > 0U;
            }
        }
        p = (*eol == '\n') ? (eol + 1) : eol;
    }
    return false;
}

static uint32_t count_rs_services(void)
{
    const char *p;
    uint32_t count = 0U;

    if (!read_file_small("/proc/services", g_proc_buf, sizeof(g_proc_buf))) {
        return 0U;
    }
    p = g_proc_buf;
    while (*p != '\0') {
        if (strncmp(p, "service ", 8U) == 0) {
            ++count;
        }
        while (*p != '\0' && *p != '\n') {
            ++p;
        }
        if (*p == '\n') {
            ++p;
        }
    }
    return count;
}

static bool mibd_on_read(
    void *ctx,
    const struct mib_node *node,
    uint8_t *val_out,
    uint32_t *len_out
)
{
    const struct mib_state *st = (const struct mib_state *)ctx;
    int32_t iv = 0;
    uint64_t qv = 0U;
    char text[MIB_VAL_MAX];

    if (node->oid_len == 2U && node->oid[0] == CTL_KERN) {
        if (node->oid[1] == KERN_HOSTNAME) {
            if (read_file_small("/proc/sys/kernel/hostname", text, sizeof(text))) {
                trim_trailing_nl(text);
                *len_out = (uint32_t)(strlen(text) + 1U);
                memcpy(val_out, text, *len_out);
                return true;
            }
        } else if (node->oid[1] == KERN_VERSION) {
            if (read_file_small("/proc/version", text, sizeof(text))) {
                trim_trailing_nl(text);
                *len_out = (uint32_t)(strlen(text) + 1U);
                memcpy(val_out, text, *len_out);
                return true;
            }
        } else if (node->oid[1] == KERN_BOOTTIME) {
            struct timespec rt;
            struct timespec mt;

            if (clock_gettime(CLOCK_REALTIME, &rt) == 0
                && clock_gettime(CLOCK_MONOTONIC, &mt) == 0) {
                qv = rt.tv_sec > mt.tv_sec ? (uint64_t)(rt.tv_sec - mt.tv_sec) : 0U;
                memcpy(val_out, &qv, sizeof(qv));
                *len_out = (uint32_t)sizeof(qv);
                return true;
            }
        }
    } else if (node->oid_len == 2U && node->oid[0] == CTL_VM) {
        if (node->oid[1] == VM_MEM_TOTAL && parse_meminfo_kb("MemTotal", &qv)) {
            memcpy(val_out, &qv, sizeof(qv));
            *len_out = (uint32_t)sizeof(qv);
            return true;
        }
        if (node->oid[1] == VM_MEM_FREE && parse_meminfo_kb("MemFree", &qv)) {
            memcpy(val_out, &qv, sizeof(qv));
            *len_out = (uint32_t)sizeof(qv);
            return true;
        }
        if (node->oid[1] == VM_SWAP_TOTAL && parse_meminfo_kb("SwapTotal", &qv)) {
            memcpy(val_out, &qv, sizeof(qv));
            *len_out = (uint32_t)sizeof(qv);
            return true;
        }
        if (node->oid[1] == VM_RECLAIM_LIMIT
            && read_proc_u64("/proc/sys/vm/reclaim_limit", &qv)) {
            memcpy(val_out, &qv, sizeof(qv));
            *len_out = (uint32_t)sizeof(qv);
            return true;
        }
        if (node->oid[1] == VM_ASLR
            && read_proc_u64("/proc/sys/kernel/randomize_va_space", &qv)) {
            iv = (int32_t)qv;
            memcpy(val_out, &iv, sizeof(iv));
            *len_out = (uint32_t)sizeof(iv);
            return true;
        }
    } else if (node->oid_len == 2U && node->oid[0] == CTL_HW) {
        if (node->oid[1] == HW_MODEL && read_platform_field("model", text, sizeof(text))) {
            *len_out = (uint32_t)(strlen(text) + 1U);
            memcpy(val_out, text, *len_out);
            return true;
        }
        if (node->oid[1] == HW_NCPU && read_platform_field("online_harts", text, sizeof(text))) {
            iv = (int32_t)strtol(text, NULL, 10);
            if (iv > 0) {
                memcpy(val_out, &iv, sizeof(iv));
                *len_out = (uint32_t)sizeof(iv);
                return true;
            }
        }
        if (node->oid[1] == HW_PHYSMEM64 && parse_meminfo_kb("MemTotal", &qv)) {
            memcpy(val_out, &qv, sizeof(qv));
            *len_out = (uint32_t)sizeof(qv);
            return true;
        }
        if (node->oid[1] == HW_USERMEM64 && parse_meminfo_kb("MemFree", &qv)) {
            memcpy(val_out, &qv, sizeof(qv));
            *len_out = (uint32_t)sizeof(qv);
            return true;
        }
    } else if (node->oid_len == 2U && node->oid[0] == CTL_MINIX) {
        if (node->oid[1] == MINIX_RS_SERVICES) {
            iv = (int32_t)count_rs_services();
            memcpy(val_out, &iv, sizeof(iv));
            *len_out = (uint32_t)sizeof(iv);
            return true;
        }
        if (node->oid[1] == MINIX_MIB_QUERIES) {
            qv = st->query_count;
            memcpy(val_out, &qv, sizeof(qv));
            *len_out = (uint32_t)sizeof(qv);
            return true;
        }
        if (node->oid[1] == MINIX_MIB_UPDATES) {
            qv = st->write_count;
            memcpy(val_out, &qv, sizeof(qv));
            *len_out = (uint32_t)sizeof(qv);
            return true;
        }
        if (node->oid[1] == MINIX_MIB_LU_TRANSFERS) {
            iv = (int32_t)st->lu_transfers;
            memcpy(val_out, &iv, sizeof(iv));
            *len_out = (uint32_t)sizeof(iv);
            return true;
        }
    }
    return false;
}

static int32_t mibd_on_write(
    void *ctx,
    const struct mib_node *node,
    const uint8_t *val,
    uint32_t len
)
{
    char buf[96];
    int n;

    (void)ctx;
    if (node->oid_len == 2U && node->oid[0] == CTL_KERN && node->oid[1] == KERN_HOSTNAME) {
        const char *s = (const char *)val;
        size_t slen = strlen(s);

        if (slen == 0U || slen > 63U) {
            return MIB_ERR_INVAL;
        }
        for (size_t i = 0U; i < slen; ++i) {
            if (s[i] == ' ' || s[i] == '\t' || s[i] == '/') {
                return MIB_ERR_INVAL;
            }
        }
        if (sethostname(s, slen) != 0) {
            return MIB_ERR_ACCES;
        }
        return MIB_OK;
    }
    if (node->oid_len == 2U && node->oid[0] == CTL_VM && node->oid[1] == VM_RECLAIM_LIMIT) {
        uint64_t qv = 0U;

        if (len != sizeof(qv)) {
            return MIB_ERR_INVAL;
        }
        memcpy(&qv, val, sizeof(qv));
        n = snprintf(buf, sizeof(buf), "%llu\n", (unsigned long long)qv);
        if (n <= 0 || !write_file_small("/proc/sys/vm/reclaim_limit", buf, (size_t)n)) {
            return MIB_ERR_ACCES;
        }
        return MIB_OK;
    }
    if (node->oid_len == 2U && node->oid[0] == CTL_VM && node->oid[1] == VM_ASLR) {
        int32_t iv = 0;

        if (len != sizeof(iv)) {
            return MIB_ERR_INVAL;
        }
        memcpy(&iv, val, sizeof(iv));
        n = snprintf(buf, sizeof(buf), "%d\n", (int)iv);
        if (n <= 0 || !write_file_small("/proc/sys/kernel/randomize_va_space", buf, (size_t)n)) {
            return MIB_ERR_ACCES;
        }
        return MIB_OK;
    }
    return MIB_OK;
}

static void mibd_populate_tree(struct mib_state *st)
{
    struct utsname un;
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    long open_max = sysconf(_SC_OPEN_MAX);

    static const int32_t oid_ostype[2] = {CTL_KERN, KERN_OSTYPE};
    static const int32_t oid_osrel[2] = {CTL_KERN, KERN_OSRELEASE};
    static const int32_t oid_osrev[2] = {CTL_KERN, KERN_OSREV};
    static const int32_t oid_ver[2] = {CTL_KERN, KERN_VERSION};
    static const int32_t oid_maxproc[2] = {CTL_KERN, KERN_MAXPROC};
    static const int32_t oid_maxfiles[2] = {CTL_KERN, KERN_MAXFILES};
    static const int32_t oid_hostname[2] = {CTL_KERN, KERN_HOSTNAME};
    static const int32_t oid_boottime[2] = {CTL_KERN, KERN_BOOTTIME};
    static const int32_t oid_mem_tot[2] = {CTL_VM, VM_MEM_TOTAL};
    static const int32_t oid_mem_free[2] = {CTL_VM, VM_MEM_FREE};
    static const int32_t oid_swap_tot[2] = {CTL_VM, VM_SWAP_TOTAL};
    static const int32_t oid_reclaim[2] = {CTL_VM, VM_RECLAIM_LIMIT};
    static const int32_t oid_aslr[2] = {CTL_VM, VM_ASLR};
    static const int32_t oid_mach[2] = {CTL_HW, HW_MACHINE};
    static const int32_t oid_arch[2] = {CTL_HW, HW_MACHINE_ARCH};
    static const int32_t oid_model[2] = {CTL_HW, HW_MODEL};
    static const int32_t oid_ncpu[2] = {CTL_HW, HW_NCPU};
    static const int32_t oid_pgsz[2] = {CTL_HW, HW_PAGESIZE};
    static const int32_t oid_phys[2] = {CTL_HW, HW_PHYSMEM64};
    static const int32_t oid_user[2] = {CTL_HW, HW_USERMEM64};
    static const int32_t oid_cspath[2] = {CTL_USER, USER_CS_PATH};
    static const int32_t oid_p2ver[2] = {CTL_USER, USER_POSIX2_VERSION};
    static const int32_t oid_rs_svc[2] = {CTL_MINIX, MINIX_RS_SERVICES};
    static const int32_t oid_dbg[2] = {CTL_MINIX, MINIX_DEBUG_LEVEL};
    static const int32_t oid_q[2] = {CTL_MINIX, MINIX_MIB_QUERIES};
    static const int32_t oid_u[2] = {CTL_MINIX, MINIX_MIB_UPDATES};
    static const int32_t oid_lu[2] = {CTL_MINIX, MINIX_MIB_LU_TRANSFERS};

    memset(&un, 0, sizeof(un));
    if (uname(&un) != 0) {
        strcpy(un.sysname, "micros");
        strcpy(un.release, "0.1.0");
        strcpy(un.machine, "riscv64");
        strcpy(un.nodename, "micros");
    }
    if (ncpu <= 0L) {
        ncpu = 1L;
    }
    if (open_max <= 0L) {
        open_max = 32L;
    }

    mib_init(st);
    (void)mib_register_string(st, oid_ostype, 2U, "kern.ostype", un.sysname, MIB_FLAG_READABLE, false);
    (void)mib_register_string(st, oid_osrel, 2U, "kern.osrelease", un.release, MIB_FLAG_READABLE, false);
    (void)mib_register_int(st, oid_osrev, 2U, "kern.osrev", 10000, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_string(st, oid_ver, 2U, "kern.version", "micros 0.1.0 riscv64", MIB_FLAG_READABLE, false);
    (void)mib_register_int(st, oid_maxproc, 2U, "kern.maxproc", 64, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_int(st, oid_maxfiles, 2U, "kern.maxfiles", (int32_t)open_max, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_string(
        st, oid_hostname, 2U, "kern.hostname", un.nodename,
        MIB_FLAG_READABLE | MIB_FLAG_WRITABLE, false
    );
    (void)mib_register_quad(st, oid_boottime, 2U, "kern.boottime", 0U, MIB_FLAG_READABLE, false, 0, 0, false);

    (void)mib_register_quad(st, oid_mem_tot, 2U, "vm.mem_total", 0U, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_quad(st, oid_mem_free, 2U, "vm.mem_free", 0U, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_quad(st, oid_swap_tot, 2U, "vm.swap_total", 0U, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_quad(
        st, oid_reclaim, 2U, "vm.reclaim_limit", 0U,
        MIB_FLAG_READABLE | MIB_FLAG_WRITABLE, true, 0, 65535, false
    );
    (void)mib_register_int(
        st, oid_aslr, 2U, "vm.aslr", 2,
        MIB_FLAG_READABLE | MIB_FLAG_WRITABLE, true, 0, 2, false
    );

    (void)mib_register_string(st, oid_mach, 2U, "hw.machine", un.machine, MIB_FLAG_READABLE, false);
    (void)mib_register_string(st, oid_arch, 2U, "hw.machine_arch", "riscv64", MIB_FLAG_READABLE, false);
    (void)mib_register_string(st, oid_model, 2U, "hw.model", "riscv-virtio,qemu", MIB_FLAG_READABLE, false);
    (void)mib_register_int(st, oid_ncpu, 2U, "hw.ncpu", (int32_t)ncpu, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_int(st, oid_pgsz, 2U, "hw.pagesize", 4096, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_quad(st, oid_phys, 2U, "hw.physmem64", 0U, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_quad(st, oid_user, 2U, "hw.usermem64", 0U, MIB_FLAG_READABLE, false, 0, 0, false);

    (void)mib_register_string(
        st, oid_cspath, 2U, "user.cs_path", "/usr/bin:/bin:/usr/sbin:/sbin", MIB_FLAG_READABLE, false
    );
    (void)mib_register_int(st, oid_p2ver, 2U, "user.posix2_version", 202405, MIB_FLAG_READABLE, false, 0, 0, false);

    (void)mib_register_int(st, oid_rs_svc, 2U, "minix.rs.services", 0, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_int(
        st, oid_dbg, 2U, "minix.debug_level", 0,
        MIB_FLAG_READABLE | MIB_FLAG_WRITABLE, true, 0, 10, true
    );
    (void)mib_register_quad(st, oid_q, 2U, "minix.mib.queries", 0U, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_quad(st, oid_u, 2U, "minix.mib.updates", 0U, MIB_FLAG_READABLE, false, 0, 0, false);
    (void)mib_register_int(st, oid_lu, 2U, "minix.mib.lu_transfers", 0, MIB_FLAG_READABLE, false, 0, 0, false);
}

static bool try_write_atomic_text(const char *path, const char *text, size_t len)
{
    char tmp[256];
    int tn;
    int fd;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    tn = snprintf(tmp, sizeof(tmp), "%s.%ld.tmp", path, (long)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) {
        return true;
    }
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return errno != EBUSY;
    }
    {
        ssize_t wn = write(fd, text, len);
        int saved_errno = errno;

        (void)close(fd);
        if (wn != (ssize_t)len) {
            (void)unlink(tmp);
            return saved_errno != EBUSY;
        }
    }
    if (rename(tmp, path) != 0) {
        int saved_errno = errno;

        (void)unlink(tmp);
        return saved_errno != EBUSY;
    }
    return true;
}

static bool try_write_pidfile(const char *path)
{
    char buf[32];
    int n;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    n = snprintf(buf, sizeof(buf), "%ld\n", (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return true;
    }
    return try_write_atomic_text(path, buf, (size_t)n);
}

static bool try_write_statefile(const char *path, const struct mib_state *st)
{
    char buf[192];
    int n;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    n = snprintf(
        buf,
        sizeof(buf),
        "pid=%ld nodes=%zu queries=%llu writes=%llu lu_transfers=%u lu_rollbacks=%u\n",
        (long)getpid(),
        st->node_count,
        (unsigned long long)st->query_count,
        (unsigned long long)st->write_count,
        (unsigned)st->lu_transfers,
        (unsigned)st->lu_rollbacks
    );
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return true;
    }
    return try_write_atomic_text(path, buf, (size_t)n);
}

static bool peer_is_host_root_admin(const struct ucred *cred)
{
    char path[64];
    const char *sb;
    const char *pl;
    char *end = NULL;
    unsigned long flags;
    unsigned long pledge;
    int pn;

    if (cred == NULL || cred->uid != 0 || cred->pid <= 0) {
        return false;
    }
    pn = snprintf(path, sizeof(path), "/proc/%ld/ns", (long)cred->pid);
    if (pn <= 0 || (size_t)pn >= sizeof(path)
        || !read_file_small(path, g_proc_buf, sizeof(g_proc_buf))) {
        return false;
    }
    if (strcmp(g_proc_buf, "uts:[0]\npid:[0]\nmnt:[0]\nnet:[0]\n") != 0) {
        return false;
    }
    pn = snprintf(path, sizeof(path), "/proc/%ld/status", (long)cred->pid);
    if (pn <= 0 || (size_t)pn >= sizeof(path)
        || !read_file_small(path, g_proc_buf, sizeof(g_proc_buf))) {
        return false;
    }
    sb = strstr(g_proc_buf, "\nSandbox:\tflags=0x");
    if (sb == NULL) {
        return false;
    }
    flags = strtoul(sb + 18, &end, 16);
    if (end == sb + 18 || strncmp(end, " pledge=0x", 10U) != 0) {
        return false;
    }
    pl = end + 10;
    pledge = strtoul(pl, &end, 16);
    if (end == pl) {
        return false;
    }
    if ((flags & SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U && (pledge & SANDBOX_PLEDGE_ADMIN) == 0U) {
        return false;
    }
    return true;
}

static bool read_full(int fd, void *buf, size_t len, int timeout_ms)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0U;

    while (got < len) {
        struct pollfd pfd;
        int pr;
        ssize_t n;

        if (sef_lu_requested()) {
            return false;
        }
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        pr = poll(&pfd, 1, timeout_ms);
        if (pr <= 0 || (pfd.revents & (POLLERR | POLLNVAL)) != 0) {
            return false;
        }
        n = recv(fd, p + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR && !sef_lu_requested()) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        got += (size_t)n;
    }
    return true;
}

static bool write_full(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0U;

    while (sent < len) {
        struct pollfd pfd;
        int pr;
        ssize_t n;

        if (sef_lu_requested()) {
            return false;
        }
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        pr = poll(&pfd, 1, 250);
        if (pr <= 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            return false;
        }
        n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR && !sef_lu_requested()) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

static int mibd_bind_socket(const char *sock_path)
{
    struct sockaddr_un sun;
    int fd;

    (void)unlink(sock_path);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    strncpy(sun.sun_path, sock_path, sizeof(sun.sun_path) - 1U);
    if (bind(fd, (const struct sockaddr *)&sun, (socklen_t)sizeof(sun)) != 0) {
        (void)close(fd);
        return -1;
    }
    (void)chmod(sock_path, 0666);
    if (listen(fd, 8) != 0) {
        (void)close(fd);
        (void)unlink(sock_path);
        return -1;
    }
    return fd;
}

static void mibd_handle_client(int cfd, struct mib_state *st, const struct mib_ops *ops)
{
    struct ucred cred;
    socklen_t cred_len = (socklen_t)sizeof(cred);
    bool is_root = false;

    memset(&cred, 0, sizeof(cred));
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == 0
        && cred_len == (socklen_t)sizeof(cred)) {
        is_root = peer_is_host_root_admin(&cred);
    }
    for (unsigned count = 0U; count < 64U && !sef_lu_requested(); ++count) {
        int wait_ms = count == 0U ? 250 : 50;

        if (!read_full(cfd, &g_client_req, sizeof(g_client_req), wait_ms)) {
            break;
        }
        mib_handle_request(st, ops, &g_client_req, is_root, &g_client_resp);
        if (!write_full(cfd, &g_client_resp, sizeof(g_client_resp))) {
            break;
        }
    }
}

int main(int argc, char **argv)
{
    const char *pidfile = NULL;
    const char *statefile = NULL;
    const char *sock_path = MIB_SOCKET_PATH;
    struct mib_ops ops = {
        .context = &g_mib,
        .on_read = mibd_on_read,
        .on_write = mibd_on_write,
    };
    int listen_fd = -1;
    bool pidfile_written = false;
    bool statefile_written = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else if (strcmp(argv[i], "-S") == 0 && i + 1 < argc) {
            statefile = argv[++i];
        } else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
            sock_path = argv[++i];
        }
    }

    (void)signal(SIGPIPE, SIG_IGN);
    (void)sef_lu_init();
    mibd_populate_tree(&g_mib);

    if (sef_lu_is_candidate()) {
        size_t rx_len = 0U;
        uint32_t rx_ver = 0U;

        memset(&g_lu_buf, 0, sizeof(g_lu_buf));
        if (!sef_lu_receive_state(&g_lu_buf, sizeof(g_lu_buf), &rx_len, &rx_ver)) {
            return 20;
        }
        if (rx_len != 0U) {
            if (rx_len != sizeof(g_lu_buf) || rx_ver != MIB_LU_VERSION
                || !mib_restore_lu_state(&g_mib, &g_lu_buf)) {
                (void)sef_lu_commit(false, 21U);
                return 21;
            }
        }
        listen_fd = mibd_bind_socket(sock_path);
        if (listen_fd < 0) {
            (void)sef_lu_commit(false, 22U);
            return 22;
        }
        if (!sef_lu_commit(true, 0U)) {
            (void)close(listen_fd);
            (void)unlink(sock_path);
            return 23;
        }
    } else {
        listen_fd = mibd_bind_socket(sock_path);
        if (listen_fd < 0) {
            return 14;
        }
    }

    statefile_written = try_write_statefile(statefile, &g_mib);
    pidfile_written = try_write_pidfile(pidfile);

    for (;;) {
        struct pollfd pfd;
        int pr;

        if (sef_lu_requested()) {
            enum sef_lu_outcome outcome = SEF_LU_NONE;
            bool handoff_ok;

            sef_lu_clear_request();
            if (listen_fd >= 0) {
                (void)close(listen_fd);
                listen_fd = -1;
            }
            (void)unlink(sock_path);
            mib_save_lu_state(&g_mib, &g_lu_buf);
            handoff_ok = sef_lu_handoff(&g_lu_buf, sizeof(g_lu_buf), MIB_LU_VERSION, &outcome);
            if (handoff_ok && outcome == SEF_LU_COMMITTED) {
                return 0;
            }
            if (handoff_ok && outcome == SEF_LU_ROLLBACK) {
                ++g_mib.lu_rollbacks;
            }
            listen_fd = mibd_bind_socket(sock_path);
            if (listen_fd < 0) {
                return 14;
            }
            statefile_written = try_write_statefile(statefile, &g_mib);
            pidfile_written = try_write_pidfile(pidfile);
            continue;
        }

        if (!statefile_written) {
            statefile_written = try_write_statefile(statefile, &g_mib);
        }
        if (!pidfile_written) {
            pidfile_written = try_write_pidfile(pidfile);
        }

        pfd.fd = listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        pr = poll(&pfd, 1, 50);
        if (pr > 0 && (pfd.revents & POLLIN) != 0) {
            int cfd = accept(listen_fd, NULL, NULL);

            if (cfd >= 0) {
                mibd_handle_client(cfd, &g_mib, &ops);
                (void)close(cfd);
                statefile_written = try_write_statefile(statefile, &g_mib);
            }
        }
    }
}

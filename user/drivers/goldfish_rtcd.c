#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "micros/device_control.h"
#include "micros/goldfish_rtc.h"
#include "micros/runtime.h"
#include "micros/sef.h"
#include "micros/syscall_abi.h"

/*
 * Dynamic RS-supervised pure user-space google,goldfish-rtc hardware wall-clock
 * driver (/sbin/goldfish-rtcd, ADR-0270). Maps the FDT-discovered RTC MMIO page
 * via DEVICE_CONTROL, syncs PM CLOCK_REALTIME via POSIX clock_settime(), and
 * supports SEF Live Update with state transfer and automatic rollback (ADR-0269).
 */
#define GOLDFISH_RTC_LU_MAGIC UINT32_C(0x5254434c)
#define GOLDFISH_RTC_LU_VERSION UINT32_C(1)
/* Sanity floor: 2020-01-01T00:00:00Z in nanoseconds. */
#define GOLDFISH_RTC_MIN_VALID_NS (UINT64_C(1577836800) * UINT64_C(1000000000))

struct goldfish_rtc_lu_state {
    uint32_t magic;
    uint32_t version;
    uint64_t sync_count;
    uint64_t last_rtc_ns;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
};

static inline void rtc_mmio_fence(void)
{
#if defined(__riscv)
    __asm__ volatile("fence iorw, iorw" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

static uint32_t rtc_user_read32(void *ctx, uint32_t offset)
{
    uintptr_t base = (uintptr_t)ctx;
    volatile uint32_t *reg = (volatile uint32_t *)(base + (uintptr_t)offset);
    uint32_t v;

    rtc_mmio_fence();
    v = *reg;
    rtc_mmio_fence();
    return v;
}

static void rtc_user_write32(void *ctx, uint32_t offset, uint32_t value)
{
    uintptr_t base = (uintptr_t)ctx;
    volatile uint32_t *reg = (volatile uint32_t *)(base + (uintptr_t)offset);

    rtc_mmio_fence();
    *reg = value;
    rtc_mmio_fence();
}

static void sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000L;
    ts.tv_nsec = (ms % 1000L) * 1000000L;
    (void)nanosleep(&ts, NULL);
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

static bool try_write_statefile(const char *path, const struct goldfish_rtc_lu_state *st)
{
    char buf[160];
    int n;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    n = snprintf(
        buf,
        sizeof(buf),
        "pid=%ld syncs=%llu epoch_sec=%llu lu_transfers=%u lu_rollbacks=%u\n",
        (long)getpid(),
        (unsigned long long)st->sync_count,
        (unsigned long long)(st->last_rtc_ns / UINT64_C(1000000000)),
        (unsigned)st->lu_transfers,
        (unsigned)st->lu_rollbacks
    );
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return true;
    }
    return try_write_atomic_text(path, buf, (size_t)n);
}

static int rtcd_hw_attach(uint64_t *mapped_va_out, struct goldfish_rtc_ops *ops_out)
{
    struct device_policy_spec policy;
    struct device_mmio_map_request map_req;
    bool got_policy = false;
    uint64_t mapped_va = 0U;

    for (int attempt = 0; attempt < 500; ++attempt) {
        memset(&policy, 0, sizeof(policy));
        if (
            micros_runtime_device_query_policy(&policy) == SYSCALL_ABI_OK
            && policy.window_count != 0U
        ) {
            got_policy = true;
            break;
        }
        sleep_ms(1L);
    }
    if (!got_policy || policy.window_count == 0U) {
        return 10;
    }

    memset(&map_req, 0, sizeof(map_req));
    map_req.version = DEVICE_CONTROL_VERSION;
    map_req.physical_base = policy.windows[0].physical_base;
    map_req.length = policy.windows[0].length;
    map_req.quiesce_offset = policy.windows[0].quiesce_offset;
    map_req.quiesce_value = policy.windows[0].quiesce_value;
    {
        micros_runtime_result_t map_rc = SYSCALL_ABI_STATE;

        for (int attempt = 0; attempt < 200; ++attempt) {
            map_rc = micros_runtime_device_mmio_map(&map_req, &mapped_va);
            if (map_rc == SYSCALL_ABI_OK || map_rc != SYSCALL_ABI_STATE) {
                break;
            }
            sleep_ms(1L);
        }
        if (map_rc != SYSCALL_ABI_OK) {
            return 11;
        }
    }

    *mapped_va_out = mapped_va;
    ops_out->context = (void *)(uintptr_t)mapped_va;
    ops_out->read32 = rtc_user_read32;
    ops_out->write32 = rtc_user_write32;
    return 0;
}

static void rtcd_hw_detach(uint64_t *mapped_va)
{
    if (*mapped_va != 0U) {
        (void)micros_runtime_device_mmio_unmap(*mapped_va);
        *mapped_va = 0U;
    }
}

static bool rtcd_sync_realtime(
    const struct goldfish_rtc_ops *ops,
    struct goldfish_rtc_lu_state *st
)
{
    uint64_t rtc_ns = 0U;
    struct timespec ts;

    if (!goldfish_rtc_read_ns(ops, &rtc_ns) || rtc_ns == 0U) {
        return false;
    }
    ts.tv_sec = (time_t)(rtc_ns / UINT64_C(1000000000));
    ts.tv_nsec = (long)(rtc_ns % UINT64_C(1000000000));
    if (clock_settime(CLOCK_REALTIME, &ts) != 0) {
        return false;
    }
    st->last_rtc_ns = rtc_ns;
    ++st->sync_count;
    return true;
}

int main(int argc, char **argv)
{
    const char *pidfile = NULL;
    const char *statefile = NULL;
    bool once = false;
    uint64_t mapped_va = 0U;
    struct goldfish_rtc_ops ops;
    struct goldfish_rtc_lu_state st;
    bool pidfile_written = false;
    bool statefile_written = false;
    int rc;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else if (strcmp(argv[i], "-S") == 0 && i + 1 < argc) {
            statefile = argv[++i];
        } else if (strcmp(argv[i], "--once") == 0) {
            once = true;
        }
    }

    (void)sef_lu_init();
    memset(&st, 0, sizeof(st));
    st.magic = GOLDFISH_RTC_LU_MAGIC;
    st.version = GOLDFISH_RTC_LU_VERSION;

    if (sef_lu_is_candidate()) {
        struct goldfish_rtc_lu_state rx;
        size_t rx_len = 0U;
        uint32_t rx_ver = 0U;
        uint64_t probe_ns = 0U;

        memset(&rx, 0, sizeof(rx));
        if (!sef_lu_receive_state(&rx, sizeof(rx), &rx_len, &rx_ver)) {
            return 20;
        }
        if (rx_len != 0U) {
            if (
                rx_len != sizeof(rx)
                || rx_ver != GOLDFISH_RTC_LU_VERSION
                || rx.magic != GOLDFISH_RTC_LU_MAGIC
                || rx.version != GOLDFISH_RTC_LU_VERSION
            ) {
                (void)sef_lu_commit(false, 1U);
                return 21;
            }
            st = rx;
            ++st.lu_transfers;
        }
        rc = rtcd_hw_attach(&mapped_va, &ops);
        if (rc != 0) {
            (void)sef_lu_commit(false, (uint32_t)rc);
            return 22;
        }
        /* Prove real goldfish-rtc hardware returns a sane post-2020 epoch before committing. */
        if (!goldfish_rtc_read_ns(&ops, &probe_ns) || probe_ns < GOLDFISH_RTC_MIN_VALID_NS) {
            rtcd_hw_detach(&mapped_va);
            (void)sef_lu_commit(false, 23U);
            return 23;
        }
        if (!sef_lu_commit(true, 0U)) {
            rtcd_hw_detach(&mapped_va);
            return 24;
        }
    } else {
        rc = rtcd_hw_attach(&mapped_va, &ops);
        if (rc != 0) {
            return rc;
        }
    }

    (void)goldfish_rtc_disable_alarm(&ops);
    if (!rtcd_sync_realtime(&ops, &st)) {
        rtcd_hw_detach(&mapped_va);
        return 14;
    }
    statefile_written = try_write_statefile(statefile, &st);
    pidfile_written = try_write_pidfile(pidfile);
    if (once) {
        rtcd_hw_detach(&mapped_va);
        return 0;
    }

    for (unsigned ticks = 0U; ; ++ticks) {
        if (sef_lu_requested()) {
            enum sef_lu_outcome outcome = SEF_LU_NONE;
            bool handoff_ok;

            sef_lu_clear_request();
            rtcd_hw_detach(&mapped_va);
            handoff_ok = sef_lu_handoff(&st, sizeof(st), GOLDFISH_RTC_LU_VERSION, &outcome);
            if (handoff_ok && outcome == SEF_LU_COMMITTED) {
                return 0;
            }
            if (handoff_ok && outcome == SEF_LU_ROLLBACK) {
                ++st.lu_rollbacks;
            }
            rc = rtcd_hw_attach(&mapped_va, &ops);
            if (rc != 0) {
                return rc;
            }
            statefile_written = try_write_statefile(statefile, &st);
            pidfile_written = try_write_pidfile(pidfile);
            continue;
        }
        if (!statefile_written) {
            statefile_written = try_write_statefile(statefile, &st);
        }
        if (!pidfile_written) {
            pidfile_written = try_write_pidfile(pidfile);
        }
        /* Re-sync CLOCK_REALTIME from hardware RTC every ~5 seconds to correct drift. */
        if (ticks >= 100U) {
            ticks = 0U;
            if (rtcd_sync_realtime(&ops, &st)) {
                statefile_written = try_write_statefile(statefile, &st);
            }
        }
        if (!sef_lu_requested()) {
            sleep_ms(50L);
        }
    }
}

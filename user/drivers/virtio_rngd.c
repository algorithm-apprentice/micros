#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "lib/virtio/virtio_mmio_user.h"
#include "lib/virtio/virtio_rng.h"
#include "micros/device_control.h"
#include "micros/platform_control.h"
#include "micros/runtime.h"
#include "micros/sef.h"
#include "micros/syscall_abi.h"

/*
 * Dynamic RS-supervised pure user-space VirtIO-RNG hardware driver (/sbin/virtio-rngd).
 * Runs as an ordinary APPLICATION process consuming zero bootstrap manifest slots (ADR-0265)
 * and supports SEF Live Update with state transfer and automatic rollback (ADR-0269).
 */
#define VIRTIO_RNG_LU_MAGIC UINT32_C(0x524e474c)
#define VIRTIO_RNG_LU_VERSION UINT32_C(1)

struct virtio_rng_lu_state {
    uint32_t magic;
    uint32_t version;
    uint64_t total_refills;
    uint64_t total_bytes_fed;
    uint32_t lu_transfers;
    uint32_t lu_rollbacks;
};

static uint8_t rng_dma_raw[sizeof(struct virtio_rng_dma) + VIRTIO_DMA_PAGE_SIZE];

static void sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000L;
    ts.tv_nsec = (ms % 1000L) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static void wipe_volatile(void *dst, size_t len)
{
    volatile uint8_t *b = (volatile uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        b[i] = 0U;
    }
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

static bool try_write_statefile(const char *path, const struct virtio_rng_lu_state *st)
{
    char buf[160];
    int n;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    n = snprintf(
        buf,
        sizeof(buf),
        "pid=%ld refills=%llu bytes_fed=%llu lu_transfers=%u lu_rollbacks=%u\n",
        (long)getpid(),
        (unsigned long long)st->total_refills,
        (unsigned long long)st->total_bytes_fed,
        (unsigned)st->lu_transfers,
        (unsigned)st->lu_rollbacks
    );
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        return true;
    }
    return try_write_atomic_text(path, buf, (size_t)n);
}

static int rngd_hw_attach(
    struct device_policy_spec *policy_out,
    uint64_t *mapped_va_out,
    struct virtio_rng_dma *dma,
    struct virtio_dma_region *dma_reg_out,
    struct virtio_mmio_ops *ops_out,
    struct virtio_rng_device *dev_out
)
{
    struct device_mmio_map_request map_req;
    bool got_policy = false;
    uint64_t mapped_va = 0U;

    /* Wait briefly for RS to finish installing DEVICE_CONTROL policy on 4-hart SMP. */
    for (int attempt = 0; attempt < 500; ++attempt) {
        memset(policy_out, 0, sizeof(*policy_out));
        if (
            micros_runtime_device_query_policy(policy_out) == SYSCALL_ABI_OK
            && policy_out->window_count != 0U
            && policy_out->max_dma_pages != 0U
        ) {
            got_policy = true;
            break;
        }
        sleep_ms(1L);
    }
    if (!got_policy || policy_out->window_count == 0U || policy_out->max_dma_pages == 0U) {
        return 10;
    }

    memset(&map_req, 0, sizeof(map_req));
    map_req.version = DEVICE_CONTROL_VERSION;
    map_req.physical_base = policy_out->windows[0].physical_base;
    map_req.length = policy_out->windows[0].length;
    map_req.quiesce_offset = policy_out->windows[0].quiesce_offset;
    map_req.quiesce_value = policy_out->windows[0].quiesce_value;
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

    memset(dma, 0, sizeof(*dma));
    memset(dma_reg_out, 0, sizeof(*dma_reg_out));
    dma_reg_out->va_base = (uintptr_t)dma;
    dma_reg_out->page_count = sizeof(*dma) / VIRTIO_DMA_PAGE_SIZE;
    if (
        micros_runtime_device_dma_pin(
            dma_reg_out->va_base, dma_reg_out->page_count, dma_reg_out->pas
        ) != SYSCALL_ABI_OK
    ) {
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        return 12;
    }

    *ops_out = virtio_user_make_ops(dma_reg_out);
    if (
        !virtio_rng_init_mapped(
            dev_out,
            dma,
            ops_out,
            (uintptr_t)mapped_va,
            0U,
            policy_out->windows[0].irq_source
        )
    ) {
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        (void)micros_runtime_device_dma_unpin(dma_reg_out->va_base, dma_reg_out->page_count);
        return 13;
    }
    *mapped_va_out = mapped_va;
    return 0;
}

static void rngd_hw_detach(
    struct virtio_rng_device *dev,
    const struct virtio_mmio_ops *ops,
    uint64_t *mapped_va,
    struct virtio_dma_region *dma_reg
)
{
    if (*mapped_va != 0U) {
        virtio_rng_quiesce(dev, ops);
        (void)micros_runtime_device_mmio_unmap(*mapped_va);
        *mapped_va = 0U;
    }
    if (dma_reg->page_count != 0U) {
        (void)micros_runtime_device_dma_unpin(dma_reg->va_base, dma_reg->page_count);
        dma_reg->page_count = 0U;
    }
}

static int rngd_open_driver_pipe(void)
{
    int fd = open("/proc/rng_driver", O_RDWR);
    uint8_t probe_need[4];
    bool authed = false;

    if (fd < 0) {
        return -1;
    }
    for (int attempt = 0; attempt < 500; ++attempt) {
        if (read(fd, probe_need, sizeof(probe_need)) == (ssize_t)sizeof(probe_need)) {
            authed = true;
            break;
        }
        sleep_ms(1L);
    }
    if (!authed) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

int main(int argc, char **argv)
{
    const char *pidfile = NULL;
    const char *statefile = NULL;
    struct device_policy_spec policy;
    struct virtio_dma_region dma_reg;
    struct virtio_mmio_ops ops;
    struct virtio_rng_dma *dma;
    struct virtio_rng_device dev;
    struct virtio_rng_lu_state st;
    uint64_t mapped_va = 0U;
    bool pidfile_written = false;
    bool statefile_written = false;
    int drv_fd = -1;
    int rc;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else if (strcmp(argv[i], "-S") == 0 && i + 1 < argc) {
            statefile = argv[++i];
        }
    }

    (void)sef_lu_init();
    memset(&st, 0, sizeof(st));
    st.magic = VIRTIO_RNG_LU_MAGIC;
    st.version = VIRTIO_RNG_LU_VERSION;
    dma = (struct virtio_rng_dma *)virtio_align_page(rng_dma_raw);
    memset(&dma_reg, 0, sizeof(dma_reg));

    if (sef_lu_is_candidate()) {
        struct virtio_rng_lu_state rx;
        size_t rx_len = 0U;
        uint32_t rx_ver = 0U;
        uint8_t probe[16];

        memset(&rx, 0, sizeof(rx));
        if (!sef_lu_receive_state(&rx, sizeof(rx), &rx_len, &rx_ver)) {
            return 20;
        }
        if (rx_len != 0U) {
            if (
                rx_len != sizeof(rx)
                || rx_ver != VIRTIO_RNG_LU_VERSION
                || rx.magic != VIRTIO_RNG_LU_MAGIC
                || rx.version != VIRTIO_RNG_LU_VERSION
            ) {
                (void)sef_lu_commit(false, 1U);
                return 21;
            }
            st = rx;
            ++st.lu_transfers;
        }
        rc = rngd_hw_attach(&policy, &mapped_va, dma, &dma_reg, &ops, &dev);
        if (rc != 0) {
            (void)sef_lu_commit(false, (uint32_t)rc);
            return 22;
        }
        /* Prove real VirtIO-RNG hardware produces entropy before committing DS rotation. */
        if (!virtio_rng_read_bytes(&dev, &ops, probe, sizeof(probe))) {
            wipe_volatile(probe, sizeof(probe));
            rngd_hw_detach(&dev, &ops, &mapped_va, &dma_reg);
            (void)sef_lu_commit(false, 23U);
            return 23;
        }
        wipe_volatile(probe, sizeof(probe));
        if (!sef_lu_commit(true, 0U)) {
            rngd_hw_detach(&dev, &ops, &mapped_va, &dma_reg);
            return 24;
        }
    } else {
        rc = rngd_hw_attach(&policy, &mapped_va, dma, &dma_reg, &ops, &dev);
        if (rc != 0) {
            return rc;
        }
    }

    drv_fd = rngd_open_driver_pipe();
    if (drv_fd < 0) {
        rngd_hw_detach(&dev, &ops, &mapped_va, &dma_reg);
        return 14;
    }

    /* Pre-fill VFS dynamic RNG pool before signalling readiness via pidfile/statefile. */
    {
        uint8_t buf[PLATFORM_ENTROPY_MAX_BYTES];

        for (int round = 0; round < 8 && !sef_lu_requested(); ++round) {
            uint8_t need_bytes[4];
            uint32_t need;

            if (read(drv_fd, need_bytes, sizeof(need_bytes)) != (ssize_t)sizeof(need_bytes)) {
                break;
            }
            need = (uint32_t)need_bytes[0]
                | ((uint32_t)need_bytes[1] << 8)
                | ((uint32_t)need_bytes[2] << 16)
                | ((uint32_t)need_bytes[3] << 24);
            if (need == 0U) {
                break;
            }
            if (need > sizeof(buf)) {
                need = sizeof(buf);
            }
            if (!virtio_rng_read_bytes(&dev, &ops, buf, need)) {
                wipe_volatile(buf, sizeof(buf));
                (void)close(drv_fd);
                rngd_hw_detach(&dev, &ops, &mapped_va, &dma_reg);
                return 15;
            }
            if (write(drv_fd, buf, need) == (ssize_t)need) {
                ++st.total_refills;
                st.total_bytes_fed += (uint64_t)need;
            }
            wipe_volatile(buf, sizeof(buf));
        }
    }
    statefile_written = try_write_statefile(statefile, &st);
    pidfile_written = try_write_pidfile(pidfile);

    for (;;) {
        uint8_t need_bytes[4];
        uint8_t buf[PLATFORM_ENTROPY_MAX_BYTES];
        ssize_t n;

        if (sef_lu_requested()) {
            enum sef_lu_outcome outcome = SEF_LU_NONE;
            bool handoff_ok;

            sef_lu_clear_request();
            if (drv_fd >= 0) {
                (void)close(drv_fd);
                drv_fd = -1;
            }
            rngd_hw_detach(&dev, &ops, &mapped_va, &dma_reg);
            handoff_ok = sef_lu_handoff(&st, sizeof(st), VIRTIO_RNG_LU_VERSION, &outcome);
            if (handoff_ok && outcome == SEF_LU_COMMITTED) {
                return 0;
            }
            /* Automatic rollback (or spurious SIGUSR2): re-attach hardware and keep serving. */
            if (handoff_ok && outcome == SEF_LU_ROLLBACK) {
                ++st.lu_rollbacks;
            }
            rc = rngd_hw_attach(&policy, &mapped_va, dma, &dma_reg, &ops, &dev);
            if (rc != 0) {
                return rc;
            }
            drv_fd = rngd_open_driver_pipe();
            if (drv_fd < 0) {
                rngd_hw_detach(&dev, &ops, &mapped_va, &dma_reg);
                return 14;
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
        n = read(drv_fd, need_bytes, sizeof(need_bytes));

        if (n == (ssize_t)sizeof(need_bytes)) {
            uint32_t need = (uint32_t)need_bytes[0]
                | ((uint32_t)need_bytes[1] << 8)
                | ((uint32_t)need_bytes[2] << 16)
                | ((uint32_t)need_bytes[3] << 24);
            bool fed_any = false;

            while (need > 0U && !sef_lu_requested()) {
                uint32_t chunk = need > sizeof(buf) ? (uint32_t)sizeof(buf) : need;

                if (!virtio_rng_read_bytes(&dev, &ops, buf, chunk)) {
                    wipe_volatile(buf, sizeof(buf));
                    (void)close(drv_fd);
                    rngd_hw_detach(&dev, &ops, &mapped_va, &dma_reg);
                    return 16;
                }
                if (write(drv_fd, buf, chunk) != (ssize_t)chunk) {
                    int saved_errno = errno;

                    wipe_volatile(buf, sizeof(buf));
                    if (saved_errno == EINTR && sef_lu_requested()) {
                        break;
                    }
                    (void)close(drv_fd);
                    rngd_hw_detach(&dev, &ops, &mapped_va, &dma_reg);
                    return 17;
                }
                ++st.total_refills;
                st.total_bytes_fed += (uint64_t)chunk;
                fed_any = true;
                wipe_volatile(buf, sizeof(buf));
                if (read(drv_fd, need_bytes, sizeof(need_bytes)) != (ssize_t)sizeof(need_bytes)) {
                    break;
                }
                need = (uint32_t)need_bytes[0]
                    | ((uint32_t)need_bytes[1] << 8)
                    | ((uint32_t)need_bytes[2] << 16)
                    | ((uint32_t)need_bytes[3] << 24);
            }
            if (fed_any) {
                statefile_written = try_write_statefile(statefile, &st);
            }
        }
        if (!sef_lu_requested()) {
            sleep_ms(10L);
        }
    }
}

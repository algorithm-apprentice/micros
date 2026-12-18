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
#include "micros/syscall_abi.h"

/*
 * Dynamic RS-supervised pure user-space VirtIO-RNG hardware driver (/sbin/virtio-rngd).
 * Runs as an ordinary APPLICATION process consuming zero bootstrap manifest slots (ADR-0265).
 */
static uint8_t rng_dma_raw[sizeof(struct micros_virtio_rng_dma) + MICROS_VIRTIO_DMA_PAGE_SIZE];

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

static bool try_write_pidfile(const char *path)
{
    char tmp[256];
    char buf[32];
    int tn;
    int n;
    int fd;

    if (path == NULL || path[0] == '\0') {
        return true;
    }
    n = snprintf(buf, sizeof(buf), "%ld\n", (long)getpid());
    tn = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n <= 0 || (size_t)n >= sizeof(buf) || tn <= 0 || (size_t)tn >= sizeof(tmp)) {
        return true;
    }
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return errno != EBUSY;
    }
    {
        ssize_t wn = write(fd, buf, (size_t)n);
        int saved_errno = errno;

        (void)close(fd);
        if (wn != (ssize_t)n) {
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

int main(int argc, char **argv)
{
    const char *pidfile = NULL;
    struct micros_device_policy_spec policy;
    struct micros_device_mmio_map_request map_req;
    struct micros_virtio_dma_region dma_reg;
    struct micros_virtio_mmio_ops ops;
    struct micros_virtio_rng_dma *dma;
    struct micros_virtio_rng_device dev;
    uint64_t mapped_va = 0U;
    bool got_policy = false;
    bool pidfile_written = false;
    int drv_fd = -1;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        }
    }

    /* Wait briefly for RS to finish installing DEVICE_CONTROL policy on 4-hart SMP. */
    for (int attempt = 0; attempt < 500; ++attempt) {
        memset(&policy, 0, sizeof(policy));
        if (
            micros_runtime_device_query_policy(&policy) == MICROS_SYSCALL_ABI_OK
            && policy.window_count != 0U
            && policy.max_dma_pages != 0U
        ) {
            got_policy = true;
            break;
        }
        sleep_ms(1L);
    }
    if (!got_policy || policy.window_count == 0U || policy.max_dma_pages == 0U) {
        return 10;
    }

    memset(&map_req, 0, sizeof(map_req));
    map_req.version = MICROS_DEVICE_CONTROL_VERSION;
    map_req.physical_base = policy.windows[0].physical_base;
    map_req.length = policy.windows[0].length;
    map_req.quiesce_offset = policy.windows[0].quiesce_offset;
    map_req.quiesce_value = policy.windows[0].quiesce_value;
    {
        micros_runtime_result_t map_rc = MICROS_SYSCALL_ABI_STATE;

        for (int attempt = 0; attempt < 200; ++attempt) {
            map_rc = micros_runtime_device_mmio_map(&map_req, &mapped_va);
            if (map_rc == MICROS_SYSCALL_ABI_OK) {
                break;
            }
            if (map_rc != MICROS_SYSCALL_ABI_STATE) {
                break;
            }
            sleep_ms(1L);
        }
        if (map_rc != MICROS_SYSCALL_ABI_OK) {
            return 11;
        }
    }

    dma = (struct micros_virtio_rng_dma *)micros_virtio_align_page(rng_dma_raw);
    memset(dma, 0, sizeof(*dma));
    memset(&dma_reg, 0, sizeof(dma_reg));
    dma_reg.va_base = (uintptr_t)dma;
    dma_reg.page_count = sizeof(*dma) / MICROS_VIRTIO_DMA_PAGE_SIZE;
    if (
        micros_runtime_device_dma_pin(dma_reg.va_base, dma_reg.page_count, dma_reg.pas)
            != MICROS_SYSCALL_ABI_OK
    ) {
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        return 12;
    }

    ops = micros_virtio_user_make_ops(&dma_reg);
    if (
        !micros_virtio_rng_init_mapped(
            &dev,
            dma,
            &ops,
            (uintptr_t)mapped_va,
            0U,
            policy.windows[0].irq_source
        )
    ) {
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        (void)micros_runtime_device_dma_unpin(dma_reg.va_base, dma_reg.page_count);
        return 13;
    }

    /* Wait briefly for RS DS publication of "service.rng" before initial read succeeds. */
    drv_fd = open("/proc/rng_driver", O_RDWR);
    if (drv_fd < 0) {
        micros_virtio_rng_quiesce(&dev, &ops);
        (void)micros_runtime_device_mmio_unmap(mapped_va);
        (void)micros_runtime_device_dma_unpin(dma_reg.va_base, dma_reg.page_count);
        return 14;
    }
    {
        uint8_t probe_need[4];
        bool authed = false;

        for (int attempt = 0; attempt < 500; ++attempt) {
            if (read(drv_fd, probe_need, sizeof(probe_need)) == (ssize_t)sizeof(probe_need)) {
                authed = true;
                break;
            }
            sleep_ms(1L);
        }
        if (!authed) {
            (void)close(drv_fd);
            micros_virtio_rng_quiesce(&dev, &ops);
            (void)micros_runtime_device_mmio_unmap(mapped_va);
            (void)micros_runtime_device_dma_unpin(dma_reg.va_base, dma_reg.page_count);
            return 14;
        }
    }

    /* Pre-fill VFS dynamic RNG pool before signalling readiness via pidfile. */
    {
        uint8_t buf[MICROS_PLATFORM_ENTROPY_MAX_BYTES];

        for (int round = 0; round < 8; ++round) {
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
            if (!micros_virtio_rng_read_bytes(&dev, &ops, buf, need)) {
                wipe_volatile(buf, sizeof(buf));
                return 15;
            }
            (void)write(drv_fd, buf, need);
            wipe_volatile(buf, sizeof(buf));
        }
    }
    pidfile_written = try_write_pidfile(pidfile);

    for (;;) {
        uint8_t need_bytes[4];
        uint8_t buf[MICROS_PLATFORM_ENTROPY_MAX_BYTES];
        ssize_t n;

        if (!pidfile_written) {
            pidfile_written = try_write_pidfile(pidfile);
        }
        n = read(drv_fd, need_bytes, sizeof(need_bytes));

        if (n == (ssize_t)sizeof(need_bytes)) {
            uint32_t need = (uint32_t)need_bytes[0]
                | ((uint32_t)need_bytes[1] << 8)
                | ((uint32_t)need_bytes[2] << 16)
                | ((uint32_t)need_bytes[3] << 24);

            while (need > 0U) {
                uint32_t chunk = need > sizeof(buf) ? (uint32_t)sizeof(buf) : need;

                if (!micros_virtio_rng_read_bytes(&dev, &ops, buf, chunk)) {
                    wipe_volatile(buf, sizeof(buf));
                    return 16;
                }
                if (write(drv_fd, buf, chunk) != (ssize_t)chunk) {
                    wipe_volatile(buf, sizeof(buf));
                    return 17;
                }
                wipe_volatile(buf, sizeof(buf));
                if (read(drv_fd, need_bytes, sizeof(need_bytes)) != (ssize_t)sizeof(need_bytes)) {
                    break;
                }
                need = (uint32_t)need_bytes[0]
                    | ((uint32_t)need_bytes[1] << 8)
                    | ((uint32_t)need_bytes[2] << 16)
                    | ((uint32_t)need_bytes[3] << 24);
            }
        }
        sleep_ms(10L);
    }
}

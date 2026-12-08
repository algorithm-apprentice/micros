#include "lib/runtime/raw_syscall.h"
#include "micros/blk.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/ipc.h"
#include "micros/irq.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"
#include "micros/tty.h"
#include "tests/qemu/irq_routing_protocol.h"

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;

static uint8_t sector_buf[MICROS_BLK_SECTOR_SIZE];
static struct micros_blk_device_info blk_info;
static uint32_t blk_irq_source;
static micros_irq_hook_t blk_hook;
static uint64_t latched_irq_events;
static uint32_t irq_notify_count;
static volatile uint64_t blk_irq_data = UINT64_C(0x424c4b4952510001);

static void clear_bytes(void *dst, size_t n)
{
    uint8_t *p = dst;

    for (size_t i = 0; i < n; ++i) {
        p[i] = 0;
    }
}

static void write_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void write_u64_le(uint8_t *p, uint64_t v)
{
    for (size_t i = 0; i < 8; ++i) {
        p[i] = (uint8_t)(v >> (i * 8));
    }
}

static uint64_t read_u64_le(const uint8_t *p)
{
    uint64_t v = 0;

    for (size_t i = 0; i < 8; ++i) {
        v |= (uint64_t)p[i] << (i * 8);
    }
    return v;
}

static bool send_ready(void)
{
    struct micros_ipc_message msg;

    clear_bytes(&msg, sizeof(msg));
    msg.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    write_u32_le(&msg.payload[0], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(&msg.payload[4], MICROS_IRQ_TEST_BLK_SERVICE_ID);
    write_u32_le(&msg.payload[8], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(&msg.payload[16], micros_bootstrap_service_config.self_endpoint);
    return micros_runtime_call(micros_bootstrap_service_config.launcher_endpoint, &msg)
        == MICROS_SYSCALL_ABI_OK
        && msg.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK;
}

static int32_t handle_init(void)
{
    micros_irq_hook_t bad_hook = 0;

    if (micros_runtime_raw_syscall(
            MICROS_BLK_CONTROL_IDENTIFY, (uint64_t)(uintptr_t)&blk_info,
            0, 0, 0, 0, 0, MICROS_SYSCALL_ABI_BLK_CONTROL
        ) != MICROS_SYSCALL_ABI_OK) {
        return -101;
    }
    if (micros_runtime_raw_syscall(
            MICROS_BLK_CONTROL_IRQ_INFO, (uint64_t)(uintptr_t)&blk_irq_source,
            0, 0, 0, 0, 0, MICROS_SYSCALL_ABI_BLK_CONTROL
        ) != MICROS_SYSCALL_ABI_OK) {
        return -102;
    }
    if (blk_irq_source < 1U || blk_irq_source > 8U) {
        return -103;
    }

    /* Seed LBA 0 and LBA 1 with distinct deterministic patterns via sync write. */
    for (uint64_t lba = 0; lba < 2; ++lba) {
        for (uint32_t i = 0; i < MICROS_BLK_SECTOR_SIZE; ++i) {
            sector_buf[i] = micros_irq_test_sector_byte(lba, i);
        }
        if (micros_runtime_raw_syscall(
                MICROS_BLK_CONTROL_TRANSFER, MICROS_BLK_TRANSFER_WRITE, lba, 1,
                (uint64_t)(uintptr_t)sector_buf, 0, 0, MICROS_SYSCALL_ABI_BLK_CONTROL
            ) != MICROS_SYSCALL_ABI_OK) {
            return -104;
        }
    }

    /* Negative authority & argument checks on IRQ_CONTROL */
    if (micros_runtime_irq_register(9U, MICROS_IRQ_FLAG_SHARED,
                                    MICROS_IRQ_TEST_BLK_NOTIFY_BIT, &bad_hook)
            != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        return -105;
    }
    if (micros_runtime_irq_register(MICROS_TTY_UART_IRQ_SOURCE, MICROS_IRQ_FLAG_SHARED,
                                    MICROS_IRQ_TEST_BLK_NOTIFY_BIT, &bad_hook)
            != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
        return -106;
    }
    if (micros_runtime_irq_register(blk_irq_source,
                                    MICROS_IRQ_FLAG_SHARED | MICROS_IRQ_FLAG_EXCLUSIVE,
                                    MICROS_IRQ_TEST_BLK_NOTIFY_BIT, &bad_hook)
            != MICROS_SYSCALL_ABI_ARGUMENT) {
        return -107;
    }
    if (micros_runtime_irq_register(blk_irq_source, MICROS_IRQ_FLAG_SHARED,
                                    UINT64_C(1) << 3, &bad_hook)
            != MICROS_SYSCALL_ABI_ARGUMENT) {
        return -108;
    }

    /* Register shared hook on real VirtIO-MMIO PLIC source */
    if (micros_runtime_irq_register(blk_irq_source, MICROS_IRQ_FLAG_SHARED,
                                    MICROS_IRQ_TEST_BLK_NOTIFY_BIT, &blk_hook)
            != MICROS_SYSCALL_ABI_OK || blk_hook == MICROS_IRQ_HOOK_NONE) {
        return -109;
    }
    return 0;
}

static int32_t handle_submit_read(uint64_t lba)
{
    latched_irq_events = 0;
    if (micros_runtime_raw_syscall(
            MICROS_BLK_CONTROL_SUBMIT_READ, lba, 1, 0, 0, 0, 0,
            MICROS_SYSCALL_ABI_BLK_CONTROL
        ) != MICROS_SYSCALL_ABI_OK) {
        return -201;
    }
    return 0;
}

static int32_t handle_drain_reenable(uint64_t lba)
{
    if ((latched_irq_events & MICROS_IRQ_TEST_BLK_NOTIFY_BIT) == 0) {
        return -301;
    }
    latched_irq_events &= ~MICROS_IRQ_TEST_BLK_NOTIFY_BIT;
    clear_bytes(sector_buf, sizeof(sector_buf));
    if (micros_runtime_raw_syscall(
            MICROS_BLK_CONTROL_COMPLETE_READ, 1, (uint64_t)(uintptr_t)sector_buf,
            0, 0, 0, 0, MICROS_SYSCALL_ABI_BLK_CONTROL
        ) != MICROS_SYSCALL_ABI_OK) {
        return -302;
    }
    for (uint32_t i = 0; i < MICROS_BLK_SECTOR_SIZE; ++i) {
        if (sector_buf[i] != micros_irq_test_sector_byte(lba, i)) {
            return -303;
        }
    }
    if (micros_runtime_irq_reenable(blk_hook) != MICROS_SYSCALL_ABI_OK) {
        return -304;
    }
    /* Double reenable must fail with STATE */
    if (micros_runtime_irq_reenable(blk_hook) != MICROS_SYSCALL_ABI_STATE) {
        return -305;
    }
    return 0;
}

static int32_t handle_teardown(void)
{
    if (micros_runtime_irq_mask(blk_hook) != MICROS_SYSCALL_ABI_OK) {
        return -401;
    }
    if (micros_runtime_irq_mask(blk_hook) != MICROS_SYSCALL_ABI_STATE) {
        return -402;
    }
    if (micros_runtime_irq_reenable(blk_hook) != MICROS_SYSCALL_ABI_OK) {
        return -403;
    }
    if (micros_runtime_irq_unregister(blk_hook) != MICROS_SYSCALL_ABI_OK) {
        return -404;
    }
    if (micros_runtime_irq_unregister(blk_hook) != MICROS_SYSCALL_ABI_STATE) {
        return -405;
    }
    return 0;
}

void micros_service_main(void)
{
    if (blk_irq_data != UINT64_C(0x424c4b4952510001) || !send_ready()) {
        __builtin_trap();
    }
    for (;;) {
        struct micros_ipc_message req;
        struct micros_ipc_message rep;
        int32_t rc = -999;

        clear_bytes(&req, sizeof(req));
        if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &req) != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        if (req.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION) {
            uint64_t ev = read_u64_le(&req.payload[0]);

            if ((ev & MICROS_IRQ_TEST_BLK_NOTIFY_BIT) != 0) {
                latched_irq_events |= ev;
                ++irq_notify_count;
            }
            continue;
        }
        clear_bytes(&rep, sizeof(rep));
        rep.type = MICROS_IRQ_MSG_REPLY;
        if (req.type == MICROS_IRQ_MSG_BLK_INIT) {
            rc = handle_init();
            write_u32_le(&rep.payload[4], blk_irq_source);
            write_u64_le(&rep.payload[8], blk_hook);
        } else if (req.type == MICROS_IRQ_MSG_BLK_SUBMIT_READ) {
            rc = handle_submit_read(read_u64_le(&req.payload[0]));
        } else if (req.type == MICROS_IRQ_MSG_BLK_DRAIN_REENABLE) {
            rc = handle_drain_reenable(read_u64_le(&req.payload[0]));
            write_u32_le(&rep.payload[4], irq_notify_count);
        } else if (req.type == MICROS_IRQ_MSG_BLK_TEARDOWN) {
            rc = handle_teardown();
        }
        write_u32_le(&rep.payload[0], (uint32_t)rc);
        if (micros_runtime_reply(req.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
    }
}

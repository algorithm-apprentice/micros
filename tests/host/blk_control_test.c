#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/blk/blk_control_core.h"
#include "kernel/blk/virtio_blk_mmio.h"
#include "micros/blk.h"
#include "micros/bootstrap.h"
#include "micros/endpoint.h"
#include "micros/kernel_objects.h"

#define EXPECT_TRUE(expr) \
    do { \
        if (!(expr)) { \
            fprintf(stderr, "%s:%d: expected %s\n", __FILE__, __LINE__, #expr); \
            return false; \
        } \
    } while (false)

#define SIM_DISK_SECTORS 64
#define SIM_MMIO_BASE UINT64_C(0x10001000)
#define SIM_MMIO_STRIDE UINT64_C(0x1000)
#define SIM_MMIO_SLOTS 8

struct sim_virtio_blk {
    uintptr_t active_slot_base;
    bool present;
    bool read_only;
    bool has_flush;
    bool fail_next_io;
    bool bump_config_gen_once;
    bool capacity_zero;
    bool corrupt_used_id;
    bool drop_notify;
    uint32_t config_gen;
    uint32_t dev_features_sel;
    uint32_t drv_features_sel;
    uint32_t drv_features_lo;
    uint32_t drv_features_hi;
    uint32_t status;
    uint32_t queue_sel;
    uint32_t queue_num;
    uint32_t queue_ready;
    uint32_t isr;
    uint64_t desc_addr;
    uint64_t avail_addr;
    uint64_t used_addr;
    uint16_t last_avail_idx;
    size_t flush_count;
    uint8_t disk[SIM_DISK_SECTORS * MICROS_BLK_SECTOR_SIZE];
};

static uint32_t sim_read32(void *ctx, uintptr_t base, uint32_t offset)
{
    struct sim_virtio_blk *sim = ctx;

    if (!sim->present || base != sim->active_slot_base) {
        return 0;
    }
    switch (offset) {
    case MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE:
        return MICROS_VIRTIO_MMIO_MAGIC;
    case MICROS_VIRTIO_MMIO_REG_VERSION:
        return MICROS_VIRTIO_MMIO_VERSION_MODERN;
    case MICROS_VIRTIO_MMIO_REG_DEVICE_ID:
        return MICROS_VIRTIO_DEVICE_ID_BLOCK;
    case MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES:
        if (sim->dev_features_sel == 0) {
            return (sim->read_only ? MICROS_VIRTIO_BLK_F_RO : 0)
                | (sim->has_flush ? MICROS_VIRTIO_BLK_F_FLUSH : 0);
        }
        return sim->dev_features_sel == 1 ? MICROS_VIRTIO_F_VERSION_1_HI : 0;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_NUM_MAX:
        return 16;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_READY:
        return sim->queue_ready;
    case MICROS_VIRTIO_MMIO_REG_INTERRUPT_STATUS:
        return sim->isr;
    case MICROS_VIRTIO_MMIO_REG_STATUS:
        return sim->status;
    case MICROS_VIRTIO_MMIO_REG_CONFIG_GENERATION:
        return sim->config_gen;
    case MICROS_VIRTIO_MMIO_REG_CONFIG:
        if (sim->bump_config_gen_once) {
            sim->bump_config_gen_once = false;
            ++sim->config_gen;
            return 0xdeadbeefu;
        }
        return sim->capacity_zero ? 0u : (uint32_t)SIM_DISK_SECTORS;
    case MICROS_VIRTIO_MMIO_REG_CONFIG + 4:
        return 0;
    default:
        return 0;
    }
}

static void sim_handle_notify(struct sim_virtio_blk *sim)
{
    const struct micros_virtq_desc *desc =
        (const struct micros_virtq_desc *)(uintptr_t)sim->desc_addr;
    const struct micros_virtq_avail *avail =
        (const struct micros_virtq_avail *)(uintptr_t)sim->avail_addr;
    struct micros_virtq_used *used =
        (struct micros_virtq_used *)(uintptr_t)sim->used_addr;

    if (sim->drop_notify) {
        sim->drop_notify = false;
        return;
    }
    while (sim->last_avail_idx != avail->idx) {
        uint16_t head = avail->ring[sim->last_avail_idx % MICROS_VIRTIO_BLK_QUEUE_SIZE];
        const struct micros_virtio_blk_req_header *hdr =
            (const struct micros_virtio_blk_req_header *)(uintptr_t)desc[head].addr;
        uint8_t *status_ptr;
        uint8_t status_val = MICROS_VIRTIO_BLK_S_OK;

        ++sim->last_avail_idx;
        if (hdr->type == MICROS_VIRTIO_BLK_T_FLUSH) {
            uint16_t s_idx = desc[head].next;

            status_ptr = (uint8_t *)(uintptr_t)desc[s_idx].addr;
            if (sim->fail_next_io || hdr->sector != 0) {
                status_val = MICROS_VIRTIO_BLK_S_IOERR;
                sim->fail_next_io = false;
            } else {
                ++sim->flush_count;
            }
            *status_ptr = status_val;
        } else {
            uint16_t d_idx = desc[head].next;
            uint16_t s_idx = desc[d_idx].next;
            uint8_t *buf = (uint8_t *)(uintptr_t)desc[d_idx].addr;
            size_t bytes = desc[d_idx].len;
            uint64_t byte_off = hdr->sector * MICROS_BLK_SECTOR_SIZE;

            status_ptr = (uint8_t *)(uintptr_t)desc[s_idx].addr;
            if (
                sim->fail_next_io
                || byte_off > sizeof(sim->disk)
                || bytes > sizeof(sim->disk) - byte_off
            ) {
                status_val = MICROS_VIRTIO_BLK_S_IOERR;
                sim->fail_next_io = false;
            } else if (hdr->type == MICROS_VIRTIO_BLK_T_IN) {
                memcpy(buf, &sim->disk[byte_off], bytes);
            } else if (hdr->type == MICROS_VIRTIO_BLK_T_OUT) {
                if (sim->read_only) {
                    status_val = MICROS_VIRTIO_BLK_S_IOERR;
                } else {
                    memcpy(&sim->disk[byte_off], buf, bytes);
                }
            } else {
                status_val = MICROS_VIRTIO_BLK_S_UNSUPP;
            }
            *status_ptr = status_val;
        }

        used->ring[used->idx % MICROS_VIRTIO_BLK_QUEUE_SIZE].id =
            sim->corrupt_used_id ? (uint32_t)(head + 1u) : head;
        sim->corrupt_used_id = false;
        used->ring[used->idx % MICROS_VIRTIO_BLK_QUEUE_SIZE].len = 1;
        ++used->idx;
        sim->isr = 1;
    }
}

static void sim_write32(void *ctx, uintptr_t base, uint32_t offset, uint32_t value)
{
    struct sim_virtio_blk *sim = ctx;

    if (!sim->present || base != sim->active_slot_base) {
        return;
    }
    switch (offset) {
    case MICROS_VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL:
        sim->dev_features_sel = value;
        break;
    case MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL:
        sim->drv_features_sel = value;
        break;
    case MICROS_VIRTIO_MMIO_REG_DRIVER_FEATURES:
        if (sim->drv_features_sel == 0) {
            sim->drv_features_lo = value;
        } else if (sim->drv_features_sel == 1) {
            sim->drv_features_hi = value;
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_SEL:
        sim->queue_sel = value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_NUM:
        sim->queue_num = value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_READY:
        sim->queue_ready = value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_LOW:
        sim->desc_addr = (sim->desc_addr & UINT64_C(0xffffffff00000000)) | value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DESC_HIGH:
        sim->desc_addr = (sim->desc_addr & UINT64_C(0x00000000ffffffff)) | ((uint64_t)value << 32);
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_LOW:
        sim->avail_addr = (sim->avail_addr & UINT64_C(0xffffffff00000000)) | value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DRIVER_HIGH:
        sim->avail_addr = (sim->avail_addr & UINT64_C(0x00000000ffffffff)) | ((uint64_t)value << 32);
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_LOW:
        sim->used_addr = (sim->used_addr & UINT64_C(0xffffffff00000000)) | value;
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_DEVICE_HIGH:
        sim->used_addr = (sim->used_addr & UINT64_C(0x00000000ffffffff)) | ((uint64_t)value << 32);
        break;
    case MICROS_VIRTIO_MMIO_REG_STATUS:
        if (value == 0) {
            sim->status = 0;
            sim->queue_ready = 0;
            sim->last_avail_idx = 0;
            sim->isr = 0;
        } else {
            sim->status = value;
        }
        break;
    case MICROS_VIRTIO_MMIO_REG_QUEUE_NOTIFY:
        sim_handle_notify(sim);
        break;
    case MICROS_VIRTIO_MMIO_REG_INTERRUPT_ACK:
        sim->isr &= ~value;
        break;
    default:
        break;
    }
}

static void sim_fence(void *ctx)
{
    (void)ctx;
}

static uint64_t sim_v2p(void *ctx, const void *ptr)
{
    (void)ctx;
    return (uint64_t)(uintptr_t)ptr;
}

static bool init_fixture(
    struct micros_kernel_objects *objects,
    struct micros_endpoint_registry *registry,
    struct micros_process_handle *blk_proc,
    struct micros_process_handle *vfs_proc
)
{
    struct micros_privilege_profile profiles[2];

    memset(profiles, 0, sizeof(profiles));
    profiles[0].id = MICROS_PRIVILEGE_PROFILE_BLK;
    memcpy(profiles[0].name, "BLK", 3);
    profiles[0].operations =
        MICROS_PRIVILEGE_OPERATION_RECEIVE
        | MICROS_PRIVILEGE_OPERATION_CALL
        | MICROS_PRIVILEGE_OPERATION_REPLY
        | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE;
    profiles[0].call_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_VFS;
    profiles[0].kernel_operations = MICROS_KERNEL_OPERATION_BLK_CONTROL;

    profiles[1].id = MICROS_PRIVILEGE_PROFILE_VFS;
    memcpy(profiles[1].name, "VFS", 3);
    profiles[1].operations =
        MICROS_PRIVILEGE_OPERATION_RECEIVE
        | MICROS_PRIVILEGE_OPERATION_CALL
        | MICROS_PRIVILEGE_OPERATION_REPLY
        | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE;
    profiles[1].call_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_BLK;
    profiles[1].kernel_operations = 0;

    EXPECT_TRUE(micros_kernel_objects_initialize(objects, 1, 1) == MICROS_KERNEL_OBJECT_OK);
    EXPECT_TRUE(
        micros_endpoint_registry_initialize(registry, profiles, 2)
            == MICROS_ENDPOINT_OK
    );
    EXPECT_TRUE(micros_process_create(objects, blk_proc) == MICROS_KERNEL_OBJECT_OK);
    EXPECT_TRUE(micros_process_create(objects, vfs_proc) == MICROS_KERNEL_OBJECT_OK);
    objects->processes[blk_proc->slot].privilege_profile = MICROS_PRIVILEGE_PROFILE_BLK;
    objects->processes[vfs_proc->slot].privilege_profile = MICROS_PRIVILEGE_PROFILE_VFS;
    return true;
}

static bool test_virtio_probe_rw_flush_and_auth(void)
{
    static struct micros_kernel_objects objects;
    static struct micros_endpoint_registry registry;
    static struct sim_virtio_blk sim;
    static struct micros_virtio_blk_dma dma;
    struct micros_blk_control_state state;
    struct micros_process_handle blk_proc;
    struct micros_process_handle vfs_proc;
    struct micros_blk_device_info info;
    const struct micros_virtio_mmio_ops ops = {
        .context = &sim,
        .read32 = sim_read32,
        .write32 = sim_write32,
        .fence = sim_fence,
        .virt_to_phys = sim_v2p,
    };
    size_t i;

    EXPECT_TRUE(init_fixture(&objects, &registry, &blk_proc, &vfs_proc));
    micros_blk_control_reset(&state);

    /* Non-BLK caller rejected */
    EXPECT_TRUE(
        micros_blk_control_authorize(&registry, &objects, vfs_proc)
            == MICROS_SYSCALL_ABI_UNAUTHORIZED
    );
    EXPECT_TRUE(
        micros_blk_control_identify(
            &state, &dma, &ops, SIM_MMIO_BASE, SIM_MMIO_STRIDE, SIM_MMIO_SLOTS,
            &registry, &objects, vfs_proc, &info
        ) == MICROS_SYSCALL_ABI_UNAUTHORIZED
    );

    /* Missing device returns STATE */
    memset(&sim, 0, sizeof(sim));
    EXPECT_TRUE(
        micros_blk_control_identify(
            &state, &dma, &ops, SIM_MMIO_BASE, SIM_MMIO_STRIDE, SIM_MMIO_SLOTS,
            &registry, &objects, blk_proc, &info
        ) == MICROS_SYSCALL_ABI_STATE
    );

    /* Zero-capacity slot fails BEFORE programming QUEUE_READY and resets cleanly */
    sim.present = true;
    sim.active_slot_base = (uintptr_t)(SIM_MMIO_BASE + 7 * SIM_MMIO_STRIDE);
    sim.has_flush = true;
    sim.capacity_zero = true;
    EXPECT_TRUE(
        micros_blk_control_identify(
            &state, &dma, &ops, SIM_MMIO_BASE, SIM_MMIO_STRIDE, SIM_MMIO_SLOTS,
            &registry, &objects, blk_proc, &info
        ) == MICROS_SYSCALL_ABI_STATE
    );
    EXPECT_TRUE(sim.queue_ready == 0);
    EXPECT_TRUE(sim.status == 0);
    sim.capacity_zero = false;

    /* Present device at slot 7 with transient ConfigGeneration tear retries cleanly */
    sim.bump_config_gen_once = true;
    EXPECT_TRUE(
        micros_blk_control_identify(
            &state, &dma, &ops, SIM_MMIO_BASE, SIM_MMIO_STRIDE, SIM_MMIO_SLOTS,
            &registry, &objects, blk_proc, &info
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(info.version == MICROS_BLK_DEVICE_INFO_VERSION);
    EXPECT_TRUE(info.capacity_sectors == SIM_DISK_SECTORS);
    EXPECT_TRUE(info.sector_size == MICROS_BLK_SECTOR_SIZE);
    EXPECT_TRUE(info.max_transfer_sectors == MICROS_BLK_MAX_TRANSFER_SECTORS);
    EXPECT_TRUE((info.flags & MICROS_BLK_INFO_FLAG_FLUSH) != 0);
    EXPECT_TRUE((info.flags & MICROS_BLK_INFO_FLAG_READ_ONLY) == 0);

    /* Write 4 sectors at LBA 10, flush, read back */
    for (i = 0; i < 4 * MICROS_BLK_SECTOR_SIZE; ++i) {
        dma.bounce[i] = (uint8_t)((i * 37u + 11u) & 0xffu);
    }
    EXPECT_TRUE(
        micros_blk_control_validate_transfer(
            &state, &registry, &objects, blk_proc, MICROS_BLK_TRANSFER_WRITE, 10, 4
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(
        micros_virtio_blk_transfer(&state.device, &ops, MICROS_BLK_TRANSFER_WRITE, 10, 4)
    );
    EXPECT_TRUE(
        micros_blk_control_flush(&state, &ops, &registry, &objects, blk_proc)
            == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(sim.flush_count == 1);

    memset(dma.bounce, 0, sizeof(dma.bounce));
    EXPECT_TRUE(
        micros_virtio_blk_transfer(&state.device, &ops, MICROS_BLK_TRANSFER_READ, 10, 4)
    );
    for (i = 0; i < 4 * MICROS_BLK_SECTOR_SIZE; ++i) {
        EXPECT_TRUE(dma.bounce[i] == (uint8_t)((i * 37u + 11u) & 0xffu));
    }

    /* Bounds & overflow validation */
    EXPECT_TRUE(
        micros_blk_control_validate_transfer(
            &state, &registry, &objects, blk_proc, MICROS_BLK_TRANSFER_READ, 0, 0
        ) == MICROS_SYSCALL_ABI_ARGUMENT
    );
    EXPECT_TRUE(
        micros_blk_control_validate_transfer(
            &state, &registry, &objects, blk_proc, MICROS_BLK_TRANSFER_READ, 0, 9
        ) == MICROS_SYSCALL_ABI_ARGUMENT
    );
    EXPECT_TRUE(
        micros_blk_control_validate_transfer(
            &state, &registry, &objects, blk_proc, MICROS_BLK_TRANSFER_READ, SIM_DISK_SECTORS, 1
        ) == MICROS_SYSCALL_ABI_RANGE
    );
    EXPECT_TRUE(
        micros_blk_control_validate_transfer(
            &state, &registry, &objects, blk_proc, MICROS_BLK_TRANSFER_READ, UINT64_MAX, 1
        ) == MICROS_SYSCALL_ABI_RANGE
    );

    /* Device IO error reported cleanly (device stays initialized) */
    sim.fail_next_io = true;
    EXPECT_TRUE(
        !micros_virtio_blk_transfer(&state.device, &ops, MICROS_BLK_TRANSFER_READ, 0, 1)
    );
    EXPECT_TRUE(state.device.initialized);

    /* Corrupted used descriptor ID fails closed (resets device + deinitializes) */
    sim.corrupt_used_id = true;
    EXPECT_TRUE(
        !micros_virtio_blk_transfer(&state.device, &ops, MICROS_BLK_TRANSFER_READ, 0, 1)
    );
    EXPECT_TRUE(!state.device.initialized);
    EXPECT_TRUE(sim.status == 0);
    EXPECT_TRUE(
        micros_blk_control_validate_transfer(
            &state, &registry, &objects, blk_proc, MICROS_BLK_TRANSFER_READ, 0, 1
        ) == MICROS_SYSCALL_ABI_STATE
    );

    /* Re-identify and verify timeout also fails closed */
    EXPECT_TRUE(
        micros_blk_control_identify(
            &state, &dma, &ops, SIM_MMIO_BASE, SIM_MMIO_STRIDE, SIM_MMIO_SLOTS,
            &registry, &objects, blk_proc, &info
        ) == MICROS_SYSCALL_ABI_OK
    );
    sim.drop_notify = true;
    EXPECT_TRUE(
        !micros_virtio_blk_transfer(&state.device, &ops, MICROS_BLK_TRANSFER_READ, 0, 1)
    );
    EXPECT_TRUE(!state.device.initialized);
    EXPECT_TRUE(sim.status == 0);

    /* Read-only device rejects writes */
    micros_blk_control_reset(&state);
    sim.read_only = true;
    EXPECT_TRUE(
        micros_blk_control_identify(
            &state, &dma, &ops, SIM_MMIO_BASE, SIM_MMIO_STRIDE, SIM_MMIO_SLOTS,
            &registry, &objects, blk_proc, &info
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE((info.flags & MICROS_BLK_INFO_FLAG_READ_ONLY) != 0);
    EXPECT_TRUE(
        micros_blk_control_validate_transfer(
            &state, &registry, &objects, blk_proc, MICROS_BLK_TRANSFER_WRITE, 0, 1
        ) == MICROS_SYSCALL_ABI_UNAUTHORIZED
    );
    EXPECT_TRUE(
        !micros_virtio_blk_transfer(&state.device, &ops, MICROS_BLK_TRANSFER_WRITE, 0, 1)
    );
    return true;
}

static bool test_virtio_async_irq_read_and_info(void)
{
    static struct micros_kernel_objects objects;
    static struct micros_endpoint_registry registry;
    static struct sim_virtio_blk sim;
    static struct micros_virtio_blk_dma dma;
    struct micros_blk_control_state state;
    struct micros_process_handle blk_proc;
    struct micros_process_handle vfs_proc;
    struct micros_blk_device_info info;
    uint32_t irq_source = 0;
    uint32_t completed_sectors = 0;
    const struct micros_virtio_mmio_ops ops = {
        .context = &sim,
        .read32 = sim_read32,
        .write32 = sim_write32,
        .fence = sim_fence,
        .virt_to_phys = sim_v2p,
    };

    EXPECT_TRUE(init_fixture(&objects, &registry, &blk_proc, &vfs_proc));
    micros_blk_control_reset(&state);
    memset(&sim, 0, sizeof(sim));
    sim.present = true;
    sim.active_slot_base = (uintptr_t)(SIM_MMIO_BASE + 3 * SIM_MMIO_STRIDE);
    for (size_t i = 0; i < MICROS_BLK_SECTOR_SIZE; ++i) {
        sim.disk[5 * MICROS_BLK_SECTOR_SIZE + i] = (uint8_t)((i * 13u + 7u) & 0xffu);
    }

    /* IRQ_INFO fails before identify and for non-BLK caller */
    EXPECT_TRUE(
        micros_blk_control_irq_source(&state, &registry, &objects, blk_proc, &irq_source)
            == MICROS_SYSCALL_ABI_STATE
    );
    EXPECT_TRUE(
        micros_blk_control_identify(
            &state, &dma, &ops, SIM_MMIO_BASE, SIM_MMIO_STRIDE, SIM_MMIO_SLOTS,
            &registry, &objects, blk_proc, &info
        ) == MICROS_SYSCALL_ABI_OK
    );
    EXPECT_TRUE(
        micros_blk_control_irq_source(&state, &registry, &objects, vfs_proc, &irq_source)
            == MICROS_SYSCALL_ABI_UNAUTHORIZED
    );
    EXPECT_TRUE(
        micros_blk_control_irq_source(&state, &registry, &objects, blk_proc, &irq_source)
            == MICROS_SYSCALL_ABI_OK
        && irq_source == 4U /* slot 3 -> PLIC IRQ 1 + 3 = 4 */
    );

    /* Pending async read blocks synchronous transfer and reports PENDING before device finishes */
    sim.drop_notify = true;
    EXPECT_TRUE(micros_virtio_blk_submit_read(&state.device, &ops, 5, 1));
    EXPECT_TRUE(state.device.async_pending);
    EXPECT_TRUE(
        micros_blk_control_validate_transfer(
            &state, &registry, &objects, blk_proc, MICROS_BLK_TRANSFER_READ, 0, 1
        ) == MICROS_SYSCALL_ABI_STATE
    );
    EXPECT_TRUE(
        !micros_virtio_blk_submit_read(&state.device, &ops, 5, 1)
    );
    EXPECT_TRUE(
        micros_virtio_blk_complete_read(&state.device, &ops, &completed_sectors)
            == MICROS_VIRTIO_BLK_ASYNC_PENDING
    );

    /* Device processes queue, sets ISR, complete_read drains data and acks ISR */
    sim_handle_notify(&sim);
    EXPECT_TRUE(sim.isr == 1);
    EXPECT_TRUE(
        micros_virtio_blk_complete_read(&state.device, &ops, &completed_sectors)
            == MICROS_VIRTIO_BLK_ASYNC_OK
        && completed_sectors == 1
        && !state.device.async_pending
        && sim.isr == 0
    );
    for (size_t i = 0; i < MICROS_BLK_SECTOR_SIZE; ++i) {
        EXPECT_TRUE(dma.bounce[i] == (uint8_t)((i * 13u + 7u) & 0xffu));
    }

    /* Second complete without pending read returns ERROR */
    EXPECT_TRUE(
        micros_virtio_blk_complete_read(&state.device, &ops, &completed_sectors)
            == MICROS_VIRTIO_BLK_ASYNC_ERROR
    );
    return true;
}

int main(void)
{
    if (!test_virtio_probe_rw_flush_and_auth() || !test_virtio_async_irq_read_and_info()) {
        return 1;
    }
    return 0;
}

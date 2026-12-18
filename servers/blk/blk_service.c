#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/virtio/virtio_blk.h"
#include "lib/virtio/virtio_mmio_user.h"
#include "micros/blk.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/device_control.h"
#include "micros/ds.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/runtime.h"
#include "servers/blk/blk_core.h"

#ifndef MICROS_BLK_CONFIGURED_SERVICE_ID
#define MICROS_BLK_CONFIGURED_SERVICE_ID UINT32_C(5)
#endif

#ifndef MICROS_BLK_CONFIGURED_DS_SERVICE_ID
#define MICROS_BLK_CONFIGURED_DS_SERVICE_ID UINT32_C(4)
#endif

#define MICROS_BLK_SERVICE_DATA_MAGIC UINT64_C(0x424c4b5352560001)

volatile struct micros_bootstrap_service_config
    micros_bootstrap_service_config;

static struct micros_blk_state blk_state;
static volatile uint64_t blk_service_data = MICROS_BLK_SERVICE_DATA_MAGIC;
static uint8_t blk_ds_key_buffer[MICROS_DS_KEY_BUFFER_SIZE];
static uint8_t blk_virtio_dma_raw[sizeof(struct micros_virtio_blk_dma) + MICROS_VIRTIO_DMA_PAGE_SIZE];
static struct micros_virtio_blk_dma *blk_virtio_dma;
static struct micros_virtio_dma_region blk_dma_region;
static struct micros_virtio_mmio_ops blk_mmio_ops;
static struct micros_virtio_blk_device blk_virtio_dev;

static void blk_svc_clear(void *dst, size_t len)
{
    uint8_t *bytes = dst;
    size_t i;

    for (i = 0; i < len; ++i) {
        bytes[i] = 0;
    }
}

static uint32_t blk_svc_read_u32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static void blk_svc_write_u32_le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static void blk_svc_write_u64_le(uint8_t *b, uint64_t v)
{
    blk_svc_write_u32_le(b, (uint32_t)v);
    blk_svc_write_u32_le(b + 4, (uint32_t)(v >> 32));
}

static bool blk_svc_bytes_zero(const uint8_t *b, size_t len)
{
    size_t i;

    for (i = 0; i < len; ++i) {
        if (b[i] != 0) {
            return false;
        }
    }
    return true;
}

static bool blk_svc_validate_config(bool *reincarnated_out)
{
    size_t i;
    uint64_t flags = micros_bootstrap_service_config.reserved[0];

    if (
        blk_service_data != MICROS_BLK_SERVICE_DATA_MAGIC
        || micros_bootstrap_service_config.version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version
            != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_id
            != MICROS_BLK_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.launcher_endpoint == 0
        || micros_bootstrap_service_config.self_endpoint == 0
        || micros_bootstrap_service_config.service_count
            < MICROS_BLK_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.service_count
            > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        || (flags & ~MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U
    ) {
        return false;
    }
    for (i = 0; i < micros_bootstrap_service_config.service_count; ++i) {
        if (
            micros_bootstrap_service_config.services[i].service_id != i + 1
            || micros_bootstrap_service_config.services[i].endpoint == 0
        ) {
            return false;
        }
    }
    if (reincarnated_out != NULL) {
        *reincarnated_out = (flags & MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U;
    }
    return true;
}

static bool blk_svc_send_ready(void)
{
    struct micros_ipc_message message;

    blk_svc_clear(&message, sizeof(message));
    message.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    blk_svc_write_u32_le(&message.payload[0], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    blk_svc_write_u32_le(&message.payload[4], MICROS_BLK_CONFIGURED_SERVICE_ID);
    blk_svc_write_u32_le(&message.payload[8], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    blk_svc_write_u32_le(
        &message.payload[16],
        micros_bootstrap_service_config.self_endpoint
    );
    return micros_runtime_call(
            micros_bootstrap_service_config.launcher_endpoint,
            &message
        ) == MICROS_SYSCALL_ABI_OK
        && message.source == micros_bootstrap_service_config.launcher_endpoint
        && message.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK
        && message.reply_token == 0
        && blk_svc_read_u32_le(&message.payload[0])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && blk_svc_read_u32_le(&message.payload[4])
            == MICROS_BLK_CONFIGURED_SERVICE_ID
        && blk_svc_read_u32_le(&message.payload[8])
            == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && blk_svc_read_u32_le(&message.payload[12]) == 0
        && blk_svc_read_u32_le(&message.payload[16])
            == micros_bootstrap_service_config.self_endpoint
        && blk_svc_bytes_zero(&message.payload[20], 28);
}

static bool blk_svc_publish_ds(micros_endpoint_t ds_endpoint)
{
    static const char key[] = "service.blk";
    const size_t key_len = sizeof(key) - 1;
    micros_grant_t key_grant = MICROS_GRANT_NONE;
    struct micros_ipc_message message;
    size_t i;
    bool ok;

    if (ds_endpoint == MICROS_ENDPOINT_NONE) {
        return true;
    }
    blk_svc_clear(blk_ds_key_buffer, sizeof(blk_ds_key_buffer));
    for (i = 0; i < key_len; ++i) {
        blk_ds_key_buffer[i] = (uint8_t)key[i];
    }
    if (
        micros_runtime_grant_create(
            ds_endpoint,
            (uintptr_t)blk_ds_key_buffer,
            key_len,
            MICROS_GRANT_PERMISSION_READ,
            &key_grant
        ) != MICROS_SYSCALL_ABI_OK
    ) {
        return false;
    }
    blk_svc_clear(&message, sizeof(message));
    message.type = MICROS_DS_MESSAGE_PUBLISH;
    blk_svc_write_u32_le(&message.payload[0], MICROS_DS_PROTOCOL_VERSION);
    blk_svc_write_u32_le(&message.payload[4], MICROS_DS_TYPE_ENDPOINT);
    blk_svc_write_u32_le(
        &message.payload[8],
        MICROS_DS_FLAG_PUBLIC | MICROS_DS_FLAG_OVERWRITE
    );
    blk_svc_write_u32_le(&message.payload[12], key_grant);
    blk_svc_write_u32_le(&message.payload[16], (uint32_t)key_len);
    blk_svc_write_u32_le(&message.payload[20], MICROS_GRANT_NONE);
    blk_svc_write_u32_le(&message.payload[24], 0);
    blk_svc_write_u32_le(&message.payload[28], MICROS_ENDPOINT_NONE);
    blk_svc_write_u64_le(
        &message.payload[32],
        (uint64_t)micros_bootstrap_service_config.self_endpoint
    );
    ok = micros_runtime_call(ds_endpoint, &message) == MICROS_SYSCALL_ABI_OK
        && message.source == ds_endpoint
        && message.type == MICROS_DS_MESSAGE_RESULT
        && (int32_t)blk_svc_read_u32_le(&message.payload[8]) == MICROS_DS_RESULT_OK;
    if (micros_runtime_grant_revoke(key_grant) != MICROS_SYSCALL_ABI_OK) {
        ok = false;
    }
    return ok;
}

static bool blk_backend_copy_from_caller(
    void *context,
    micros_endpoint_t caller,
    micros_grant_t grant,
    uint8_t *dst,
    size_t length
)
{
    (void)context;
    return micros_runtime_grant_copy_from(
            caller,
            grant,
            0,
            (uintptr_t)dst,
            length
        ) == MICROS_SYSCALL_ABI_OK;
}

static bool blk_backend_copy_to_caller(
    void *context,
    micros_endpoint_t caller,
    micros_grant_t grant,
    const uint8_t *src,
    size_t length
)
{
    (void)context;
    return micros_runtime_grant_copy_to(
            caller,
            grant,
            0,
            (uintptr_t)src,
            length
        ) == MICROS_SYSCALL_ABI_OK;
}

static void blk_svc_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    for (size_t i = 0; i < len; ++i) {
        d[i] = s[i];
    }
}

static bool blk_hw_probe_and_init(struct micros_blk_device_info *info_out)
{
    struct micros_device_slot_snapshot snap;

    blk_svc_clear(&snap, sizeof(snap));
    if (micros_runtime_device_query_slots(&snap) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    /* Scan descending so QEMU virt's first CLI -device virtio-blk-device (highest MMIO slot)
     * binds as the primary root BLK device when multiple disks are attached. */
    for (uint32_t rev = snap.slot_count; rev > 0U; --rev) {
        uint32_t slot = rev - 1U;
        const struct micros_device_slot_entry *entry = &snap.slots[slot];
        struct micros_device_mmio_map_request req;
        uint64_t va = 0U;
        uint32_t magic;
        uint32_t version;
        uint32_t dev_id;

        if (
            entry->bus_kind != MICROS_DEVICE_BUS_VIRTIO_MMIO
            || (entry->flags & MICROS_DEVICE_SLOT_FLAG_CLAIMED) != 0U
            || entry->physical_base == 0U
            || entry->length < 4096U
        ) {
            continue;
        }
        blk_svc_clear(&req, sizeof(req));
        req.version = MICROS_DEVICE_CONTROL_VERSION;
        req.physical_base = entry->physical_base;
        req.length = entry->length;
        req.quiesce_offset = MICROS_DEVICE_QUIESCE_NONE;
        req.quiesce_value = 0U;
        if (micros_runtime_device_mmio_map(&req, &va) != MICROS_SYSCALL_ABI_OK) {
            continue;
        }
        magic = micros_virtio_user_mmio_read32(NULL, (uintptr_t)va, MICROS_VIRTIO_MMIO_REG_MAGIC_VALUE);
        version = micros_virtio_user_mmio_read32(NULL, (uintptr_t)va, MICROS_VIRTIO_MMIO_REG_VERSION);
        dev_id = micros_virtio_user_mmio_read32(NULL, (uintptr_t)va, MICROS_VIRTIO_MMIO_REG_DEVICE_ID);
        (void)micros_runtime_device_mmio_unmap(va);

        if (
            magic != MICROS_VIRTIO_MMIO_MAGIC
            || version != MICROS_VIRTIO_MMIO_VERSION_MODERN
            || dev_id != MICROS_VIRTIO_DEVICE_ID_BLOCK
        ) {
            continue;
        }
        req.quiesce_offset = MICROS_VIRTIO_MMIO_REG_STATUS;
        req.quiesce_value = 0U;
        va = 0U;
        if (micros_runtime_device_mmio_map(&req, &va) != MICROS_SYSCALL_ABI_OK) {
            continue;
        }
        blk_virtio_dma = (struct micros_virtio_blk_dma *)micros_virtio_align_page(blk_virtio_dma_raw);
        blk_svc_clear(&blk_dma_region, sizeof(blk_dma_region));
        blk_dma_region.va_base = (uintptr_t)blk_virtio_dma;
        blk_dma_region.page_count = sizeof(*blk_virtio_dma) / MICROS_VIRTIO_DMA_PAGE_SIZE;
        if (
            micros_runtime_device_dma_pin(
                blk_dma_region.va_base,
                blk_dma_region.page_count,
                blk_dma_region.pas
            ) != MICROS_SYSCALL_ABI_OK
        ) {
            (void)micros_runtime_device_mmio_unmap(va);
            return false;
        }
        blk_mmio_ops = micros_virtio_user_make_ops(&blk_dma_region);
        if (
            micros_virtio_blk_init_mapped(
                &blk_virtio_dev,
                blk_virtio_dma,
                &blk_mmio_ops,
                (uintptr_t)va,
                slot,
                entry->irq_source
            )
        ) {
            *info_out = blk_virtio_dev.info;
            return true;
        }
        (void)micros_runtime_device_mmio_unmap(va);
        (void)micros_runtime_device_dma_unpin(blk_dma_region.va_base, blk_dma_region.page_count);
    }
    return false;
}

static bool blk_backend_hw_read(
    void *context,
    uint64_t lba,
    uint32_t sector_count,
    uint8_t *dst
)
{
    (void)context;
    if (
        dst == NULL
        || blk_virtio_dma == NULL
        || sector_count == 0U
        || sector_count > MICROS_BLK_MAX_TRANSFER_SECTORS
    ) {
        return false;
    }
    if (
        !micros_virtio_blk_transfer(
            &blk_virtio_dev, &blk_mmio_ops, MICROS_BLK_TRANSFER_READ, lba, sector_count
        )
    ) {
        return false;
    }
    blk_svc_copy(dst, blk_virtio_dma->bounce, (size_t)sector_count * MICROS_BLK_SECTOR_SIZE);
    return true;
}

static bool blk_backend_hw_write(
    void *context,
    uint64_t lba,
    uint32_t sector_count,
    const uint8_t *src
)
{
    (void)context;
    if (
        src == NULL
        || blk_virtio_dma == NULL
        || sector_count == 0U
        || sector_count > MICROS_BLK_MAX_TRANSFER_SECTORS
    ) {
        return false;
    }
    blk_svc_copy(blk_virtio_dma->bounce, src, (size_t)sector_count * MICROS_BLK_SECTOR_SIZE);
    return micros_virtio_blk_transfer(
        &blk_virtio_dev, &blk_mmio_ops, MICROS_BLK_TRANSFER_WRITE, lba, sector_count
    );
}

static bool blk_backend_hw_flush(void *context)
{
    (void)context;
    return micros_virtio_blk_flush(&blk_virtio_dev, &blk_mmio_ops);
}

void micros_service_main(void)
{
    struct micros_blk_device_info info;
    micros_endpoint_t ds_endpoint = MICROS_ENDPOINT_NONE;
    const struct micros_blk_backend backend = {
        .context = NULL,
        .copy_from_caller = blk_backend_copy_from_caller,
        .copy_to_caller = blk_backend_copy_to_caller,
        .hw_read = blk_backend_hw_read,
        .hw_write = blk_backend_hw_write,
        .hw_flush = blk_backend_hw_flush,
    };
    struct micros_ipc_message request;
    struct micros_ipc_message response;
    bool have_reply = false;
    bool reincarnated = false;
    uint64_t reply_token = 0;

    if (!blk_svc_validate_config(&reincarnated)) {
        __builtin_trap();
    }
    blk_svc_clear(&info, sizeof(info));
    if (
        !blk_hw_probe_and_init(&info)
        || !micros_blk_state_initialize(&blk_state, &info)
    ) {
        __builtin_trap();
    }
    if (
        MICROS_BLK_CONFIGURED_DS_SERVICE_ID != 0
        && MICROS_BLK_CONFIGURED_DS_SERVICE_ID
            <= micros_bootstrap_service_config.service_count
    ) {
        ds_endpoint = micros_bootstrap_service_config
            .services[MICROS_BLK_CONFIGURED_DS_SERVICE_ID - 1].endpoint;
    }
    if (!blk_svc_publish_ds(ds_endpoint)) {
        __builtin_trap();
    }
    if (!reincarnated && !blk_svc_send_ready()) {
        __builtin_trap();
    }

    for (;;) {
        micros_runtime_result_t status;

        blk_svc_clear(&request, sizeof(request));
        if (have_reply) {
            status = micros_runtime_reply_receive(
                reply_token,
                &response,
                MICROS_ENDPOINT_ANY,
                &request
            );
            have_reply = false;
            reply_token = 0;
        } else {
            status = micros_runtime_receive(MICROS_ENDPOINT_ANY, &request);
        }
        if (status != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        if (
            request.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION
            || request.reply_token == 0
        ) {
            continue;
        }
        if (
            request.type == MICROS_BLK_MESSAGE_INJECT_FAULT
            && blk_svc_read_u32_le(&request.payload[0]) == MICROS_BLK_PROTOCOL_VERSION
            && blk_svc_bytes_zero(&request.payload[4], 44)
        ) {
            /* Controlled root-only hardware Sv39 store page fault for RS self-healing test. */
#if defined(__riscv)
            uintptr_t fault_va = 0U;
            uint32_t fault_val = UINT32_C(0xdeadc0de);

            __asm__ volatile("sw %0, 0(%1)" :: "r"(fault_val), "r"(fault_va) : "memory");
#endif
            __builtin_trap();
        }
        micros_blk_handle_request(&blk_state, &backend, &request, &response);
        reply_token = request.reply_token;
        have_reply = true;
    }
}

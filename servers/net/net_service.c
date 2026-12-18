#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/virtio/virtio_mmio_user.h"
#include "lib/virtio/virtio_net.h"
#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/device_control.h"
#include "micros/grant.h"
#include "micros/ipc.h"
#include "micros/irq.h"
#include "micros/net.h"
#include "micros/runtime.h"
#include "micros/vfs.h"
#include "servers/net/net_core.h"
#include "servers/net/net_internal.h"

#define MICROS_NET_SERVICE_DATA_MAGIC UINT64_C(0x4e45545352560001)

#ifndef MICROS_NET_CONFIGURED_SERVICE_ID
#define MICROS_NET_CONFIGURED_SERVICE_ID MICROS_NET_SERVICE_ID
#endif

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;

static volatile uint64_t net_service_data = MICROS_NET_SERVICE_DATA_MAGIC;
static struct micros_net_state net_state;
static _Alignas(struct micros_net_info_snapshot) uint8_t net_xfer_buf[MICROS_VFS_TRANSFER_MAX];
_Static_assert(
    sizeof(net_xfer_buf) >= sizeof(struct micros_net_info_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct micros_net_route_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct micros_net_route6_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct micros_net_fw_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct micros_net_conntrack_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct micros_net_wg_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct micros_net_netns_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct micros_net_nat_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct micros_net_bridge_snapshot)
        && sizeof(net_xfer_buf) >= sizeof(struct micros_net_config_req),
    "net_xfer_buf must hold all NET info snapshots and config requests"
);
static uint8_t net_rx_frame_buf[MICROS_NET_ETH_FRAME_MAX];
static struct micros_net_poll_snapshot net_poll_snap;
static uint8_t net_virtio_dma_raw[sizeof(struct micros_virtio_net_dma) + MICROS_VIRTIO_DMA_PAGE_SIZE];
static struct micros_virtio_net_dma *net_virtio_dma;
static struct micros_virtio_dma_region net_dma_region;
static struct micros_virtio_mmio_ops net_mmio_ops;
static struct micros_virtio_net_device net_virtio_dev;

static uint16_t net_bswap16(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static uint32_t net_svc_rd32_le(const uint8_t *b)
{
    return (uint32_t)b[0]
        | ((uint32_t)b[1] << 8)
        | ((uint32_t)b[2] << 16)
        | ((uint32_t)b[3] << 24);
}

static void net_svc_wr32_le(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static bool net_svc_bytes_zero(const uint8_t *b, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (b[i] != 0U) {
            return false;
        }
    }
    return true;
}

static bool net_hw_probe_and_init(struct micros_net_device_info *info_out)
{
    struct micros_device_slot_snapshot snap;

    net_zero(&snap, sizeof(snap));
    if (micros_runtime_device_query_slots(&snap) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    for (uint32_t slot = 0U; slot < snap.slot_count; ++slot) {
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
        net_zero(&req, sizeof(req));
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
            || dev_id != MICROS_VIRTIO_DEVICE_ID_NET
        ) {
            continue;
        }
        req.quiesce_offset = MICROS_VIRTIO_MMIO_REG_STATUS;
        req.quiesce_value = 0U;
        va = 0U;
        if (micros_runtime_device_mmio_map(&req, &va) != MICROS_SYSCALL_ABI_OK) {
            continue;
        }
        net_virtio_dma = (struct micros_virtio_net_dma *)micros_virtio_align_page(net_virtio_dma_raw);
        net_zero(&net_dma_region, sizeof(net_dma_region));
        net_dma_region.va_base = (uintptr_t)net_virtio_dma;
        net_dma_region.page_count = sizeof(*net_virtio_dma) / MICROS_VIRTIO_DMA_PAGE_SIZE;
        if (
            micros_runtime_device_dma_pin(
                net_dma_region.va_base,
                net_dma_region.page_count,
                net_dma_region.pas
            ) != MICROS_SYSCALL_ABI_OK
        ) {
            (void)micros_runtime_device_mmio_unmap(va);
            return false;
        }
        net_mmio_ops = micros_virtio_user_make_ops(&net_dma_region);
        if (
            micros_virtio_net_init_mapped(
                &net_virtio_dev,
                net_virtio_dma,
                &net_mmio_ops,
                (uintptr_t)va,
                slot,
                entry->irq_source
            )
        ) {
            *info_out = net_virtio_dev.info;
            return true;
        }
        (void)micros_runtime_device_mmio_unmap(va);
        (void)micros_runtime_device_dma_unpin(net_dma_region.va_base, net_dma_region.page_count);
    }
    return false;
}

static bool net_hw_tx_frame(void *ctx, const uint8_t *frame, size_t len)
{
    (void)ctx;
    return micros_virtio_net_transmit(&net_virtio_dev, &net_mmio_ops, frame, len);
}

static uint64_t net_hw_now_ms(void *ctx)
{
    uint64_t ms = 0U;

    (void)ctx;
    (void)micros_runtime_device_clock_ms(&ms);
    return ms;
}

static const struct micros_net_io k_net_hw_io = {
    .context = NULL,
    .tx_frame = net_hw_tx_frame,
    .now_ms = net_hw_now_ms,
};

static bool net_svc_validate_config(
    micros_endpoint_t *vfs_ep_out,
    bool *reincarnated_out
)
{
    uint64_t flags = micros_bootstrap_service_config.reserved[0];

    if (
        net_service_data != MICROS_NET_SERVICE_DATA_MAGIC
        || micros_bootstrap_service_config.version != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.manifest_version != MICROS_BOOTSTRAP_MANIFEST_VERSION
        || micros_bootstrap_service_config.service_id != MICROS_NET_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.launcher_endpoint == 0U
        || micros_bootstrap_service_config.self_endpoint == 0U
        || micros_bootstrap_service_config.service_count < MICROS_NET_CONFIGURED_SERVICE_ID
        || micros_bootstrap_service_config.service_count > MICROS_BOOTSTRAP_SERVICE_CAPACITY
        || (flags & ~MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U
        || micros_bootstrap_service_config.reserved[1] != 0U
        || micros_bootstrap_service_config.reserved[2] != 0U
        || micros_bootstrap_service_config.reserved[3] != 0U
    ) {
        return false;
    }
    for (size_t i = 0; i < micros_bootstrap_service_config.service_count; ++i) {
        if (
            micros_bootstrap_service_config.services[i].service_id != i + 1U
            || micros_bootstrap_service_config.services[i].endpoint == 0U
        ) {
            return false;
        }
    }
    for (size_t i = micros_bootstrap_service_config.service_count; i < MICROS_BOOTSTRAP_SERVICE_CAPACITY; ++i) {
        if (
            micros_bootstrap_service_config.services[i].service_id != 0U
            || micros_bootstrap_service_config.services[i].endpoint != 0U
        ) {
            return false;
        }
    }
    *vfs_ep_out = micros_bootstrap_service_config.services[MICROS_VFS_SERVICE_ID - 1U].endpoint;
    if (reincarnated_out != NULL) {
        *reincarnated_out = (flags & MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED) != 0U;
    }
    return *vfs_ep_out != 0U;
}

static bool net_svc_send_ready(void)
{
    struct micros_ipc_message msg;

    net_zero(&msg, sizeof(msg));
    msg.type = MICROS_BOOTSTRAP_MESSAGE_READY;
    net_svc_wr32_le(&msg.payload[0], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    net_svc_wr32_le(&msg.payload[4], MICROS_NET_CONFIGURED_SERVICE_ID);
    net_svc_wr32_le(&msg.payload[8], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    net_svc_wr32_le(&msg.payload[16], micros_bootstrap_service_config.self_endpoint);
    return micros_runtime_call(micros_bootstrap_service_config.launcher_endpoint, &msg)
            == MICROS_SYSCALL_ABI_OK
        && msg.source == micros_bootstrap_service_config.launcher_endpoint
        && msg.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK
        && msg.reply_token == 0U
        && net_svc_rd32_le(&msg.payload[0]) == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && net_svc_rd32_le(&msg.payload[4]) == MICROS_NET_CONFIGURED_SERVICE_ID
        && net_svc_rd32_le(&msg.payload[8]) == MICROS_BOOTSTRAP_MANIFEST_VERSION
        && net_svc_rd32_le(&msg.payload[12]) == 0U
        && net_svc_rd32_le(&msg.payload[16]) == micros_bootstrap_service_config.self_endpoint
        && net_svc_bytes_zero(&msg.payload[20], 28U);
}

static void wire_to_net_addr(
    const struct micros_vfs_socket_addr_wire *wire,
    struct micros_net_addr *out
)
{
    net_zero(out, sizeof(*out));
    out->family = wire->family;
    out->port = net_bswap16(wire->port);
    if (wire->family == MICROS_VFS_AF_INET) {
        net_ipv4_to_bytes(wire->ipv4, out->ip);
    } else if (wire->family == MICROS_VFS_AF_INET6) {
        out->flowinfo = wire->ipv4;
        out->scope_id = wire->reserved;
        net_copy(out->ip, wire->path, 16U);
    }
}

static void net_addr_to_wire(
    const struct micros_net_addr *in,
    struct micros_vfs_socket_addr_wire *wire
)
{
    net_zero(wire, sizeof(*wire));
    wire->family = in->family;
    wire->port = net_bswap16(in->port);
    if (in->family == MICROS_VFS_AF_INET) {
        wire->ipv4 = net_ipv4_from_bytes(in->ip);
    } else if (in->family == MICROS_VFS_AF_INET6) {
        wire->ipv4 = in->flowinfo;
        wire->reserved = in->scope_id;
        net_copy(wire->path, in->ip, 16U);
    }
}

static bool net_svc_drain_rx(void)
{
    size_t rx_len = 0U;

    for (uint32_t budget = 0U; budget < 64U; ++budget) {
        enum micros_virtio_net_rx_status st = micros_virtio_net_receive(
            &net_virtio_dev, &net_mmio_ops, net_rx_frame_buf, sizeof(net_rx_frame_buf), &rx_len
        );

        if (st == MICROS_VIRTIO_NET_RX_EMPTY) {
            return false;
        }
        if (st == MICROS_VIRTIO_NET_RX_TOO_LARGE) {
            /* Single oversized/malformed RX frame was dropped and re-posted; keep draining. */
            continue;
        }
        if (st != MICROS_VIRTIO_NET_RX_OK) {
            return false;
        }
        micros_net_rx_frame(&net_state, &k_net_hw_io, net_rx_frame_buf, rx_len);
    }
    return true;
}

static void build_result(
    struct micros_ipc_message *reply,
    enum micros_vfs_result res,
    uint32_t v0,
    uint32_t v1
)
{
    net_zero(reply, sizeof(*reply));
    reply->type = MICROS_NET_MESSAGE_RESULT;
    net_svc_wr32_le(&reply->payload[0], MICROS_NET_PROTOCOL_VERSION);
    net_svc_wr32_le(&reply->payload[4], (uint32_t)(int32_t)res);
    net_svc_wr32_le(&reply->payload[8], v0);
    net_svc_wr32_le(&reply->payload[12], v1);
}

static void handle_socket_message(
    micros_endpoint_t caller,
    const struct micros_ipc_message *req,
    struct micros_ipc_message *reply
)
{
    uint32_t ver = net_svc_rd32_le(&req->payload[0]);
    uint32_t cmd = net_svc_rd32_le(&req->payload[4]);
    uint32_t handle = net_svc_rd32_le(&req->payload[8]);
    uint32_t arg0 = net_svc_rd32_le(&req->payload[12]);
    uint32_t arg1 = net_svc_rd32_le(&req->payload[16]);
    micros_grant_t grant = net_svc_rd32_le(&req->payload[20]);
    uint32_t grant_len = net_svc_rd32_le(&req->payload[24]);
    struct micros_vfs_socket_wire *wire = (struct micros_vfs_socket_wire *)net_xfer_buf;

    if (ver != MICROS_NET_PROTOCOL_VERSION) {
        build_result(reply, MICROS_VFS_RESULT_BAD_VERSION, 0U, 0U);
        return;
    }

    switch (cmd) {
    case MICROS_NET_SOCK_CREATE: {
        uint16_t domain = (uint16_t)handle;
        uint16_t stype = (uint16_t)(arg0 & 0xffU);
        uint8_t proto = (uint8_t)((arg0 >> 16) & 0xffU);
        bool is_root = (arg0 & 0x8000U) != 0U;
        uint8_t net_ns = (arg1 < MICROS_NET_NS_MAX) ? (uint8_t)arg1 : (uint8_t)MICROS_NET_NS_MAX;
        uint32_t new_h = 0U;
        enum micros_vfs_result r = micros_net_socket_create_ns(
            &net_state, net_ns, domain, stype, proto, is_root, &new_h
        );
        uint16_t pm = r == MICROS_VFS_RESULT_OK ? micros_net_socket_poll_mask(&net_state, new_h) : 0U;

        build_result(reply, r, new_h, (uint32_t)pm << 16);
        return;
    }
    case MICROS_NET_SOCK_BIND: {
        struct micros_net_addr addr;

        if (grant == MICROS_GRANT_NONE || grant_len != sizeof(*wire)) {
            build_result(reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        if (
            micros_runtime_grant_copy_from(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                != MICROS_SYSCALL_ABI_OK
        ) {
            build_result(reply, MICROS_VFS_RESULT_GRANT, 0U, 0U);
            return;
        }
        wire_to_net_addr(&wire->addr, &addr);
        enum micros_vfs_result r = micros_net_socket_bind(&net_state, handle, &addr);
        uint16_t pm = micros_net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, 0U, (uint32_t)pm << 16);
        return;
    }
    case MICROS_NET_SOCK_LISTEN: {
        enum micros_vfs_result r = micros_net_socket_listen(&net_state, handle, arg0);
        uint16_t pm = micros_net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, 0U, (uint32_t)pm << 16);
        return;
    }
    case MICROS_NET_SOCK_ACCEPT: {
        uint32_t new_h = 0U;
        struct micros_net_addr peer;

        if (grant != MICROS_GRANT_NONE && grant_len != sizeof(*wire)) {
            build_result(reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        net_zero(&peer, sizeof(peer));
        enum micros_vfs_result r = micros_net_socket_accept(&net_state, handle, &new_h, &peer);

        if (r == MICROS_VFS_RESULT_OK && grant != MICROS_GRANT_NONE) {
            net_zero(wire, sizeof(*wire));
            net_addr_to_wire(&peer, &wire->addr);
            if (
                micros_runtime_grant_copy_to(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                    != MICROS_SYSCALL_ABI_OK
            ) {
                (void)micros_net_socket_close(&net_state, &k_net_hw_io, new_h);
                build_result(reply, MICROS_VFS_RESULT_GRANT, 0U, 0U);
                return;
            }
        }
        uint16_t listener_pm = micros_net_socket_poll_mask(&net_state, handle);
        uint32_t v1 = r == MICROS_VFS_RESULT_OK
            ? (((uint32_t)micros_net_socket_poll_mask(&net_state, new_h) << 16) | listener_pm)
            : ((uint32_t)listener_pm << 16);

        build_result(reply, r, new_h, v1);
        return;
    }
    case MICROS_NET_SOCK_CONNECT: {
        struct micros_net_addr addr;

        if (grant == MICROS_GRANT_NONE || grant_len != sizeof(*wire)) {
            build_result(reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        if (
            micros_runtime_grant_copy_from(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                != MICROS_SYSCALL_ABI_OK
        ) {
            build_result(reply, MICROS_VFS_RESULT_GRANT, 0U, 0U);
            return;
        }
        wire_to_net_addr(&wire->addr, &addr);
        enum micros_vfs_result r = micros_net_socket_connect(
            &net_state, &k_net_hw_io, handle, &addr, arg0 != 0U
        );
        uint16_t pm = micros_net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, 0U, (uint32_t)pm << 16);
        return;
    }
    case MICROS_NET_SOCK_SEND: {
        size_t sent = 0U;
        struct micros_net_addr dst_addr;
        const struct micros_net_addr *dst_ptr = NULL;

        if (
            grant == MICROS_GRANT_NONE
            || grant_len < sizeof(*wire)
            || grant_len > MICROS_VFS_TRANSFER_MAX
            || arg1 > grant_len - sizeof(*wire)
        ) {
            build_result(reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        if (
            micros_runtime_grant_copy_from(caller, grant, 0U, (uintptr_t)net_xfer_buf, grant_len)
                != MICROS_SYSCALL_ABI_OK
        ) {
            build_result(reply, MICROS_VFS_RESULT_GRANT, 0U, 0U);
            return;
        }
        if (wire->addr.family != MICROS_VFS_AF_UNSPEC) {
            wire_to_net_addr(&wire->addr, &dst_addr);
            dst_ptr = &dst_addr;
        }
        enum micros_vfs_result r = micros_net_socket_send(
            &net_state,
            &k_net_hw_io,
            handle,
            net_xfer_buf + sizeof(*wire),
            arg1,
            arg0,
            dst_ptr,
            &sent
        );
        uint16_t pm = micros_net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, (uint32_t)sent, (uint32_t)pm << 16);
        return;
    }
    case MICROS_NET_SOCK_RECV: {
        size_t got = 0U;
        struct micros_net_addr src_addr;
        uint32_t out_flags = 0U;

        if (
            grant == MICROS_GRANT_NONE
            || grant_len < sizeof(*wire)
            || grant_len > MICROS_VFS_TRANSFER_MAX
            || arg1 > grant_len - sizeof(*wire)
        ) {
            build_result(reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        net_zero(wire, sizeof(*wire));
        net_zero(&src_addr, sizeof(src_addr));
        enum micros_vfs_result r = micros_net_socket_recv(
            &net_state,
            &k_net_hw_io,
            handle,
            net_xfer_buf + sizeof(*wire),
            arg1,
            arg0,
            &got,
            &src_addr,
            &out_flags
        );

        if (r == MICROS_VFS_RESULT_OK) {
            size_t copy_bytes = got < arg1 ? got : arg1;

            net_addr_to_wire(&src_addr, &wire->addr);
            wire->data_len = (uint32_t)got;
            wire->flags = out_flags;
            if (
                micros_runtime_grant_copy_to(
                    caller, grant, 0U, (uintptr_t)net_xfer_buf, sizeof(*wire) + copy_bytes
                ) != MICROS_SYSCALL_ABI_OK
            ) {
                build_result(reply, MICROS_VFS_RESULT_GRANT, 0U, 0U);
                return;
            }
        }
        uint16_t pm = micros_net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, (uint32_t)got, (out_flags & 0xffffU) | ((uint32_t)pm << 16));
        return;
    }
    case MICROS_NET_SOCK_SHUTDOWN: {
        enum micros_vfs_result r = micros_net_socket_shutdown(&net_state, &k_net_hw_io, handle, arg0);
        uint16_t pm = micros_net_socket_poll_mask(&net_state, handle);

        build_result(reply, r, 0U, (uint32_t)pm << 16);
        return;
    }
    case MICROS_NET_SOCK_GETSOCKNAME:
    case MICROS_NET_SOCK_GETPEERNAME: {
        struct micros_net_addr addr;

        if (grant == MICROS_GRANT_NONE || grant_len != sizeof(*wire)) {
            build_result(reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        net_zero(&addr, sizeof(addr));
        enum micros_vfs_result r = (cmd == MICROS_NET_SOCK_GETSOCKNAME)
            ? micros_net_socket_getsockname(&net_state, handle, &addr)
            : micros_net_socket_getpeername(&net_state, handle, &addr);

        if (r == MICROS_VFS_RESULT_OK) {
            net_zero(wire, sizeof(*wire));
            net_addr_to_wire(&addr, &wire->addr);
            if (
                micros_runtime_grant_copy_to(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                    != MICROS_SYSCALL_ABI_OK
            ) {
                build_result(reply, MICROS_VFS_RESULT_GRANT, 0U, 0U);
                return;
            }
        }
        build_result(reply, r, 0U, 0U);
        return;
    }
    case MICROS_NET_SOCK_GETSOCKOPT: {
        uint32_t opt_len = 0U;

        if (grant == MICROS_GRANT_NONE || grant_len != sizeof(*wire)) {
            build_result(reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        net_zero(wire, sizeof(*wire));
        enum micros_vfs_result r = micros_net_socket_getsockopt(
            &net_state, handle, arg0, arg1, wire->opt_val, &opt_len
        );

        if (r == MICROS_VFS_RESULT_OK) {
            wire->data_len = opt_len;
            if (
                micros_runtime_grant_copy_to(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                    != MICROS_SYSCALL_ABI_OK
            ) {
                build_result(reply, MICROS_VFS_RESULT_GRANT, 0U, 0U);
                return;
            }
        }
        build_result(reply, r, opt_len, 0U);
        return;
    }
    case MICROS_NET_SOCK_SETSOCKOPT: {
        if (grant == MICROS_GRANT_NONE || grant_len != sizeof(*wire)) {
            build_result(reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
            return;
        }
        if (
            micros_runtime_grant_copy_from(caller, grant, 0U, (uintptr_t)wire, sizeof(*wire))
                != MICROS_SYSCALL_ABI_OK
        ) {
            build_result(reply, MICROS_VFS_RESULT_GRANT, 0U, 0U);
            return;
        }
        enum micros_vfs_result r = micros_net_socket_setsockopt(
            &net_state, handle, arg0, arg1, wire->opt_val, wire->data_len
        );
        build_result(reply, r, 0U, 0U);
        return;
    }
    default:
        build_result(reply, MICROS_VFS_RESULT_BAD_TYPE, 0U, 0U);
        return;
    }
}

void micros_service_main(void)
{
    micros_endpoint_t vfs_ep = 0U;
    struct micros_net_device_info dev_info;
    micros_irq_hook_t irq_hook = MICROS_IRQ_HOOK_NONE;
    struct micros_ipc_message msg;
    struct micros_ipc_message reply;

    bool reincarnated = false;

    if (!net_svc_validate_config(&vfs_ep, &reincarnated)) {
        __builtin_trap();
    }
    net_zero(&dev_info, sizeof(dev_info));
    if (!net_hw_probe_and_init(&dev_info)) {
        __builtin_trap();
    }
    micros_net_init(&net_state, dev_info.mac);
    if (dev_info.irq_source != 0U) {
        (void)micros_runtime_irq_register(
            dev_info.irq_source,
            MICROS_IRQ_FLAG_EXCLUSIVE,
            UINT64_C(1) << MICROS_KERNEL_EVENT_IRQ_SHIFT,
            &irq_hook
        );
    }
    if (!reincarnated && !net_svc_send_ready()) {
        __builtin_trap();
    }
    micros_net_dhcp_start(&net_state, &k_net_hw_io);
    if (reincarnated) {
        (void)micros_runtime_notify(vfs_ep, MICROS_VFS_NET_EVENT_READY);
    }

    for (;;) {
        bool rx_more = net_svc_drain_rx();

        micros_net_tick(&net_state, &k_net_hw_io);
        if (!rx_more) {
            rx_more = net_svc_drain_rx();
        }
        if (micros_net_consume_readiness_dirty(&net_state)) {
            (void)micros_runtime_notify(vfs_ep, MICROS_VFS_NET_EVENT_READY);
        }

        uint64_t now_ms = net_hw_now_ms(NULL);
        uint64_t wait_ms = micros_net_next_timeout_ms(&net_state, now_ms);
        micros_runtime_result_t r;

        net_zero(&msg, sizeof(msg));
        if (!rx_more && wait_ms == 0U && irq_hook != MICROS_IRQ_HOOK_NONE) {
            r = micros_runtime_receive(MICROS_ENDPOINT_ANY, &msg);
        } else {
            if (rx_more) {
                wait_ms = 1U;
            } else if (wait_ms == 0U) {
                wait_ms = 10U;
            }
            uint64_t ns = wait_ms * UINT64_C(1000000);

            if (ns < UINT64_C(5000000)) {
                ns = UINT64_C(5000000);
            }
            if (ns > UINT64_C(250000000)) {
                ns = UINT64_C(250000000);
            }
            r = micros_runtime_receive_timed(MICROS_ENDPOINT_ANY, 0U, false, ns, &msg);
        }
        if (r == MICROS_SYSCALL_ABI_TIMED_OUT) {
            continue;
        }
        if (r != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        if (msg.type == MICROS_IPC_TYPE_KERNEL_ALARM) {
            continue;
        }
        if (msg.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION) {
            if (msg.source == MICROS_ENDPOINT_NONE) {
                uint64_t events = (uint64_t)net_svc_rd32_le(&msg.payload[0])
                    | ((uint64_t)net_svc_rd32_le(&msg.payload[4]) << 32);

                if ((events & MICROS_KERNEL_EVENT_IRQ_MASK) != 0U) {
                    net_svc_drain_rx();
                    if (irq_hook != MICROS_IRQ_HOOK_NONE) {
                        (void)micros_runtime_irq_reenable(irq_hook);
                    }
                }
            }
            continue;
        }
        if (msg.source != vfs_ep || msg.reply_token == 0U) {
            if (msg.reply_token != 0U) {
                build_result(&reply, MICROS_VFS_RESULT_CALLER, 0U, 0U);
                (void)micros_runtime_reply(msg.reply_token, &reply);
            }
            continue;
        }
        if (msg.type == MICROS_NET_MESSAGE_SOCKET) {
            handle_socket_message(msg.source, &msg, &reply);
        } else if (msg.type == MICROS_NET_MESSAGE_CLOSE) {
            uint32_t ver = net_svc_rd32_le(&msg.payload[0]);
            uint32_t h = net_svc_rd32_le(&msg.payload[4]);

            if (ver != MICROS_NET_PROTOCOL_VERSION) {
                build_result(&reply, MICROS_VFS_RESULT_BAD_VERSION, 0U, 0U);
            } else {
                enum micros_vfs_result cr = micros_net_socket_close(&net_state, &k_net_hw_io, h);

                build_result(&reply, cr, 0U, 0U);
            }
        } else if (msg.type == MICROS_NET_MESSAGE_POLL_MASKS) {
            uint32_t ver = net_svc_rd32_le(&msg.payload[0]);
            micros_grant_t g = net_svc_rd32_le(&msg.payload[4]);

            if (ver != MICROS_NET_PROTOCOL_VERSION) {
                build_result(&reply, MICROS_VFS_RESULT_BAD_VERSION, 0U, 0U);
            } else if (g == MICROS_GRANT_NONE) {
                build_result(&reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
            } else {
                micros_net_fill_poll_snapshot(&net_state, &net_poll_snap);
                if (
                    micros_runtime_grant_copy_to(
                        msg.source, g, 0U, (uintptr_t)&net_poll_snap, sizeof(net_poll_snap)
                    ) != MICROS_SYSCALL_ABI_OK
                ) {
                    build_result(&reply, MICROS_VFS_RESULT_GRANT, 0U, 0U);
                } else {
                    build_result(&reply, MICROS_VFS_RESULT_OK, net_poll_snap.count, 0U);
                }
            }
        } else if (msg.type == MICROS_NET_MESSAGE_INFO) {
            uint32_t ver = net_svc_rd32_le(&msg.payload[0]);
            micros_grant_t g = net_svc_rd32_le(&msg.payload[4]);
            uint32_t glen = net_svc_rd32_le(&msg.payload[8]);
            uint32_t subkind = net_svc_rd32_le(&msg.payload[12]);
            uint32_t caller_ns_u32 = net_svc_rd32_le(&msg.payload[16]);

            if (ver != MICROS_NET_PROTOCOL_VERSION) {
                build_result(&reply, MICROS_VFS_RESULT_BAD_VERSION, 0U, 0U);
            } else if (g == MICROS_GRANT_NONE || caller_ns_u32 >= MICROS_NET_NS_MAX) {
                build_result(&reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
            } else {
                micros_net_tick(&net_state, &k_net_hw_io);
                size_t want_len = 0U;
                uint32_t count_v0 = 0U;
                uint64_t now_ms = net_hw_now_ms(NULL);
                uint8_t cns = (uint8_t)caller_ns_u32;

                if (subkind == MICROS_NET_INFO_SUBKIND_MAIN) {
                    struct micros_net_info_snapshot *snap =
                        (struct micros_net_info_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        micros_net_fill_info_snapshot_ns(&net_state, cns, snap);
                        count_v0 = snap->socket_count;
                    }
                } else if (subkind == MICROS_NET_INFO_SUBKIND_ROUTES) {
                    struct micros_net_route_snapshot *snap =
                        (struct micros_net_route_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        micros_net_fill_route_snapshot_ns(&net_state, cns, snap);
                        count_v0 = snap->count;
                    }
                } else if (subkind == MICROS_NET_INFO_SUBKIND_FW) {
                    struct micros_net_fw_snapshot *snap =
                        (struct micros_net_fw_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        micros_net_fill_fw_snapshot_ns(&net_state, cns, now_ms, snap);
                        count_v0 = snap->rule_count;
                    }
                } else if (subkind == MICROS_NET_INFO_SUBKIND_CONNTRACK) {
                    struct micros_net_conntrack_snapshot *snap =
                        (struct micros_net_conntrack_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        micros_net_fill_conntrack_snapshot_ns(&net_state, cns, now_ms, snap);
                        count_v0 = snap->count;
                    }
                } else if (subkind == MICROS_NET_INFO_SUBKIND_WG) {
                    struct micros_net_wg_snapshot *snap =
                        (struct micros_net_wg_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        if (cns == 0U) {
                            micros_net_fill_wg_snapshot(&net_state, snap);
                        } else {
                            net_zero(snap, sizeof(*snap));
                            snap->version = MICROS_NET_PROTOCOL_VERSION;
                        }
                        count_v0 = snap->peer_count;
                    }
                } else if (subkind == MICROS_NET_INFO_SUBKIND_NETNS) {
                    struct micros_net_netns_snapshot *snap =
                        (struct micros_net_netns_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        micros_net_fill_netns_snapshot(&net_state, cns, snap);
                        count_v0 = snap->veth_count;
                    }
                } else if (subkind == MICROS_NET_INFO_SUBKIND_NAT) {
                    struct micros_net_nat_snapshot *snap =
                        (struct micros_net_nat_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        micros_net_fill_nat_snapshot(&net_state, cns, now_ms, snap);
                        count_v0 = snap->entry_count;
                    }
                } else if (subkind == MICROS_NET_INFO_SUBKIND_BRIDGE) {
                    struct micros_net_bridge_snapshot *snap =
                        (struct micros_net_bridge_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        micros_net_fill_bridge_snapshot(&net_state, cns, now_ms, snap);
                        count_v0 = snap->bridge_count;
                    }
                } else if (subkind == MICROS_NET_INFO_SUBKIND_ROUTES6) {
                    struct micros_net_route6_snapshot *snap =
                        (struct micros_net_route6_snapshot *)net_xfer_buf;

                    want_len = sizeof(*snap);
                    if (glen == want_len) {
                        micros_net_fill_route6_snapshot_ns(&net_state, cns, snap);
                        count_v0 = snap->count;
                    }
                }
                if (want_len == 0U || glen != want_len) {
                    build_result(&reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
                } else if (
                    micros_runtime_grant_copy_to(
                        msg.source, g, 0U, (uintptr_t)net_xfer_buf, want_len
                    ) != MICROS_SYSCALL_ABI_OK
                ) {
                    build_result(&reply, MICROS_VFS_RESULT_GRANT, 0U, 0U);
                } else {
                    build_result(&reply, MICROS_VFS_RESULT_OK, count_v0, 0U);
                }
            }
        } else if (msg.type == MICROS_NET_MESSAGE_CONFIG) {
            uint32_t ver = net_svc_rd32_le(&msg.payload[0]);
            micros_grant_t g = net_svc_rd32_le(&msg.payload[4]);
            uint32_t glen = net_svc_rd32_le(&msg.payload[8]);
            struct micros_net_config_req *creq =
                (struct micros_net_config_req *)net_xfer_buf;

            if (ver != MICROS_NET_PROTOCOL_VERSION) {
                build_result(&reply, MICROS_VFS_RESULT_BAD_VERSION, 0U, 0U);
            } else if (g == MICROS_GRANT_NONE || glen != sizeof(*creq)) {
                build_result(&reply, MICROS_VFS_RESULT_MALFORMED, 0U, 0U);
            } else if (
                micros_runtime_grant_copy_from(
                    msg.source, g, 0U, (uintptr_t)creq, sizeof(*creq)
                ) != MICROS_SYSCALL_ABI_OK
            ) {
                build_result(&reply, MICROS_VFS_RESULT_GRANT, 0U, 0U);
            } else if (creq->version == MICROS_NET_PROTOCOL_VERSION
                && creq->cmd == MICROS_NET_CFG_INJECT_FAULT) {
                /* Controlled root-only hardware Sv39 store page fault for RS self-healing test. */
#if defined(__riscv)
                uintptr_t fault_va = 0U;
                uint32_t fault_val = UINT32_C(0xdeadc0de);

                __asm__ volatile("sw %0, 0(%1)" :: "r"(fault_val), "r"(fault_va) : "memory");
#endif
                __builtin_trap();
            } else {
                uint32_t v0 = 0U;
                enum micros_vfs_result cr = micros_net_config(&net_state, &k_net_hw_io, creq, &v0);

                net_wg_zero(creq, sizeof(*creq));
                build_result(&reply, cr, v0, 0U);
            }
        } else {
            build_result(&reply, MICROS_VFS_RESULT_BAD_TYPE, 0U, 0U);
        }
        (void)micros_runtime_reply(msg.reply_token, &reply);
    }
}

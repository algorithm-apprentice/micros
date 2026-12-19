#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/ipc.h"
#include "micros/irq.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"
#include "tests/qemu/irq_routing_protocol.h"

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;

static volatile uint64_t rs_irq_data = UINT64_C(0x5253495251000003);

static void clear_bytes(void *dst, size_t n)
{
    uint8_t *p = dst;

    for (size_t i = 0; i < n; ++i) {
        p[i] = 0;
    }
}

static void copy_bytes(uint8_t *dst, const uint8_t *src, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        dst[i] = src[i];
    }
}

static void write_u32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t read_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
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
    write_u32_le(&msg.payload[4], MICROS_IRQ_TEST_RS_SERVICE_ID);
    write_u32_le(&msg.payload[8], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(&msg.payload[16], micros_bootstrap_service_config.self_endpoint);
    return micros_runtime_call(micros_bootstrap_service_config.launcher_endpoint, &msg)
        == MICROS_SYSCALL_ABI_OK
        && msg.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK;
}

void micros_service_main(void)
{
    micros_endpoint_t peer_ep;

    if (rs_irq_data != UINT64_C(0x5253495251000003) || !send_ready()) {
        __builtin_trap();
    }
    peer_ep = micros_bootstrap_service_config.services[
        MICROS_IRQ_TEST_PEER_SERVICE_ID - 1
    ].endpoint;

    for (;;) {
        struct micros_ipc_message req;
        struct micros_ipc_message rep;

        clear_bytes(&req, sizeof(req));
        if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &req) != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        if (req.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION) {
            continue;
        }
        clear_bytes(&rep, sizeof(rep));
        rep.type = MICROS_IRQ_MSG_REPLY;
        if (req.type == MICROS_IRQ_MSG_RS_SET_POLICY) {
            micros_endpoint_t target = read_u32_le(&req.payload[0]);
            uint32_t mask = read_u32_le(&req.payload[4]);
            micros_runtime_result_t r = micros_runtime_irq_set_policy(target, mask);

            write_u32_le(&rep.payload[0], (uint32_t)(int32_t)r);
        } else if (req.type == MICROS_IRQ_MSG_RS_QUERY) {
            uint32_t source = read_u32_le(&req.payload[0]);
            struct micros_irq_source_info info;
            micros_runtime_result_t r;

            clear_bytes(&info, sizeof(info));
            r = micros_runtime_irq_query(source, &info);
            write_u32_le(&rep.payload[0], (uint32_t)(int32_t)r);
            copy_bytes(&rep.payload[8], (const uint8_t *)&info, sizeof(info));
        } else if (req.type == MICROS_IRQ_MSG_RS_FORWARD_PEER) {
            struct micros_ipc_message fwd;

            clear_bytes(&fwd, sizeof(fwd));
            fwd.type = read_u32_le(&req.payload[0]);
            copy_bytes(&fwd.payload[0], &req.payload[8], 16);
            if (micros_runtime_call(peer_ep, &fwd) != MICROS_SYSCALL_ABI_OK) {
                write_u32_le(&rep.payload[0], (uint32_t)(int32_t)-701);
            } else {
                copy_bytes(&rep.payload[0], &fwd.payload[0], 16);
            }
        } else if (req.type == MICROS_IRQ_MSG_RS_SET_AFFINITY) {
            uint32_t source = read_u32_le(&req.payload[0]);
            uint64_t target_hart = read_u64_le(&req.payload[8]);
            micros_runtime_result_t r = micros_runtime_irq_set_affinity(source, target_hart);

            write_u32_le(&rep.payload[0], (uint32_t)(int32_t)r);
        } else if (req.type == MICROS_IRQ_MSG_RS_GET_AFFINITY) {
            uint32_t source = read_u32_le(&req.payload[0]);
            struct micros_irq_affinity_info info;
            micros_runtime_result_t r;

            clear_bytes(&info, sizeof(info));
            r = micros_runtime_irq_get_affinity(source, &info);
            write_u32_le(&rep.payload[0], (uint32_t)(int32_t)r);
            copy_bytes(&rep.payload[8], (const uint8_t *)&info, sizeof(info));
        } else {
            write_u32_le(&rep.payload[0], (uint32_t)(int32_t)-799);
        }
        if (micros_runtime_reply(req.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
    }
}

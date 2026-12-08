#include "micros/bootstrap.h"
#include "micros/bootstrap_control.h"
#include "micros/ipc.h"
#include "micros/irq.h"
#include "micros/runtime.h"
#include "micros/syscall_abi.h"
#include "micros/tty.h"
#include "tests/qemu/irq_routing_protocol.h"

volatile struct micros_bootstrap_service_config micros_bootstrap_service_config;

static micros_irq_hook_t peer_hook;
static uint64_t latched_irq_events;
static uint32_t peer_irq_count;
static volatile uint64_t peer_data = UINT64_C(0x5045455249525102);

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
    write_u32_le(&msg.payload[4], MICROS_IRQ_TEST_PEER_SERVICE_ID);
    write_u32_le(&msg.payload[8], MICROS_BOOTSTRAP_MANIFEST_VERSION);
    write_u32_le(&msg.payload[16], micros_bootstrap_service_config.self_endpoint);
    return micros_runtime_call(micros_bootstrap_service_config.launcher_endpoint, &msg)
        == MICROS_SYSCALL_ABI_OK
        && msg.type == MICROS_BOOTSTRAP_MESSAGE_READY_ACK;
}

void micros_service_main(void)
{
    micros_endpoint_t client_ep;

    if (peer_data != UINT64_C(0x5045455249525102) || !send_ready()) {
        __builtin_trap();
    }
    client_ep = micros_bootstrap_service_config.services[
        MICROS_IRQ_TEST_CLIENT_SERVICE_ID - 1
    ].endpoint;
    /* Wait for BOOTSTRAP_SEALED (delivered exclusively to PM) then kick client-vfs. */
    for (;;) {
        struct micros_ipc_message notif;

        clear_bytes(&notif, sizeof(notif));
        if (micros_runtime_receive(MICROS_ENDPOINT_ANY, &notif) != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
        if (notif.type == MICROS_IPC_TYPE_KERNEL_NOTIFICATION
            && (read_u64_le(&notif.payload[0]) & MICROS_KERNEL_EVENT_BOOTSTRAP_SEALED) != 0) {
            struct micros_ipc_message start;

            clear_bytes(&start, sizeof(start));
            start.type = MICROS_IRQ_MSG_START;
            if (micros_runtime_call(client_ep, &start) != MICROS_SYSCALL_ABI_OK) {
                __builtin_trap();
            }
            break;
        }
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

            if ((ev & MICROS_IRQ_TEST_PEER_NOTIFY_BIT) != 0) {
                latched_irq_events |= ev;
                ++peer_irq_count;
            }
            continue;
        }

        uint32_t source = read_u32_le(&req.payload[0]);
        uint64_t foreign_hook = read_u64_le(&req.payload[8]);
        micros_irq_hook_t bad = 0;

        clear_bytes(&rep, sizeof(rep));
        rep.type = MICROS_IRQ_MSG_REPLY;
        if (req.type == MICROS_IRQ_MSG_PEER_PRE_POLICY) {
            /* Zero static IRQ authority -> register & set_policy must fail UNAUTHORIZED */
            if (micros_runtime_irq_register(source, MICROS_IRQ_FLAG_SHARED,
                                            MICROS_IRQ_TEST_PEER_NOTIFY_BIT, &bad)
                    != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
                rc = -501;
            } else if (micros_runtime_irq_set_policy(
                           micros_bootstrap_service_config.self_endpoint,
                           UINT32_C(1) << source)
                           != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
                rc = -502;
            } else {
                rc = 0;
            }
        } else if (req.type == MICROS_IRQ_MSG_PEER_REGISTER) {
            /* Policy now includes source + UART source 10; UART 10 must be STATE,
             * EXCLUSIVE on shared source must be STATE, wrong-owner hook UNAUTHORIZED. */
            if (micros_runtime_irq_register(MICROS_TTY_UART_IRQ_SOURCE, MICROS_IRQ_FLAG_SHARED,
                                            MICROS_IRQ_TEST_PEER_NOTIFY_BIT, &bad)
                    != MICROS_SYSCALL_ABI_STATE) {
                rc = -511;
            } else if (micros_runtime_irq_register(source, MICROS_IRQ_FLAG_EXCLUSIVE,
                                                   MICROS_IRQ_TEST_PEER_NOTIFY_BIT, &bad)
                    != MICROS_SYSCALL_ABI_STATE) {
                rc = -512;
            } else if (micros_runtime_irq_register(source, MICROS_IRQ_FLAG_SHARED,
                                                   MICROS_IRQ_TEST_PEER_NOTIFY_BIT, &peer_hook)
                    != MICROS_SYSCALL_ABI_OK || peer_hook == MICROS_IRQ_HOOK_NONE) {
                rc = -513;
            } else if (micros_runtime_irq_reenable(foreign_hook)
                    != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
                rc = -514;
            } else {
                rc = 0;
            }
        } else if (req.type == MICROS_IRQ_MSG_PEER_CONSUME_REENABLE) {
            if ((latched_irq_events & MICROS_IRQ_TEST_PEER_NOTIFY_BIT) == 0) {
                rc = -521;
            } else {
                latched_irq_events &= ~MICROS_IRQ_TEST_PEER_NOTIFY_BIT;
                if (micros_runtime_irq_reenable(peer_hook) != MICROS_SYSCALL_ABI_OK) {
                    rc = -522;
                } else {
                    rc = 0;
                }
            }
            write_u32_le(&rep.payload[4], peer_irq_count);
        } else if (req.type == MICROS_IRQ_MSG_PEER_VERIFY_REVOKED) {
            /* Stale revoked hook rejected with STATE; re-register rejected UNAUTHORIZED */
            if (micros_runtime_irq_reenable(peer_hook) != MICROS_SYSCALL_ABI_STATE) {
                rc = -531;
            } else if (micros_runtime_irq_register(source, MICROS_IRQ_FLAG_SHARED,
                                                   MICROS_IRQ_TEST_PEER_NOTIFY_BIT, &bad)
                    != MICROS_SYSCALL_ABI_UNAUTHORIZED) {
                rc = -532;
            } else {
                rc = 0;
            }
            write_u32_le(&rep.payload[4], peer_irq_count);
        }
        write_u32_le(&rep.payload[0], (uint32_t)rc);
        if (micros_runtime_reply(req.reply_token, &rep) != MICROS_SYSCALL_ABI_OK) {
            __builtin_trap();
        }
    }
}

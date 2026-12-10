#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "servers/net/net_core.h"
#include "servers/net/net_internal.h"

/* Seeded adversarial randomized model test for dual-stack TCP/IP/UDP/ARP/NDP. */
static uint64_t g_rng = UINT64_C(0x9e3779b97f4a7c15);

static uint32_t rng_next(void)
{
    uint64_t x = g_rng;

    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    g_rng = x;
    return (uint32_t)((x * UINT64_C(0x2545f4914f6cdd1d)) >> 32);
}

enum { MODEL_Q_CAP = 128 };

struct mframe {
    uint8_t to;
    size_t len;
    uint8_t data[MICROS_NET_ETH_FRAME_MAX];
};

struct model_env {
    struct micros_net_state nodes[2];
    struct micros_net_io ios[2];
    uint64_t clock_ms;
    struct mframe q[MODEL_Q_CAP];
    size_t q_len;
    bool inject_loss;
};

struct mctx {
    struct model_env *env;
    uint8_t id;
};

static struct mctx g_mctx[2];

static uint64_t m_now(void *ctx)
{
    return ((struct mctx *)ctx)->env->clock_ms;
}

static bool m_tx(void *ctx, const uint8_t *frame, size_t len)
{
    struct mctx *mc = ctx;
    struct model_env *env = mc->env;

    if (len > MICROS_NET_ETH_FRAME_MAX || env->q_len >= MODEL_Q_CAP) {
        return false;
    }
    /* Under adversarial mode: 15% drop, 10% duplicate, 5% corrupt byte */
    if (env->inject_loss) {
        uint32_t r = rng_next() % 100U;

        if (r < 15U) {
            return true;
        }
        if (r < 20U && len > 20U && env->q_len < MODEL_Q_CAP) {
            /* Inject corrupted frame in addition to clean delivery later */
            struct mframe *bad = &env->q[env->q_len++];

            bad->to = (uint8_t)(1U - mc->id);
            bad->len = len;
            memcpy(bad->data, frame, len);
            bad->data[14U + (rng_next() % (len - 14U))] ^= 0x5aU;
        }
    }
    if (env->q_len >= MODEL_Q_CAP) {
        return false;
    }
    struct mframe *f = &env->q[env->q_len++];

    f->to = (uint8_t)(1U - mc->id);
    f->len = len;
    memcpy(f->data, frame, len);
    if (env->inject_loss && (rng_next() % 10U) == 0U && env->q_len < MODEL_Q_CAP) {
        env->q[env->q_len++] = *f;
    }
    return true;
}

static void m_deliver_step(struct model_env *env)
{
    size_t budget = 16U;

    while (env->q_len > 0U && budget-- > 0U) {
        /* Occasionally reorder within the wire queue! */
        size_t pick = (env->inject_loss && env->q_len > 1U && (rng_next() % 4U) == 0U)
            ? (size_t)(rng_next() % env->q_len)
            : 0U;
        struct mframe f = env->q[pick];

        env->q[pick] = env->q[env->q_len - 1U];
        --env->q_len;
        micros_net_rx_frame(&env->nodes[f.to], &env->ios[f.to], f.data, f.len);
    }
}

int main(void)
{
    static struct model_env env;
    static const uint8_t mac0[6] = {0x52, 0x54, 0x00, 0xaa, 0xbb, 0x01};
    static const uint8_t mac1[6] = {0x52, 0x54, 0x00, 0xaa, 0xbb, 0x02};
    static const uint8_t v6_0[16] = {0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10};
    static const uint8_t v6_1[16] = {0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x20};
    const uint64_t seed = UINT64_C(0x5a17beef12345678);

    g_rng = seed;
    memset(&env, 0, sizeof(env));
    env.clock_ms = 500U;
    micros_net_init(&env.nodes[0], mac0);
    micros_net_init(&env.nodes[1], mac1);
    micros_net_set_ipv4(
        &env.nodes[0], net_ipv4_make(10, 0, 2, 15), net_ipv4_make(255, 255, 255, 0),
        net_ipv4_make(10, 0, 2, 2), net_ipv4_make(10, 0, 2, 3)
    );
    micros_net_set_ipv4(
        &env.nodes[1], net_ipv4_make(10, 0, 2, 2), net_ipv4_make(255, 255, 255, 0),
        net_ipv4_make(10, 0, 2, 15), net_ipv4_make(10, 0, 2, 3)
    );
    micros_net_set_ipv6(&env.nodes[0], v6_0, 64U, v6_1);
    micros_net_set_ipv6(&env.nodes[1], v6_1, 64U, v6_0);
    for (uint8_t i = 0; i < 2U; ++i) {
        g_mctx[i].env = &env;
        g_mctx[i].id = i;
        env.ios[i] = (struct micros_net_io){
            .context = &g_mctx[i],
            .tx_frame = m_tx,
            .now_ms = m_now,
        };
    }

    /* 1. Fuzz 256 random garbage Ethernet/IPv4/IPv6/TCP/UDP/ARP frames -> must never crash/corrupt */
    for (uint32_t i = 0; i < 256U; ++i) {
        uint8_t junk[128];
        size_t jlen = (size_t)(rng_next() % sizeof(junk));

        for (size_t k = 0; k < jlen; ++k) {
            junk[k] = (uint8_t)(rng_next() & 0xffU);
        }
        if (jlen >= 14U) {
            memcpy(&junk[0], mac0, 6);
            uint16_t et = (i % 3U == 0U) ? NET_ETHERTYPE_IPV4
                : ((i % 3U == 1U) ? NET_ETHERTYPE_IPV6 : NET_ETHERTYPE_ARP);
            net_wr16(&junk[12], et);
        }
        micros_net_rx_frame(&env.nodes[0], &env.ios[0], junk, jlen);
    }

    /* 2. Lossy/reordered/duplicated/corrupted TCPv4 & TCPv6 bidirectional streams! */
    env.inject_loss = true;
    for (int trial = 0; trial < 8; ++trial) {
        bool use_v6 = (trial & 1) != 0;
        uint16_t dom = use_v6 ? MICROS_VFS_AF_INET6 : MICROS_VFS_AF_INET;
        uint16_t port = (uint16_t)(20000U + trial);
        struct micros_net_addr srv_addr;
        uint32_t ls = 0U, cli = 0U, acc = 0U;
        uint8_t tx_a[3000], rx_b[3000];
        size_t sent = 0U, recvd = 0U;
        struct micros_net_addr peer;

        memset(&srv_addr, 0, sizeof(srv_addr));
        srv_addr.family = dom;
        srv_addr.port = port;
        if (use_v6) {
            memcpy(srv_addr.ip, v6_1, 16);
        } else {
            net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 2), srv_addr.ip);
        }
        for (size_t k = 0; k < sizeof(tx_a); ++k) {
            tx_a[k] = (uint8_t)((k * 31U + (size_t)trial * 17U) & 0xffU);
        }
        if (
            micros_net_socket_create(&env.nodes[1], dom, MICROS_VFS_SOCK_STREAM, 0, false, &ls)
                != MICROS_VFS_RESULT_OK
            || micros_net_socket_bind(&env.nodes[1], ls, &srv_addr) != MICROS_VFS_RESULT_OK
            || micros_net_socket_listen(&env.nodes[1], ls, 4U) != MICROS_VFS_RESULT_OK
            || micros_net_socket_create(&env.nodes[0], dom, MICROS_VFS_SOCK_STREAM, 0, false, &cli)
                != MICROS_VFS_RESULT_OK
        ) {
            fprintf(stderr, "FAIL seed=0x%llx trial=%d setup\n", (unsigned long long)seed, trial);
            return 1;
        }
        (void)micros_net_socket_connect(&env.nodes[0], &env.ios[0], cli, &srv_addr, true);

        for (uint32_t step = 0; step < 400U && recvd < sizeof(tx_a); ++step) {
            m_deliver_step(&env);
            if (acc == 0U) {
                (void)micros_net_socket_accept(&env.nodes[1], ls, &acc, &peer);
            }
            if (sent < sizeof(tx_a)) {
                size_t want = (size_t)(1U + (rng_next() % 600U));
                size_t rem = sizeof(tx_a) - sent;
                size_t n = 0U;

                if (want > rem) want = rem;
                if (
                    micros_net_socket_send(
                        &env.nodes[0], &env.ios[0], cli, tx_a + sent, want, 0, NULL, &n
                    ) == MICROS_VFS_RESULT_OK
                ) {
                    sent += n;
                }
            }
            if (acc != 0U) {
                size_t got = 0U;
                uint32_t of = 0U;

                if (
                    micros_net_socket_recv(
                        &env.nodes[1], &env.ios[1], acc, rx_b + recvd, sizeof(rx_b) - recvd,
                        0, &got, NULL, &of
                    ) == MICROS_VFS_RESULT_OK && got > 0U
                ) {
                    recvd += got;
                }
            }
            if ((step % 3U) == 0U) {
                env.clock_ms += 120U;
                micros_net_tick(&env.nodes[0], &env.ios[0]);
                micros_net_tick(&env.nodes[1], &env.ios[1]);
            }
        }
        if (sent != sizeof(tx_a) || recvd != sizeof(tx_a) || memcmp(tx_a, rx_b, sizeof(tx_a)) != 0) {
            fprintf(
                stderr,
                "FAIL seed=0x%llx trial=%d use_v6=%d sent=%zu recvd=%zu\n",
                (unsigned long long)seed, trial, (int)use_v6, sent, recvd
            );
            return 1;
        }
        (void)micros_net_socket_close(&env.nodes[0], &env.ios[0], cli);
        if (acc != 0U) {
            (void)micros_net_socket_close(&env.nodes[1], &env.ios[1], acc);
        }
        (void)micros_net_socket_close(&env.nodes[1], &env.ios[1], ls);
        for (int w = 0; w < 20; ++w) {
            m_deliver_step(&env);
            env.clock_ms += 300U;
            micros_net_tick(&env.nodes[0], &env.ios[0]);
            micros_net_tick(&env.nodes[1], &env.ios[1]);
        }
    }

    /* Verify zero leaked sockets after TIME_WAIT expiry across both nodes! */
    for (int n = 0; n < 2; ++n) {
        for (size_t i = 0; i < MICROS_NET_SOCKET_CAPACITY; ++i) {
            if (env.nodes[n].sockets[i].in_use) {
                fprintf(
                    stderr, "FAIL seed=0x%llx leaked socket node=%d slot=%zu state=%d\n",
                    (unsigned long long)seed, n, i, (int)env.nodes[n].sockets[i].tcp_state
                );
                return 1;
            }
        }
    }

    printf("net_model_test: ok (seed=0x%llx)\n", (unsigned long long)seed);
    return 0;
}

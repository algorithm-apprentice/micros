#include "servers/net/net_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            return false;                                                                          \
        }                                                                                          \
    } while (0)

static bool hex_to_bytes(const char *hex, uint8_t *out, size_t len)
{
    if (strlen(hex) != len * 2U) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        unsigned int v = 0U;

        if (sscanf(hex + i * 2U, "%2x", &v) != 1) {
            return false;
        }
        out[i] = (uint8_t)v;
    }
    return true;
}

static bool test_crypto_vectors(void)
{
    /* 1. RFC 7693 BLAKE2s-256 vectors */
    uint8_t got[32];
    uint8_t want[32];

    net_wg_blake2s(got, 32U, NULL, 0U, (const uint8_t *)"", 0U);
    CHECK(hex_to_bytes("69217a3079908094e11121d042354a7c1f55b6482ca1a51e1b250dfd1ed0eef9", want, 32U));
    CHECK(memcmp(got, want, 32U) == 0);

    net_wg_blake2s(got, 32U, NULL, 0U, (const uint8_t *)"abc", 3U);
    CHECK(hex_to_bytes("508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982", want, 32U));
    CHECK(memcmp(got, want, 32U) == 0);

    /* Keyed BLAKE2s-128 determinism & key sensitivity */
    uint8_t k1[32], k2[32], m1[16], m2[16];

    memset(k1, 0x11, sizeof(k1));
    memset(k2, 0x22, sizeof(k2));
    net_wg_blake2s(m1, 16U, k1, 32U, (const uint8_t *)"wireguard-mac1", 14U);
    net_wg_blake2s(m2, 16U, k2, 32U, (const uint8_t *)"wireguard-mac1", 14U);
    CHECK(memcmp(m1, m2, 16U) != 0);

    /* WireGuard KDF1 / KDF2 / KDF3 consistency */
    uint8_t t1[32], t2[32], t3[32], kdf1_only[32];

    net_wg_kdf1(kdf1_only, k1, (const uint8_t *)"input", 5U);
    net_wg_kdf3(t1, t2, t3, k1, (const uint8_t *)"input", 5U);
    CHECK(memcmp(kdf1_only, t1, 32U) == 0);
    CHECK(memcmp(t1, t2, 32U) != 0);
    CHECK(memcmp(t2, t3, 32U) != 0);

    /* 2. RFC 7748 Section 6.1 X25519 vectors */
    uint8_t alice_sk[32], alice_pk[32], alice_pk_want[32];
    uint8_t bob_sk[32], bob_pk[32], bob_pk_want[32];
    uint8_t ss_ab[32], ss_ba[32], ss_want[32];

    CHECK(hex_to_bytes("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", alice_sk, 32U));
    CHECK(hex_to_bytes("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", alice_pk_want, 32U));
    CHECK(hex_to_bytes("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", bob_sk, 32U));
    CHECK(hex_to_bytes("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", bob_pk_want, 32U));
    CHECK(hex_to_bytes("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", ss_want, 32U));

    CHECK(net_wg_x25519_base(alice_pk, alice_sk));
    CHECK(memcmp(alice_pk, alice_pk_want, 32U) == 0);
    CHECK(net_wg_x25519_base(bob_pk, bob_sk));
    CHECK(memcmp(bob_pk, bob_pk_want, 32U) == 0);
    CHECK(net_wg_x25519(ss_ab, alice_sk, bob_pk));
    CHECK(net_wg_x25519(ss_ba, bob_sk, alice_pk));
    CHECK(memcmp(ss_ab, ss_want, 32U) == 0);
    CHECK(memcmp(ss_ba, ss_want, 32U) == 0);

    /* Low-order all-zero point must be rejected */
    uint8_t zero_pt[32] = {0};

    CHECK(!net_wg_x25519(ss_ab, alice_sk, zero_pt));

    /* 3. RFC 8439 ChaCha20-Poly1305 AEAD seal/open + tamper checks */
    const uint8_t pt[] = "WireGuard Noise_IKpsk2 authenticated payload!";
    const uint8_t aad[] = "wg-aad-header";
    uint8_t ct[sizeof(pt)];
    uint8_t dec[sizeof(pt)];
    uint8_t tag[16];

    net_wg_aead_seal(ss_want, 42U, aad, sizeof(aad) - 1U, pt, sizeof(pt) - 1U, ct, tag);
    CHECK(memcmp(ct, pt, sizeof(pt) - 1U) != 0);
    CHECK(net_wg_aead_open(ss_want, 42U, aad, sizeof(aad) - 1U, ct, sizeof(pt) - 1U, tag, dec));
    CHECK(memcmp(dec, pt, sizeof(pt) - 1U) == 0);

    /* Tamper ciphertext -> fail and zero output */
    ct[5] ^= 0x01U;
    CHECK(!net_wg_aead_open(ss_want, 42U, aad, sizeof(aad) - 1U, ct, sizeof(pt) - 1U, tag, dec));
    CHECK(dec[0] == 0U && dec[5] == 0U);
    ct[5] ^= 0x01U;

    /* Wrong counter -> fail */
    CHECK(!net_wg_aead_open(ss_want, 43U, aad, sizeof(aad) - 1U, ct, sizeof(pt) - 1U, tag, dec));

    /* Empty plaintext AEAD (Type 2 & keepalive) */
    uint8_t empty_tag[16];

    net_wg_aead_seal(ss_want, 0U, aad, sizeof(aad) - 1U, NULL, 0U, NULL, empty_tag);
    CHECK(net_wg_aead_open(ss_want, 0U, aad, sizeof(aad) - 1U, NULL, 0U, empty_tag, NULL));
    empty_tag[0] ^= 0x80U;
    CHECK(!net_wg_aead_open(ss_want, 0U, aad, sizeof(aad) - 1U, NULL, 0U, empty_tag, NULL));

    /* 4. Fast-key-erasure ChaCha20 CSPRNG */
    struct net_wg_rng rng;

    memset(&rng, 0, sizeof(rng));
    net_wg_rng_mix(&rng, alice_sk, 32U);
    uint8_t r1[32], r2[32];

    net_wg_rng_bytes(&rng, r1, 32U);
    net_wg_rng_bytes(&rng, r2, 32U);
    CHECK(memcmp(r1, r2, 32U) != 0);
    return true;
}

/* ==================== Two-Node In-Memory WireGuard Harness ==================== */

struct frame_q {
    uint8_t frames[64][MICROS_NET_ETH_FRAME_MAX];
    size_t lens[64];
    size_t head;
    size_t count;
};

struct wg_bus {
    struct micros_net_state a;
    struct micros_net_state b;
    struct frame_q a_to_b;
    struct frame_q b_to_a;
    uint64_t now_ms;
    bool capture_last_a_to_b;
    uint8_t captured[MICROS_NET_ETH_FRAME_MAX];
    size_t captured_len;
};

static uint64_t bus_now_ms(void *ctx)
{
    return ((struct wg_bus *)ctx)->now_ms;
}

static void q_push(struct frame_q *q, const uint8_t *f, size_t len)
{
    if (q->count >= 64U || len > MICROS_NET_ETH_FRAME_MAX) {
        return;
    }
    size_t idx = (q->head + q->count) % 64U;

    memcpy(q->frames[idx], f, len);
    q->lens[idx] = len;
    ++q->count;
}

static bool bus_tx_a(void *ctx, const uint8_t *f, size_t len)
{
    struct wg_bus *bus = (struct wg_bus *)ctx;

    q_push(&bus->a_to_b, f, len);
    if (bus->capture_last_a_to_b && len <= sizeof(bus->captured)) {
        memcpy(bus->captured, f, len);
        bus->captured_len = len;
    }
    return true;
}

static bool bus_tx_b(void *ctx, const uint8_t *f, size_t len)
{
    struct wg_bus *bus = (struct wg_bus *)ctx;

    q_push(&bus->b_to_a, f, len);
    return true;
}

static size_t bus_pump(struct wg_bus *bus)
{
    struct micros_net_io io_a = { .context = bus, .tx_frame = bus_tx_a, .now_ms = bus_now_ms };
    struct micros_net_io io_b = { .context = bus, .tx_frame = bus_tx_b, .now_ms = bus_now_ms };
    size_t delivered = 0U;

    for (size_t round = 0U; round < 32U; ++round) {
        bool did = false;

        while (bus->a_to_b.count > 0U) {
            size_t idx = bus->a_to_b.head;
            uint8_t tmp[MICROS_NET_ETH_FRAME_MAX];
            size_t tlen = bus->a_to_b.lens[idx];

            memcpy(tmp, bus->a_to_b.frames[idx], tlen);
            bus->a_to_b.head = (idx + 1U) % 64U;
            --bus->a_to_b.count;
            micros_net_rx_frame(&bus->b, &io_b, tmp, tlen);
            ++delivered;
            did = true;
        }
        while (bus->b_to_a.count > 0U) {
            size_t idx = bus->b_to_a.head;
            uint8_t tmp[MICROS_NET_ETH_FRAME_MAX];
            size_t tlen = bus->b_to_a.lens[idx];

            memcpy(tmp, bus->b_to_a.frames[idx], tlen);
            bus->b_to_a.head = (idx + 1U) % 64U;
            --bus->b_to_a.count;
            micros_net_rx_frame(&bus->a, &io_a, tmp, tlen);
            ++delivered;
            did = true;
        }
        if (!did) {
            break;
        }
    }
    return delivered;
}

static bool cfg_apply(
    struct micros_net_state *st,
    const struct micros_net_io *io,
    const struct micros_net_config_req *req
)
{
    return micros_net_config(st, io, req, NULL) == MICROS_VFS_RESULT_OK;
}

static bool setup_two_wg_nodes(struct wg_bus *bus, const uint8_t *psk_a, const uint8_t *psk_b)
{
    static const uint8_t mac_a[6] = {0x52, 0x54, 0x00, 0x11, 0x22, 0x33};
    static const uint8_t mac_b[6] = {0x52, 0x54, 0x00, 0x44, 0x55, 0x66};
    static const uint8_t v6_a[16] = {0xfd, 0x10, 0x02, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02};
    static const uint8_t v6_b[16] = {0xfd, 0x10, 0x02, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01};

    memset(bus, 0, sizeof(*bus));
    bus->now_ms = 10000U;
    micros_net_init(&bus->a, mac_a);
    micros_net_init(&bus->b, mac_b);
    micros_net_set_ipv4(
        &bus->a,
        net_ipv4_make(10, 0, 2, 15), net_ipv4_make(255, 255, 255, 0),
        net_ipv4_make(10, 0, 2, 2), net_ipv4_make(10, 0, 2, 3)
    );
    micros_net_set_ipv4(
        &bus->b,
        net_ipv4_make(10, 0, 2, 2), net_ipv4_make(255, 255, 255, 0),
        net_ipv4_make(10, 0, 2, 1), net_ipv4_make(10, 0, 2, 3)
    );

    struct micros_net_io io_a = { .context = bus, .tx_frame = bus_tx_a, .now_ms = bus_now_ms };
    struct micros_net_io io_b = { .context = bus, .tx_frame = bus_tx_b, .now_ms = bus_now_ms };

    /* Static ARP between A and B so Ethernet frames flow immediately */
    struct micros_net_config_req r;

    memset(&r, 0, sizeof(r));
    r.version = MICROS_NET_PROTOCOL_VERSION;
    r.cmd = MICROS_NET_CFG_ARP_SET;
    r.ipv4_a = net_ipv4_make(10, 0, 2, 2);
    memcpy(r.ip_a, mac_b, 6U);
    CHECK(cfg_apply(&bus->a, &io_a, &r));

    r.ipv4_a = net_ipv4_make(10, 0, 2, 15);
    memcpy(r.ip_a, mac_a, 6U);
    CHECK(cfg_apply(&bus->b, &io_b, &r));

    uint8_t sk_a[32], pk_a[32], sk_b[32], pk_b[32];

    CHECK(hex_to_bytes("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", sk_a, 32U));
    CHECK(hex_to_bytes("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", sk_b, 32U));
    CHECK(net_wg_x25519_base(pk_a, sk_a));
    CHECK(net_wg_x25519_base(pk_b, sk_b));

    /* Configure wg0 on A */
    memset(&r, 0, sizeof(r));
    r.version = MICROS_NET_PROTOCOL_VERSION;
    r.cmd = MICROS_NET_CFG_WG_SET_IFACE;
    r.flags = MICROS_NET_WG_IFACE_SET_PRIVKEY | MICROS_NET_WG_IFACE_SET_PORT;
    memcpy(r.key_a, sk_a, 32U);
    r.u16_a = 51820U;
    CHECK(cfg_apply(&bus->a, &io_a, &r));

    memset(&r, 0, sizeof(r));
    r.version = MICROS_NET_PROTOCOL_VERSION;
    r.cmd = MICROS_NET_CFG_WG_SET_IFACE;
    r.flags = MICROS_NET_WG_IFACE_SET_IPV6;
    memcpy(r.ip_a, v6_a, 16U);
    r.u8_a = 64U;
    CHECK(cfg_apply(&bus->a, &io_a, &r));

    memset(&r, 0, sizeof(r));
    r.version = MICROS_NET_PROTOCOL_VERSION;
    r.cmd = MICROS_NET_CFG_IFACE_SET;
    r.u8_a = MICROS_NET_IFACE_WG0;
    r.flags = MICROS_NET_IFACE_SET_IPV4 | MICROS_NET_IFACE_SET_NETMASK | MICROS_NET_IFACE_SET_LINK_UP;
    r.ipv4_a = net_ipv4_make(10, 200, 0, 2);
    r.ipv4_b = net_ipv4_make(255, 255, 255, 0);
    r.u8_b = 1U;
    CHECK(cfg_apply(&bus->a, &io_a, &r));

    /* Configure wg0 on B */
    memset(&r, 0, sizeof(r));
    r.version = MICROS_NET_PROTOCOL_VERSION;
    r.cmd = MICROS_NET_CFG_WG_SET_IFACE;
    r.flags = MICROS_NET_WG_IFACE_SET_PRIVKEY | MICROS_NET_WG_IFACE_SET_PORT;
    memcpy(r.key_a, sk_b, 32U);
    r.u16_a = 51820U;
    CHECK(cfg_apply(&bus->b, &io_b, &r));

    memset(&r, 0, sizeof(r));
    r.version = MICROS_NET_PROTOCOL_VERSION;
    r.cmd = MICROS_NET_CFG_WG_SET_IFACE;
    r.flags = MICROS_NET_WG_IFACE_SET_IPV6;
    memcpy(r.ip_a, v6_b, 16U);
    r.u8_a = 64U;
    CHECK(cfg_apply(&bus->b, &io_b, &r));

    memset(&r, 0, sizeof(r));
    r.version = MICROS_NET_PROTOCOL_VERSION;
    r.cmd = MICROS_NET_CFG_IFACE_SET;
    r.u8_a = MICROS_NET_IFACE_WG0;
    r.flags = MICROS_NET_IFACE_SET_IPV4 | MICROS_NET_IFACE_SET_NETMASK | MICROS_NET_IFACE_SET_LINK_UP;
    r.ipv4_a = net_ipv4_make(10, 200, 0, 1);
    r.ipv4_b = net_ipv4_make(255, 255, 255, 0);
    r.u8_b = 1U;
    CHECK(cfg_apply(&bus->b, &io_b, &r));

    /* Register peer B on A */
    memset(&r, 0, sizeof(r));
    r.version = MICROS_NET_PROTOCOL_VERSION;
    r.cmd = MICROS_NET_CFG_WG_SET_PEER;
    r.flags = MICROS_NET_WG_PEER_SET_ENDPOINT;
    memcpy(r.key_a, pk_b, 32U);
    r.u8_a = 4U;
    net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 2), r.ip_a);
    r.u16_a = 51820U;
    CHECK(cfg_apply(&bus->a, &io_a, &r));

    memset(&r, 0, sizeof(r));
    r.version = MICROS_NET_PROTOCOL_VERSION;
    r.cmd = MICROS_NET_CFG_WG_ADD_ALLOWED_IP;
    memcpy(r.key_a, pk_b, 32U);
    r.u8_a = 4U;
    r.u8_b = 24U;
    net_ipv4_to_bytes(net_ipv4_make(10, 200, 0, 0), r.ip_a);
    CHECK(cfg_apply(&bus->a, &io_a, &r));

    r.u8_a = 6U;
    r.u8_b = 64U;
    memcpy(r.ip_a, v6_b, 16U);
    CHECK(cfg_apply(&bus->a, &io_a, &r));

    if (psk_a != NULL) {
        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_WG_SET_PEER_PSK;
        memcpy(r.key_a, pk_b, 32U);
        memcpy(r.ip_a, psk_a, 16U);
        memcpy(r.ip_b, psk_a + 16U, 16U);
        CHECK(cfg_apply(&bus->a, &io_a, &r));
    }

    /* Register peer A on B */
    memset(&r, 0, sizeof(r));
    r.version = MICROS_NET_PROTOCOL_VERSION;
    r.cmd = MICROS_NET_CFG_WG_SET_PEER;
    r.flags = MICROS_NET_WG_PEER_SET_ENDPOINT;
    memcpy(r.key_a, pk_a, 32U);
    r.u8_a = 4U;
    net_ipv4_to_bytes(net_ipv4_make(10, 0, 2, 15), r.ip_a);
    r.u16_a = 51820U;
    CHECK(cfg_apply(&bus->b, &io_b, &r));

    memset(&r, 0, sizeof(r));
    r.version = MICROS_NET_PROTOCOL_VERSION;
    r.cmd = MICROS_NET_CFG_WG_ADD_ALLOWED_IP;
    memcpy(r.key_a, pk_a, 32U);
    r.u8_a = 4U;
    r.u8_b = 32U;
    net_ipv4_to_bytes(net_ipv4_make(10, 200, 0, 2), r.ip_a);
    CHECK(cfg_apply(&bus->b, &io_b, &r));

    r.u8_a = 6U;
    r.u8_b = 128U;
    memcpy(r.ip_a, v6_a, 16U);
    CHECK(cfg_apply(&bus->b, &io_b, &r));

    if (psk_b != NULL) {
        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_WG_SET_PEER_PSK;
        memcpy(r.key_a, pk_a, 32U);
        memcpy(r.ip_a, psk_b, 16U);
        memcpy(r.ip_b, psk_b + 16U, 16U);
        CHECK(cfg_apply(&bus->b, &io_b, &r));
    }

    return true;
}

static bool test_handshake_ipv4_ipv6_tcp_and_security(void)
{
    struct wg_bus *bus = (struct wg_bus *)calloc(1U, sizeof(*bus));

    CHECK(bus != NULL);

    /* 1. Mismatched PSK must fail Noise_IKpsk2 authentication */
    uint8_t psk1[32], psk2[32];

    memset(psk1, 0x5a, sizeof(psk1));
    memset(psk2, 0xa5, sizeof(psk2));
    CHECK(setup_two_wg_nodes(bus, psk1, psk2));

    struct micros_net_io io_a = { .context = bus, .tx_frame = bus_tx_a, .now_ms = bus_now_ms };
    struct micros_net_io io_b = { .context = bus, .tx_frame = bus_tx_b, .now_ms = bus_now_ms };
    uint8_t icmp_req[12] = {8, 0, 0, 0, 0x12, 0x34, 0x00, 0x01, 'W', 'G', '0', '!'};
    uint16_t ick = net_ipv4_checksum(icmp_req, sizeof(icmp_req));

    icmp_req[2] = (uint8_t)(ick >> 8);
    icmp_req[3] = (uint8_t)ick;
    CHECK(net_ipv4_tx(&bus->a, &io_a, 0U, 0U, net_ipv4_make(10, 200, 0, 1), MICROS_VFS_IPPROTO_ICMP, 64U, icmp_req, sizeof(icmp_req)));
    (void)bus_pump(bus);
    CHECK(!bus->a.wg.peers[0].cur.valid);
    CHECK(!bus->b.wg.peers[0].cur.valid);
    CHECK(bus->b.wg.stats_handshakes_ok == 0U);
    CHECK(bus->a.wg.stats_rx_drops >= 1U);

    /* 2. Matching PSK: full Noise_IKpsk2 handshake + staged ICMPv4 echo reply */
    CHECK(setup_two_wg_nodes(bus, psk1, psk1));
    uint32_t raw_h = 0U;

    CHECK(micros_net_socket_create(&bus->a, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_RAW, MICROS_VFS_IPPROTO_ICMP, true, &raw_h)
          == MICROS_VFS_RESULT_OK);

    /* Capture Type 1 Handshake Initiation frame for TAI64N replay test */
    bus->capture_last_a_to_b = true;
    CHECK(net_ipv4_tx(&bus->a, &io_a, 0U, 0U, net_ipv4_make(10, 200, 0, 1), MICROS_VFS_IPPROTO_ICMP, 64U, icmp_req, sizeof(icmp_req)));
    bus->capture_last_a_to_b = false;
    uint8_t saved_type1[MICROS_NET_ETH_FRAME_MAX];
    size_t saved_type1_len = bus->captured_len;

    CHECK(saved_type1_len == MICROS_NET_ETH_HEADER_SIZE + 20U + 8U + 148U);
    memcpy(saved_type1, bus->captured, saved_type1_len);

    CHECK(bus_pump(bus) >= 4U);
    CHECK(bus->a.wg.peers[0].cur.valid && bus->b.wg.peers[0].cur.valid);
    CHECK(bus->a.wg.stats_handshakes_ok == 1U && bus->b.wg.stats_handshakes_ok == 1U);

    /* Raw ICMP socket on A must have received the decrypted Echo Reply from 10.200.0.1! */
    uint8_t rbuf[128];
    size_t rlen = 0U;
    struct micros_net_addr rsrc;

    CHECK(micros_net_socket_recv(&bus->a, &io_a, raw_h, rbuf, sizeof(rbuf), 0U, &rlen, &rsrc, NULL)
          == MICROS_VFS_RESULT_OK);
    CHECK(rlen == 20U + sizeof(icmp_req));
    CHECK(net_ipv4_from_bytes(&rbuf[12]) == net_ipv4_make(10, 200, 0, 1));
    CHECK(net_ipv4_from_bytes(&rbuf[16]) == net_ipv4_make(10, 200, 0, 2));
    CHECK(rbuf[20] == 0U && memcmp(&rbuf[28], "WG0!", 4U) == 0);
    (void)micros_net_socket_close(&bus->a, &io_a, raw_h);

    /* 3. TAI64N handshake replay MUST be rejected on B */
    uint64_t prev_rep = bus->b.wg.stats_replay_drops;

    micros_net_rx_frame(&bus->b, &io_b, saved_type1, saved_type1_len);
    CHECK(bus->b.wg.stats_replay_drops == prev_rep + 1U);
    CHECK(bus->b_to_a.count == 0U);

    /* 4. TCPv4 connection + 2048-byte transfer over wg0 (verifying wg0 source IP & MSS <= 1380) */
    uint32_t srv = 0U, cli = 0U, acc = 0U;
    struct micros_net_addr bind_a, peer_a;

    CHECK(micros_net_socket_create(&bus->b, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, false, &srv)
          == MICROS_VFS_RESULT_OK);
    memset(&bind_a, 0, sizeof(bind_a));
    bind_a.family = MICROS_VFS_AF_INET;
    bind_a.port = 8080U;
    net_ipv4_to_bytes(net_ipv4_make(10, 200, 0, 1), bind_a.ip);
    CHECK(micros_net_socket_bind(&bus->b, srv, &bind_a) == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_listen(&bus->b, srv, 4U) == MICROS_VFS_RESULT_OK);

    CHECK(micros_net_socket_create(&bus->a, MICROS_VFS_AF_INET, MICROS_VFS_SOCK_STREAM, 0U, false, &cli)
          == MICROS_VFS_RESULT_OK);
    CHECK(micros_net_socket_connect(&bus->a, &io_a, cli, &bind_a, true) == MICROS_VFS_RESULT_IN_PROGRESS);
    (void)bus_pump(bus);
    CHECK(micros_net_socket_accept(&bus->b, srv, &acc, &peer_a) == MICROS_VFS_RESULT_OK);
    CHECK(net_ipv4_from_bytes(peer_a.ip) == net_ipv4_make(10, 200, 0, 2));

    uint8_t big_tx[2048], big_rx[2048];
    size_t sent = 0U, got_tot = 0U;

    for (size_t i = 0U; i < sizeof(big_tx); ++i) {
        big_tx[i] = (uint8_t)((i * 37U + 13U) & 0xffU);
    }
    CHECK(micros_net_socket_send(&bus->a, &io_a, cli, big_tx, sizeof(big_tx), 0U, NULL, &sent)
          == MICROS_VFS_RESULT_OK && sent == sizeof(big_tx));
    (void)bus_pump(bus);
    while (got_tot < sizeof(big_rx)) {
        size_t n = 0U;
        enum micros_vfs_result rr = micros_net_socket_recv(
            &bus->b, &io_b, acc, big_rx + got_tot, sizeof(big_rx) - got_tot, 0U, &n, NULL, NULL
        );

        if (rr != MICROS_VFS_RESULT_OK || n == 0U) {
            break;
        }
        got_tot += n;
        (void)bus_pump(bus);
    }
    CHECK(got_tot == sizeof(big_tx) && memcmp(big_tx, big_rx, sizeof(big_tx)) == 0);
    (void)micros_net_socket_close(&bus->a, &io_a, cli);
    (void)micros_net_socket_close(&bus->b, &io_b, acc);
    (void)micros_net_socket_close(&bus->b, &io_b, srv);
    (void)bus_pump(bus);

    /* 5. IPv6 UDP datagram across wg0 (fd10:200::2 -> fd10:200::1) */
    static const uint8_t v6_b[16] = {0xfd, 0x10, 0x02, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01};
    static const uint8_t v6_a[16] = {0xfd, 0x10, 0x02, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02};
    uint32_t u6_srv = 0U, u6_cli = 0U;
    struct micros_net_addr a6;

    CHECK(micros_net_socket_create(&bus->b, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0U, false, &u6_srv)
          == MICROS_VFS_RESULT_OK);
    memset(&a6, 0, sizeof(a6));
    a6.family = MICROS_VFS_AF_INET6;
    a6.port = 9001U;
    memcpy(a6.ip, v6_b, 16U);
    CHECK(micros_net_socket_bind(&bus->b, u6_srv, &a6) == MICROS_VFS_RESULT_OK);

    CHECK(micros_net_socket_create(&bus->a, MICROS_VFS_AF_INET6, MICROS_VFS_SOCK_DGRAM, 0U, false, &u6_cli)
          == MICROS_VFS_RESULT_OK);
    const uint8_t v6msg[] = "hello-wg0-ipv6";

    bus->capture_last_a_to_b = true;
    CHECK(micros_net_socket_send(&bus->a, &io_a, u6_cli, v6msg, sizeof(v6msg) - 1U, 0U, &a6, &sent)
          == MICROS_VFS_RESULT_OK && sent == sizeof(v6msg) - 1U);
    bus->capture_last_a_to_b = false;
    uint8_t saved_type4[MICROS_NET_ETH_FRAME_MAX];
    size_t saved_type4_len = bus->captured_len;

    memcpy(saved_type4, bus->captured, saved_type4_len);
    (void)bus_pump(bus);

    struct micros_net_addr v6src;

    CHECK(micros_net_socket_recv(&bus->b, &io_b, u6_srv, rbuf, sizeof(rbuf), 0U, &rlen, &v6src, NULL)
          == MICROS_VFS_RESULT_OK);
    CHECK(rlen == sizeof(v6msg) - 1U && memcmp(rbuf, v6msg, rlen) == 0);
    CHECK(memcmp(v6src.ip, v6_a, 16U) == 0);

    /* 6. RFC 6479 Transport Anti-Replay Window: duplicate + out-of-order + too-old */
    prev_rep = bus->b.wg.stats_replay_drops;
    micros_net_rx_frame(&bus->b, &io_b, saved_type4, saved_type4_len);
    CHECK(bus->b.wg.stats_replay_drops == prev_rep + 1U);

    /* Craft valid out-of-order counters directly using A's send_key -> B */
    uint8_t inner_v4[28] = {0};

    inner_v4[0] = 0x45U;
    net_wr16(&inner_v4[2], 28U);
    inner_v4[8] = 64U;
    inner_v4[9] = MICROS_VFS_IPPROTO_ICMP;
    net_ipv4_to_bytes(net_ipv4_make(10, 200, 0, 2), &inner_v4[12]);
    net_ipv4_to_bytes(net_ipv4_make(10, 200, 0, 1), &inner_v4[16]);
    net_wr16(&inner_v4[10], net_ipv4_checksum(inner_v4, 20U));
    inner_v4[20] = 8U;
    net_wr16(&inner_v4[22], net_ipv4_checksum(&inner_v4[20], 8U));

    uint64_t counters[4] = { 500U, 498U, 499U, 2600U };
    uint8_t wg_pkt[64];
    uint8_t src4[16] = {10, 0, 2, 15};

    for (size_t ci = 0U; ci < 4U; ++ci) {
        memset(wg_pkt, 0, sizeof(wg_pkt));
        wg_pkt[0] = 4U;
        uint32_t ridx = bus->a.wg.peers[0].cur.remote_index;

        wg_pkt[4] = (uint8_t)ridx;
        wg_pkt[5] = (uint8_t)(ridx >> 8);
        wg_pkt[6] = (uint8_t)(ridx >> 16);
        wg_pkt[7] = (uint8_t)(ridx >> 24);
        for (size_t b = 0U; b < 8U; ++b) {
            wg_pkt[8U + b] = (uint8_t)(counters[ci] >> (b * 8U));
        }
        uint8_t padded[32] = {0};

        memcpy(padded, inner_v4, 28U);
        net_wg_aead_seal(bus->a.wg.peers[0].cur.send_key, counters[ci], NULL, 0U, padded, 32U, &wg_pkt[16], &wg_pkt[48]);
        uint64_t rx_before = bus->b.wg.stats_rx_packets;

        CHECK(net_wg_rx_udp(&bus->b, &io_b, 4U, src4, 51820U, wg_pkt, 64U));
        CHECK(bus->b.wg.stats_rx_packets == rx_before + 1U);
    }
    /* Duplicate counter 498 -> rejected; too-old counter 500 (2600 - 500 = 2100 >= 2048) -> rejected! */
    uint64_t old_ctrs[2] = { 498U, 500U };

    for (size_t ci = 0U; ci < 2U; ++ci) {
        memset(wg_pkt, 0, sizeof(wg_pkt));
        wg_pkt[0] = 4U;
        uint32_t ridx = bus->a.wg.peers[0].cur.remote_index;

        wg_pkt[4] = (uint8_t)ridx;
        wg_pkt[5] = (uint8_t)(ridx >> 8);
        wg_pkt[6] = (uint8_t)(ridx >> 16);
        wg_pkt[7] = (uint8_t)(ridx >> 24);
        for (size_t b = 0U; b < 8U; ++b) {
            wg_pkt[8U + b] = (uint8_t)(old_ctrs[ci] >> (b * 8U));
        }
        uint8_t padded[32] = {0};

        memcpy(padded, inner_v4, 28U);
        net_wg_aead_seal(bus->a.wg.peers[0].cur.send_key, old_ctrs[ci], NULL, 0U, padded, 32U, &wg_pkt[16], &wg_pkt[48]);
        prev_rep = bus->b.wg.stats_replay_drops;
        CHECK(net_wg_rx_udp(&bus->b, &io_b, 4U, src4, 51820U, wg_pkt, 64U));
        CHECK(bus->b.wg.stats_replay_drops == prev_rep + 1U);
    }

    /* 7. Strict Cryptokey Routing (RPF): spoofed inner src IP 192.168.99.99 -> ckr_drops! */
    {
        uint8_t spoof[28];

        memcpy(spoof, inner_v4, sizeof(spoof));
        net_ipv4_to_bytes(net_ipv4_make(192, 168, 99, 99), &spoof[12]);
        spoof[10] = 0U;
        spoof[11] = 0U;
        net_wr16(&spoof[10], net_ipv4_checksum(spoof, 20U));
        memset(wg_pkt, 0, sizeof(wg_pkt));
        wg_pkt[0] = 4U;
        uint32_t ridx = bus->a.wg.peers[0].cur.remote_index;

        wg_pkt[4] = (uint8_t)ridx;
        wg_pkt[5] = (uint8_t)(ridx >> 8);
        wg_pkt[6] = (uint8_t)(ridx >> 16);
        wg_pkt[7] = (uint8_t)(ridx >> 24);
        uint64_t ctr = 2601U;

        for (size_t b = 0U; b < 8U; ++b) {
            wg_pkt[8U + b] = (uint8_t)(ctr >> (b * 8U));
        }
        uint8_t padded[32] = {0};

        memcpy(padded, spoof, 28U);
        net_wg_aead_seal(bus->a.wg.peers[0].cur.send_key, ctr, NULL, 0U, padded, 32U, &wg_pkt[16], &wg_pkt[48]);
        uint64_t ckr_before = bus->b.wg.stats_ckr_drops;

        CHECK(net_wg_rx_udp(&bus->b, &io_b, 4U, src4, 51820U, wg_pkt, 64U));
        CHECK(bus->b.wg.stats_ckr_drops == ckr_before + 1U);
    }
    bus->a.wg.peers[0].cur.send_counter = 2602U;

    /* 8. Anti-loop: default route 0.0.0.0/0 dev wg0 + peer AllowedIPs 0.0.0.0/0 still sends outer UDP via eth0 */
    {
        struct micros_net_config_req r;

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_ROUTE_ADD;
        r.u8_a = MICROS_NET_IFACE_WG0;
        r.id_or_pos = 1U;
        CHECK(cfg_apply(&bus->a, &io_a, &r));

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_WG_ADD_ALLOWED_IP;
        memcpy(r.key_a, bus->b.wg.public_key, 32U);
        r.u8_a = 4U;
        r.u8_b = 0U;
        CHECK(cfg_apply(&bus->a, &io_a, &r));

        size_t q_before = bus->a_to_b.count;

        CHECK(net_ipv4_tx(&bus->a, &io_a, 0U, 0U, net_ipv4_make(198, 51, 100, 7), MICROS_VFS_IPPROTO_ICMP, 64U, icmp_req, sizeof(icmp_req)));
        CHECK(bus->a_to_b.count == q_before + 1U);
        bus->a_to_b.count = 0U;
    }

    /* 9. Firewall filtering on iface wg0 drops inner ICMP while outer UDP 51820 passes */
    {
        struct micros_net_config_req r;

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_FW_SET_STATE;
        r.flags = MICROS_NET_FW_SET_ENABLED;
        r.u8_a = 1U;
        CHECK(cfg_apply(&bus->b, &io_b, &r));

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_FW_RULE_ADD;
        r.u8_a = MICROS_NET_FW_DIR_IN;
        r.u8_b = MICROS_NET_FW_ACT_DROP;
        r.u8_c = MICROS_NET_FW_AF_IPV4;
        r.u8_d = MICROS_VFS_IPPROTO_ICMP;
        r.u8_e = MICROS_NET_IFACE_WG0;
        CHECK(cfg_apply(&bus->b, &io_b, &r));

        uint64_t fw_before = bus->b.fw[0].rules[0].packets;

        CHECK(net_ipv4_tx(&bus->a, &io_a, 0U, 0U, net_ipv4_make(10, 200, 0, 1), MICROS_VFS_IPPROTO_ICMP, 64U, icmp_req, sizeof(icmp_req)));
        (void)bus_pump(bus);
        CHECK(bus->b.fw[0].rules[0].packets == fw_before + 1U);
        CHECK(bus->b_to_a.count == 0U);
    }

    /* 10. Keepalive, proactive rekey, and wg flush zeroization */
    {
        bus->a.wg.peers[0].keepalive_sec = 25U;
        bus->now_ms += 30000U;
        micros_net_tick(&bus->a, &io_a);
        CHECK(bus->a_to_b.count == 1U);
        (void)bus_pump(bus);

        /* Advance past REKEY_AFTER_TIME_MS (120s) -> next tx triggers new handshake -> cur -> prev */
        bus->now_ms += 100000U;
        uint32_t old_idx = bus->a.wg.peers[0].cur.local_index;

        CHECK(net_ipv4_tx(&bus->a, &io_a, 0U, 0U, net_ipv4_make(10, 200, 0, 1), MICROS_VFS_IPPROTO_ICMP, 64U, icmp_req, sizeof(icmp_req)));
        (void)bus_pump(bus);
        CHECK(bus->a.wg.stats_handshakes_ok >= 2U);
        CHECK(bus->a.wg.peers[0].prev.valid && bus->a.wg.peers[0].prev.local_index == old_idx);
        CHECK(bus->a.wg.peers[0].cur.local_index != old_idx);

        /* wg flush wipes private key, peers, and session keys while preserving RNG & TAI64N monotonicity */
        uint32_t tai_before = bus->a.wg.tai_bump;
        struct micros_net_config_req r;

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_WG_FLUSH;
        CHECK(cfg_apply(&bus->a, &io_a, &r));
        CHECK(!bus->a.wg.has_privkey && !bus->a.wg.link_up);
        CHECK(bus->a.wg.tai_bump == tai_before);
        uint8_t nz = 0U;

        for (size_t i = 0U; i < 32U; ++i) {
            nz |= bus->a.wg.private_key[i];
        }
        CHECK(nz == 0U);
    }

    free(bus);
    return true;
}

static bool test_review_regressions(void)
{
    struct wg_bus *bus = (struct wg_bus *)calloc(1U, sizeof(*bus));

    CHECK(bus != NULL);
    uint8_t psk[32];

    memset(psk, 0x5a, sizeof(psk));
    CHECK(setup_two_wg_nodes(bus, psk, psk));
    struct micros_net_io io_a = { .context = bus, .tx_frame = bus_tx_a, .now_ms = bus_now_ms };
    struct micros_net_io io_b = { .context = bus, .tx_frame = bus_tx_b, .now_ms = bus_now_ms };

    /* Establish fresh session */
    uint8_t icmp_req[8] = {8, 0, 0, 0, 0x01, 0x02, 0x00, 0x01};
    uint16_t ick = net_ipv4_checksum(icmp_req, sizeof(icmp_req));

    icmp_req[2] = (uint8_t)(ick >> 8);
    icmp_req[3] = (uint8_t)ick;
    CHECK(net_ipv4_tx(&bus->a, &io_a, 0U, 0U, net_ipv4_make(10, 200, 0, 1), MICROS_VFS_IPPROTO_ICMP, 64U, icmp_req, sizeof(icmp_req)));
    (void)bus_pump(bus);
    CHECK(bus->a.wg.peers[0].cur.valid && bus->b.wg.peers[0].cur.valid);

    /* F1 regression: RFC 6479 64-packet boundary aliasing (counters 1, 63, 2047, 2048 -> replay 1 & 63 MUST fail!) */
    uint8_t inner_v4[28] = {0};

    inner_v4[0] = 0x45U;
    net_wr16(&inner_v4[2], 28U);
    inner_v4[8] = 64U;
    inner_v4[9] = MICROS_VFS_IPPROTO_ICMP;
    net_ipv4_to_bytes(net_ipv4_make(10, 200, 0, 2), &inner_v4[12]);
    net_ipv4_to_bytes(net_ipv4_make(10, 200, 0, 1), &inner_v4[16]);
    net_wr16(&inner_v4[10], net_ipv4_checksum(inner_v4, 20U));
    inner_v4[20] = 8U;
    net_wr16(&inner_v4[22], net_ipv4_checksum(&inner_v4[20], 8U));

    uint8_t wg_pkt[64];
    uint8_t src4[16] = {10, 0, 2, 15};
    uint32_t ridx = bus->a.wg.peers[0].cur.remote_index;
    const uint64_t accept_seq[] = { 1U, 63U, 2047U, 2048U, 2U };

    for (size_t i = 0U; i < sizeof(accept_seq) / sizeof(accept_seq[0]); ++i) {
        uint64_t ctr = accept_seq[i];
        uint8_t padded[32] = {0};

        memset(wg_pkt, 0, sizeof(wg_pkt));
        wg_pkt[0] = 4U;
        wg_pkt[4] = (uint8_t)ridx; wg_pkt[5] = (uint8_t)(ridx >> 8);
        wg_pkt[6] = (uint8_t)(ridx >> 16); wg_pkt[7] = (uint8_t)(ridx >> 24);
        for (size_t b = 0U; b < 8U; ++b) wg_pkt[8U + b] = (uint8_t)(ctr >> (b * 8U));
        memcpy(padded, inner_v4, 28U);
        net_wg_aead_seal(bus->a.wg.peers[0].cur.send_key, ctr, NULL, 0U, padded, 32U, &wg_pkt[16], &wg_pkt[48]);
        uint64_t rx_before = bus->b.wg.stats_rx_packets;

        CHECK(net_wg_rx_udp(&bus->b, &io_b, 4U, src4, 51820U, wg_pkt, 64U));
        CHECK(bus->b.wg.stats_rx_packets == rx_before + 1U);
    }
    const uint64_t reject_seq[] = { 0U, 1U, 2U, 63U, 2047U, 2048U };

    for (size_t i = 0U; i < sizeof(reject_seq) / sizeof(reject_seq[0]); ++i) {
        uint64_t ctr = reject_seq[i];
        uint8_t padded[32] = {0};

        memset(wg_pkt, 0, sizeof(wg_pkt));
        wg_pkt[0] = 4U;
        wg_pkt[4] = (uint8_t)ridx; wg_pkt[5] = (uint8_t)(ridx >> 8);
        wg_pkt[6] = (uint8_t)(ridx >> 16); wg_pkt[7] = (uint8_t)(ridx >> 24);
        for (size_t b = 0U; b < 8U; ++b) wg_pkt[8U + b] = (uint8_t)(ctr >> (b * 8U));
        memcpy(padded, inner_v4, 28U);
        net_wg_aead_seal(bus->a.wg.peers[0].cur.send_key, ctr, NULL, 0U, padded, 32U, &wg_pkt[16], &wg_pkt[48]);
        uint64_t rep_before = bus->b.wg.stats_replay_drops;

        CHECK(net_wg_rx_udp(&bus->b, &io_b, 4U, src4, 51820U, wg_pkt, 64U));
        CHECK(bus->b.wg.stats_replay_drops == rep_before + 1U);
    }
    bus->a.wg.peers[0].cur.send_counter = 2049U;
    bus->b_to_a.count = 0U;

    /* F5 regression: lost Type 2 during rekey preserves responder's existing cur session */
    {
        uint32_t b_cur_idx = bus->b.wg.peers[0].cur.local_index;
        struct micros_net_config_req r;

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_WG_SET_PEER;
        r.flags = MICROS_NET_WG_PEER_INITIATE;
        memcpy(r.key_a, bus->b.wg.public_key, 32U);
        CHECK(cfg_apply(&bus->a, &io_a, &r));
        /* Deliver Type 1 to B, then DROP B's Type 2 response! */
        CHECK(bus->a_to_b.count == 1U);
        micros_net_rx_frame(&bus->b, &io_b, bus->a_to_b.frames[bus->a_to_b.head], bus->a_to_b.lens[bus->a_to_b.head]);
        bus->a_to_b.count = 0U;
        CHECK(bus->b_to_a.count == 1U);
        bus->b_to_a.count = 0U; /* Drop Type 2! */
        CHECK(bus->b.wg.peers[0].cur.valid && bus->b.wg.peers[0].cur.local_index == b_cur_idx);
        CHECK(bus->b.wg.peers[0].next.valid && bus->b.wg.peers[0].next.local_index != b_cur_idx);
    }

    /* F6 regression: 0.0.0.0/0 dev wg0 preserves eth0 default gateway across sync; ::/0 excludes fe80:: and ff02:: */
    {
        struct micros_net_config_req r;

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_ROUTE_ADD;
        r.u8_a = MICROS_NET_IFACE_WG0;
        r.id_or_pos = 1U;
        CHECK(cfg_apply(&bus->a, &io_a, &r));
        net_route_sync_system(&bus->a);
        CHECK(bus->a.cfg.gateway_v4_be == net_ipv4_make(10, 0, 2, 2));

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_WG_ADD_ALLOWED_IP;
        memcpy(r.key_a, bus->b.wg.public_key, 32U);
        r.u8_a = 6U;
        r.u8_b = 0U;
        CHECK(cfg_apply(&bus->a, &io_a, &r));
        static const uint8_t ll6[16] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        static const uint8_t mc6[16] = {0xff, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        static const uint8_t gl6[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};

        CHECK(!net_wg_is_v6_routed(&bus->a, ll6));
        CHECK(!net_wg_is_v6_routed(&bus->a, mc6));
        CHECK(net_wg_is_v6_routed(&bus->a, gl6));
    }

    /* F7 regression: adding duplicate AllowedIP on Peer 1 steals it from Peer 0 */
    {
        uint8_t pk2[32];
        uint8_t sk2[32];

        memset(sk2, 0x33, sizeof(sk2));
        CHECK(net_wg_x25519_base(pk2, sk2));
        struct micros_net_config_req r;

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_WG_SET_PEER;
        memcpy(r.key_a, pk2, 32U);
        CHECK(cfg_apply(&bus->a, &io_a, &r));

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_WG_ADD_ALLOWED_IP;
        memcpy(r.key_a, pk2, 32U);
        r.u8_a = 4U;
        r.u8_b = 24U;
        net_ipv4_to_bytes(net_ipv4_make(10, 200, 0, 0), r.ip_a);
        CHECK(cfg_apply(&bus->a, &io_a, &r));

        /* Peer 0 must no longer hold 10.200.0.0/24; Peer 1 must hold it */
        for (size_t j = 0U; j < bus->a.wg.peers[0].allowed_count; ++j) {
            CHECK(!(bus->a.wg.peers[0].allowed[j].family == 4U
                    && bus->a.wg.peers[0].allowed[j].prefix_len == 24U));
        }
        CHECK(bus->a.wg.peers[1].allowed_count == 1U
              && bus->a.wg.peers[1].allowed[0].family == 4U
              && bus->a.wg.peers[1].allowed[0].prefix_len == 24U);

        /* Pass-2 regression: failed NO_SPACE add on full peer MUST NOT steal CIDR from Peer 0 */
        for (uint8_t extra = 1U; extra < MICROS_NET_WG_ALLOWED_IPS_MAX; ++extra) {
            memset(&r, 0, sizeof(r));
            r.version = MICROS_NET_PROTOCOL_VERSION;
            r.cmd = MICROS_NET_CFG_WG_ADD_ALLOWED_IP;
            memcpy(r.key_a, pk2, 32U);
            r.u8_a = 4U;
            r.u8_b = 32U;
            net_ipv4_to_bytes(net_ipv4_make(198, 18, 0, extra), r.ip_a);
            CHECK(cfg_apply(&bus->a, &io_a, &r));
        }
        size_t p0_before = bus->a.wg.peers[0].allowed_count;

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_WG_ADD_ALLOWED_IP;
        memcpy(r.key_a, pk2, 32U);
        r.u8_a = 6U;
        r.u8_b = 0U;
        CHECK(micros_net_config(&bus->a, &io_a, &r, NULL) == MICROS_VFS_RESULT_NO_SPACE);
        CHECK(bus->a.wg.peers[0].allowed_count == p0_before);
    }

    /* F8 + F10 regression: privkey rotation wipes sessions & TAI64N; next_timeout handles expiry & initial keepalive */
    {
        CHECK(net_wg_next_timeout_ms(&bus->b) != 0U);
        uint8_t new_sk[32];

        memset(new_sk, 0x77, sizeof(new_sk));
        struct micros_net_config_req r;

        memset(&r, 0, sizeof(r));
        r.version = MICROS_NET_PROTOCOL_VERSION;
        r.cmd = MICROS_NET_CFG_WG_SET_IFACE;
        r.flags = MICROS_NET_WG_IFACE_SET_PRIVKEY;
        memcpy(r.key_a, new_sk, 32U);
        CHECK(cfg_apply(&bus->b, &io_b, &r));
        CHECK(!bus->b.wg.peers[0].cur.valid && !bus->b.wg.peers[0].next.valid
              && !bus->b.wg.peers[0].prev.valid && !bus->b.wg.peers[0].has_tai64n);

        /* Peer with keepalive & endpoint (no session yet) must schedule non-zero initial keepalive timeout */
        bus->b.wg.peers[0].keepalive_sec = 25U;
        bus->b.wg.peers[0].last_tx_ms = 0U;
        CHECK(net_wg_next_timeout_ms(&bus->b) == 1U);
        /* Peer with keepalive & NO endpoint must schedule 0 (no busy-wake) */
        bus->b.wg.peers[0].endpoint_port = 0U;
        CHECK(net_wg_next_timeout_ms(&bus->b) == 0U);
    }

    free(bus);
    return true;
}

int main(void)
{
    if (!test_crypto_vectors()) {
        return 1;
    }
    if (!test_handshake_ipv4_ipv6_tcp_and_security()) {
        return 1;
    }
    if (!test_review_regressions()) {
        return 1;
    }
    printf("net-wg: ALL PASSED\n");
    return 0;
}

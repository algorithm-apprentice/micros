#include "servers/net/net_internal.h"

/*
 * Stage N9 (ADR-0246): Native WireGuard L3 Encrypted VPN Tunnel (wg0)
 * Protocol: Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s (WireGuard v1)
 *   - Type 1: Handshake Initiation (148 bytes)
 *   - Type 2: Handshake Response (92 bytes)
 *   - Type 4: Transport Data (16 + padded_len + 16 bytes)
 *   - RFC 6479 2048-bit sliding anti-replay window
 *   - Cryptokey Routing (LPM egress + strict RPF ingress)
 */

enum {
    WG_MSG_INITIATION = 1,
    WG_MSG_RESPONSE = 2,
    WG_MSG_TRANSPORT = 4,

    WG_INITIATION_SIZE = 148,
    WG_RESPONSE_SIZE = 92,
    WG_TRANSPORT_OVERHEAD = 32,

    WG_REKEY_TIMEOUT_MS = 5000,
    WG_REKEY_AFTER_TIME_MS = 120000,
    WG_REJECT_AFTER_TIME_MS = 180000,
    WG_HANDSHAKE_MAX_RETRIES = 6,
    WG_REPLAY_WINDOW_BITS = 2048,
    WG_REPLAY_WORDS = 33,
};

#define WG_REJECT_AFTER_MESSAGES (UINT64_MAX - UINT64_C(0x2000))

static const char k_wg_construction[37] = "Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s";
static const char k_wg_identifier[34] = "WireGuard v1 zx2c4 Jason@zx2c4.com";
static const char k_wg_label_mac1[8] = "mac1----";

static uint64_t wg_now_ms(const struct micros_net_io *io)
{
    return (io != NULL && io->now_ms != NULL) ? io->now_ms(io->context) : 0U;
}

static void wg_wr32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static uint64_t wg_rd64_le(const uint8_t *p)
{
    return (uint64_t)net_rd32_le(p) | ((uint64_t)net_rd32_le(p + 4U) << 32);
}

static void wg_wr64_le(uint8_t *p, uint64_t v)
{
    wg_wr32_le(p, (uint32_t)(v & UINT64_C(0xffffffff)));
    wg_wr32_le(p + 4U, (uint32_t)(v >> 32));
}

static void wg_wr64_be(uint8_t *p, uint64_t v)
{
    net_wr32(p, (uint32_t)(v >> 32));
    net_wr32(p + 4U, (uint32_t)(v & UINT64_C(0xffffffff)));
}

static void wg_init_chaining_and_hash(uint8_t ck[32], uint8_t h[32])
{
    net_wg_blake2s(ck, 32U, NULL, 0U, (const uint8_t *)k_wg_construction, sizeof(k_wg_construction));
    net_wg_blake2s_2(h, ck, 32U, (const uint8_t *)k_wg_identifier, sizeof(k_wg_identifier));
}

static void wg_compute_mac1(
    uint8_t mac1_out[16],
    const uint8_t responder_pub[32],
    const uint8_t *msg_prefix,
    size_t prefix_len
)
{
    uint8_t mac_key[32];

    net_wg_blake2s_2(
        mac_key,
        (const uint8_t *)k_wg_label_mac1,
        sizeof(k_wg_label_mac1),
        responder_pub,
        32U
    );
    net_wg_blake2s(mac1_out, 16U, mac_key, 32U, msg_prefix, prefix_len);
    net_wg_zero(mac_key, sizeof(mac_key));
}

static void wg_make_tai64n(struct micros_net_wg_state *wg, uint64_t now_ms, uint8_t out[12])
{
    uint64_t sec = UINT64_C(0x4000000000000000) + UINT64_C(1767225600) + (now_ms / 1000U);
    uint64_t nsec64 = (now_ms % 1000U) * UINT64_C(1000000) + (uint64_t)(++wg->tai_bump);

    sec += nsec64 / UINT64_C(1000000000);
    uint32_t nsec = (uint32_t)(nsec64 % UINT64_C(1000000000));

    wg_wr64_be(out, sec);
    net_wr32(out + 8U, nsec);
}

static bool wg_tai64n_is_newer(const uint8_t candidate[12], const uint8_t prev[12])
{
    for (size_t i = 0U; i < 12U; ++i) {
        if (candidate[i] != prev[i]) {
            return candidate[i] > prev[i];
        }
    }
    return false;
}

static bool wg_prefix_match(const uint8_t *ip, const uint8_t *net, uint8_t pfx, size_t max_bytes)
{
    if (pfx > max_bytes * 8U) {
        return false;
    }
    size_t full = (size_t)(pfx / 8U);
    uint8_t rem = (uint8_t)(pfx % 8U);

    for (size_t i = 0U; i < full; ++i) {
        if (ip[i] != net[i]) {
            return false;
        }
    }
    if (rem != 0U) {
        uint8_t mask = (uint8_t)(0xffU << (8U - rem));

        if ((ip[full] & mask) != (net[full] & mask)) {
            return false;
        }
    }
    return true;
}

static void wg_mask_prefix(uint8_t *ip, uint8_t pfx, size_t max_bytes)
{
    size_t full = (size_t)(pfx / 8U);
    uint8_t rem = (uint8_t)(pfx % 8U);

    if (full < max_bytes) {
        if (rem != 0U) {
            ip[full] &= (uint8_t)(0xffU << (8U - rem));
            ++full;
        }
        for (size_t i = full; i < max_bytes; ++i) {
            ip[i] = 0U;
        }
    }
}

static struct micros_net_wg_peer *wg_find_peer_by_pub(
    struct micros_net_wg_state *wg,
    const uint8_t pub[32]
)
{
    for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
        if (wg->peers[i].in_use && net_wg_ct_eq(wg->peers[i].public_key, pub, 32U)) {
            return &wg->peers[i];
        }
    }
    return NULL;
}

static struct micros_net_wg_peer *wg_find_peer_for_ip(
    struct micros_net_wg_state *wg,
    uint8_t family,
    const uint8_t *ip
)
{
    struct micros_net_wg_peer *best = NULL;
    int best_pfx = -1;
    size_t addr_len = (family == 6U) ? 16U : 4U;

    for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
        struct micros_net_wg_peer *p = &wg->peers[i];

        if (!p->in_use) {
            continue;
        }
        for (size_t j = 0U; j < p->allowed_count; ++j) {
            const struct micros_net_wg_allowed_ip *a = &p->allowed[j];

            if (a->family != family) {
                continue;
            }
            if (wg_prefix_match(ip, a->ip, a->prefix_len, addr_len)
                && (int)a->prefix_len > best_pfx) {
                best = p;
                best_pfx = (int)a->prefix_len;
            }
        }
    }
    return best;
}

/* RFC 6479 2048-bit sliding anti-replay window with 64-bit redundant word (33 x 64 = 2112 bits) */
static bool wg_replay_can_accept(const struct micros_net_wg_session *s, uint64_t counter)
{
    if (counter >= WG_REJECT_AFTER_MESSAGES) {
        return false;
    }
    if (counter > s->recv_max) {
        return true;
    }
    uint64_t diff = s->recv_max - counter;

    if (diff >= WG_REPLAY_WINDOW_BITS) {
        return false;
    }
    size_t word = (size_t)((counter >> 6) % WG_REPLAY_WORDS);
    uint64_t bit = UINT64_C(1) << (counter & 63U);

    return (s->replay_bitmap[word] & bit) == 0U;
}

static void wg_replay_update(struct micros_net_wg_session *s, uint64_t counter)
{
    if (counter > s->recv_max) {
        uint64_t diff = counter - s->recv_max;

        if (diff >= WG_REPLAY_WINDOW_BITS) {
            net_wg_zero(s->replay_bitmap, sizeof(s->replay_bitmap));
        } else {
            uint64_t old_w = s->recv_max >> 6;
            uint64_t new_w = counter >> 6;

            if (new_w > old_w) {
                uint64_t steps = new_w - old_w;

                if (steps > WG_REPLAY_WORDS) {
                    steps = WG_REPLAY_WORDS;
                }
                for (uint64_t k = 1U; k <= steps; ++k) {
                    s->replay_bitmap[(old_w + k) % WG_REPLAY_WORDS] = 0U;
                }
            }
        }
        s->recv_max = counter;
    }
    size_t word = (size_t)((counter >> 6) % WG_REPLAY_WORDS);
    uint64_t bit = UINT64_C(1) << (counter & 63U);

    s->replay_bitmap[word] |= bit;
}

static uint32_t wg_alloc_index(struct micros_net_wg_state *wg)
{
    uint8_t raw[4];

    for (size_t attempt = 0U; attempt < 16U; ++attempt) {
        net_wg_rng_bytes(&wg->rng, raw, 4U);
        uint32_t idx = net_rd32_le(raw);

        if (idx == 0U) {
            idx = ++wg->next_index;
            if (idx == 0U) {
                idx = ++wg->next_index;
            }
        }
        bool clash = false;

        for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
            const struct micros_net_wg_peer *p = &wg->peers[i];

            if (!p->in_use) {
                continue;
            }
            if ((p->hs.in_progress && p->hs.local_index == idx)
                || (p->cur.valid && p->cur.local_index == idx)
                || (p->next.valid && p->next.local_index == idx)
                || (p->prev.valid && p->prev.local_index == idx)) {
                clash = true;
                break;
            }
        }
        if (!clash) {
            return idx;
        }
    }
    return ++wg->next_index | UINT32_C(1);
}

static bool wg_send_outer_udp(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t dst_family,
    const uint8_t dst_ip[16],
    uint16_t dst_port,
    const uint8_t *payload,
    size_t payload_len
)
{
    if (dst_port == 0U || state->wg.listen_port == 0U || payload_len + 8U > MICROS_NET_MTU_DEFAULT - 40U) {
        return false;
    }
    if (state->wg.encapsulating) {
        return false;
    }
    uint8_t *udp = state->l4_tx_buf;
    size_t ulen = 8U + payload_len;

    net_wr16(&udp[0], state->wg.listen_port);
    net_wr16(&udp[2], dst_port);
    net_wr16(&udp[4], (uint16_t)ulen);
    net_wr16(&udp[6], 0U);
    if (payload_len > 0U) {
        net_copy(&udp[8], payload, payload_len);
    }

    bool ok = false;

    state->wg.encapsulating = true;
    if (dst_family == 4U) {
        uint32_t dst_be = net_ipv4_from_bytes(dst_ip);
        uint32_t src_be = net_ipv4_is_loopback(dst_be)
            ? net_ipv4_make(127U, 0U, 0U, 1U) : state->cfg.ipv4_be;
        uint16_t ck = net_ipv4_l4_checksum(src_be, dst_be, MICROS_VFS_IPPROTO_UDP, udp, ulen);

        net_wr16(&udp[6], ck == 0U ? UINT16_C(0xffff) : ck);
        ok = net_ipv4_tx(state, io, 0U, src_be, dst_be, MICROS_VFS_IPPROTO_UDP, 64U, udp, ulen);
    } else if (dst_family == 6U) {
        uint8_t src6[16];

        net_ipv6_select_src(state, 0U, dst_ip, src6);
        uint16_t ck = net_ipv6_l4_checksum(src6, dst_ip, MICROS_VFS_IPPROTO_UDP, udp, ulen);

        net_wr16(&udp[6], ck == 0U ? UINT16_C(0xffff) : ck);
        ok = net_ipv6_tx(state, io, 0U, src6, dst_ip, MICROS_VFS_IPPROTO_UDP, 64U, udp, ulen);
    }
    state->wg.encapsulating = false;
    return ok;
}

static __attribute__((noinline)) bool wg_send_initiation(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_wg_peer *peer,
    uint64_t now_ms
)
{
    struct micros_net_wg_state *wg = &state->wg;

    if (!wg->has_privkey || !peer->has_ss || peer->endpoint_family == 0U || peer->endpoint_port == 0U) {
        return false;
    }
    uint8_t ck[32];
    uint8_t h[32];
    uint8_t k[32];
    uint8_t ephem_priv[32];
    uint8_t ephem_pub[32];
    uint8_t dh[32];
    uint8_t tai[12];
    uint8_t *msg = wg->tx_buf;

    net_wg_zero(msg, WG_INITIATION_SIZE);
    wg_init_chaining_and_hash(ck, h);
    net_wg_blake2s_2(h, h, 32U, peer->public_key, 32U);

    uint8_t ts[8];

    wg_wr64_le(ts, now_ms);
    net_wg_rng_mix(&wg->rng, ts, sizeof(ts));
    net_wg_rng_bytes(&wg->rng, ephem_priv, 32U);
    if (!net_wg_x25519_base(ephem_pub, ephem_priv)
        || !net_wg_x25519(dh, ephem_priv, peer->public_key)) {
        net_wg_zero(ephem_priv, sizeof(ephem_priv));
        net_wg_zero(dh, sizeof(dh));
        return false;
    }

    uint32_t local_idx = wg_alloc_index(wg);

    msg[0] = WG_MSG_INITIATION;
    wg_wr32_le(&msg[4], local_idx);
    net_copy(&msg[8], ephem_pub, 32U);

    net_wg_kdf1(ck, ck, ephem_pub, 32U);
    net_wg_blake2s_2(h, h, 32U, ephem_pub, 32U);

    net_wg_kdf2(ck, k, ck, dh, 32U);
    net_wg_aead_seal(k, 0U, h, 32U, wg->public_key, 32U, &msg[40], &msg[72]);
    net_wg_blake2s_2(h, h, 32U, &msg[40], 48U);

    net_wg_kdf2(ck, k, ck, peer->precomputed_ss, 32U);
    wg_make_tai64n(wg, now_ms, tai);
    net_wg_aead_seal(k, 0U, h, 32U, tai, 12U, &msg[88], &msg[100]);
    net_wg_blake2s_2(h, h, 32U, &msg[88], 28U);

    wg_compute_mac1(&msg[116], peer->public_key, msg, 116U);

    peer->hs.in_progress = true;
    peer->hs.local_index = local_idx;
    net_copy(peer->hs.ephemeral_priv, ephem_priv, 32U);
    net_copy(peer->hs.chaining_key, ck, 32U);
    net_copy(peer->hs.hash, h, 32U);
    peer->hs.last_sent_ms = now_ms;

    net_wg_zero(ck, sizeof(ck));
    net_wg_zero(h, sizeof(h));
    net_wg_zero(k, sizeof(k));
    net_wg_zero(ephem_priv, sizeof(ephem_priv));
    net_wg_zero(dh, sizeof(dh));

    return wg_send_outer_udp(
        state, io, peer->endpoint_family, peer->endpoint_ip, peer->endpoint_port,
        msg, WG_INITIATION_SIZE
    );
}

static __attribute__((noinline)) bool wg_send_transport_payload(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    struct micros_net_wg_peer *peer,
    const uint8_t *inner_pkt,
    size_t inner_len,
    uint64_t now_ms
)
{
    struct micros_net_wg_state *wg = &state->wg;

    if (!peer->cur.valid || peer->endpoint_family == 0U || peer->endpoint_port == 0U) {
        return false;
    }
    if (peer->cur.send_counter >= WG_REJECT_AFTER_MESSAGES
        || (now_ms >= peer->cur.created_ms
            && now_ms - peer->cur.created_ms >= WG_REJECT_AFTER_TIME_MS)) {
        return false;
    }
    uint32_t mtu = wg->mtu != 0U ? wg->mtu : MICROS_NET_WG_MTU_DEFAULT;
    size_t padded_len = 0U;

    if (inner_len > 0U) {
        if (inner_len > mtu || inner_len > MICROS_NET_WG_MTU_MAX) {
            return false;
        }
        padded_len = (inner_len + 15U) & ~(size_t)15U;
        if (padded_len > mtu) {
            padded_len = mtu;
        }
    }

    uint64_t counter = peer->cur.send_counter++;
    uint8_t *out = wg->tx_buf;

    out[0] = WG_MSG_TRANSPORT;
    out[1] = 0U;
    out[2] = 0U;
    out[3] = 0U;
    wg_wr32_le(&out[4], peer->cur.remote_index);
    wg_wr64_le(&out[8], counter);

    if (padded_len > 0U) {
        net_copy(&out[16], inner_pkt, inner_len);
        if (padded_len > inner_len) {
            net_zero(&out[16U + inner_len], padded_len - inner_len);
        }
    }
    net_wg_aead_seal(
        peer->cur.send_key, counter, NULL, 0U,
        &out[16], padded_len, &out[16], &out[16U + padded_len]
    );

    size_t wire_len = 16U + padded_len + 16U;
    bool ok = wg_send_outer_udp(
        state, io, peer->endpoint_family, peer->endpoint_ip, peer->endpoint_port,
        out, wire_len
    );

    if (ok) {
        peer->last_tx_ms = now_ms;
        if (inner_len > 0U) {
            ++peer->tx_packets;
            peer->tx_bytes += inner_len;
            ++wg->stats_tx_packets;
            wg->stats_tx_bytes += inner_len;
        }
    }
    return ok;
}

static __attribute__((noinline)) void wg_handle_initiation(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t src_family,
    const uint8_t src_ip[16],
    uint16_t src_port,
    const uint8_t *msg,
    uint64_t now_ms
)
{
    struct micros_net_wg_state *wg = &state->wg;

    if (!wg->has_privkey) {
        ++wg->stats_rx_drops;
        return;
    }
    uint8_t expected_mac1[16];

    wg_compute_mac1(expected_mac1, wg->public_key, msg, 116U);
    if (!net_wg_ct_eq(expected_mac1, &msg[116], 16U)) {
        ++wg->stats_rx_drops;
        return;
    }

    uint8_t ck[32];
    uint8_t h[32];
    uint8_t k[32];
    uint8_t dh[32];
    uint8_t init_pub[32];
    uint8_t tai[12];
    const uint8_t *ephem_i = &msg[8];
    uint32_t sender_idx = net_rd32_le(&msg[4]);

    wg_init_chaining_and_hash(ck, h);
    net_wg_blake2s_2(h, h, 32U, wg->public_key, 32U);
    net_wg_kdf1(ck, ck, ephem_i, 32U);
    net_wg_blake2s_2(h, h, 32U, ephem_i, 32U);

    if (!net_wg_x25519(dh, wg->private_key, ephem_i)) {
        ++wg->stats_rx_drops;
        goto cleanup;
    }
    net_wg_kdf2(ck, k, ck, dh, 32U);
    if (!net_wg_aead_open(k, 0U, h, 32U, &msg[40], 32U, &msg[72], init_pub)) {
        ++wg->stats_rx_drops;
        goto cleanup;
    }
    net_wg_blake2s_2(h, h, 32U, &msg[40], 48U);

    struct micros_net_wg_peer *peer = wg_find_peer_by_pub(wg, init_pub);

    if (peer == NULL || !peer->has_ss) {
        ++wg->stats_rx_drops;
        goto cleanup;
    }
    net_wg_kdf2(ck, k, ck, peer->precomputed_ss, 32U);
    if (!net_wg_aead_open(k, 0U, h, 32U, &msg[88], 12U, &msg[100], tai)) {
        ++wg->stats_rx_drops;
        goto cleanup;
    }
    net_wg_blake2s_2(h, h, 32U, &msg[88], 28U);

    if (peer->has_tai64n && !wg_tai64n_is_newer(tai, peer->last_tai64n)) {
        ++wg->stats_replay_drops;
        goto cleanup;
    }
    net_copy(peer->last_tai64n, tai, 12U);
    peer->has_tai64n = true;

    /* Authenticated peer: update roaming endpoint and build Type 2 Handshake Response. */
    if (src_port != 0U) {
        peer->endpoint_family = src_family;
        net_copy(peer->endpoint_ip, src_ip, 16U);
        peer->endpoint_port = src_port;
    }

    uint8_t ephem_r_priv[32];
    uint8_t ephem_r_pub[32];
    uint8_t tau[32];
    uint8_t t_init_send[32];
    uint8_t t_init_recv[32];
    uint8_t *resp = wg->tx_buf;

    net_wg_zero(resp, WG_RESPONSE_SIZE);
    net_wg_rng_bytes(&wg->rng, ephem_r_priv, 32U);
    if (!net_wg_x25519_base(ephem_r_pub, ephem_r_priv)) {
        net_wg_zero(ephem_r_priv, sizeof(ephem_r_priv));
        goto cleanup;
    }

    uint32_t resp_idx = wg_alloc_index(wg);

    resp[0] = WG_MSG_RESPONSE;
    wg_wr32_le(&resp[4], resp_idx);
    wg_wr32_le(&resp[8], sender_idx);
    net_copy(&resp[12], ephem_r_pub, 32U);

    net_wg_kdf1(ck, ck, ephem_r_pub, 32U);
    net_wg_blake2s_2(h, h, 32U, ephem_r_pub, 32U);

    if (!net_wg_x25519(dh, ephem_r_priv, ephem_i)) {
        net_wg_zero(ephem_r_priv, sizeof(ephem_r_priv));
        goto cleanup;
    }
    net_wg_kdf1(ck, ck, dh, 32U);

    if (!net_wg_x25519(dh, ephem_r_priv, peer->public_key)) {
        net_wg_zero(ephem_r_priv, sizeof(ephem_r_priv));
        goto cleanup;
    }
    net_wg_kdf1(ck, ck, dh, 32U);

    net_wg_kdf3(ck, tau, k, ck, peer->psk, 32U);
    net_wg_blake2s_2(h, h, 32U, tau, 32U);

    net_wg_aead_seal(k, 0U, h, 32U, NULL, 0U, NULL, &resp[44]);
    net_wg_blake2s_2(h, h, 32U, &resp[44], 16U);

    wg_compute_mac1(&resp[60], peer->public_key, resp, 60U);

    /*
     * Derive transport keys per WireGuard whitepaper Section 5.4.4 / 6.1:
     * Responder stages the unconfirmed keypair in peer->next and promotes it
     * to peer->cur only upon receiving an AEAD-authenticated Type 4 packet.
     */
    net_wg_kdf2(t_init_send, t_init_recv, ck, NULL, 0U);
    net_wg_zero(&peer->next, sizeof(peer->next));
    peer->next.valid = true;
    peer->next.is_initiator = false;
    peer->next.local_index = resp_idx;
    peer->next.remote_index = sender_idx;
    net_copy(peer->next.send_key, t_init_recv, 32U);
    net_copy(peer->next.recv_key, t_init_send, 32U);
    peer->next.created_ms = now_ms;
    peer->last_rx_ms = now_ms;

    net_wg_zero(ephem_r_priv, sizeof(ephem_r_priv));
    net_wg_zero(tau, sizeof(tau));
    net_wg_zero(t_init_send, sizeof(t_init_send));
    net_wg_zero(t_init_recv, sizeof(t_init_recv));

    (void)wg_send_outer_udp(state, io, src_family, src_ip, src_port, resp, WG_RESPONSE_SIZE);

cleanup:
    net_wg_zero(ck, sizeof(ck));
    net_wg_zero(h, sizeof(h));
    net_wg_zero(k, sizeof(k));
    net_wg_zero(dh, sizeof(dh));
    net_wg_zero(init_pub, sizeof(init_pub));
    net_wg_zero(tai, sizeof(tai));
}

static __attribute__((noinline)) void wg_handle_response(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t src_family,
    const uint8_t src_ip[16],
    uint16_t src_port,
    const uint8_t *msg,
    uint64_t now_ms
)
{
    struct micros_net_wg_state *wg = &state->wg;

    if (!wg->has_privkey) {
        ++wg->stats_rx_drops;
        return;
    }
    uint8_t expected_mac1[16];

    wg_compute_mac1(expected_mac1, wg->public_key, msg, 60U);
    if (!net_wg_ct_eq(expected_mac1, &msg[60], 16U)) {
        ++wg->stats_rx_drops;
        return;
    }

    uint32_t sender_idx = net_rd32_le(&msg[4]);
    uint32_t receiver_idx = net_rd32_le(&msg[8]);
    struct micros_net_wg_peer *peer = NULL;

    for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
        if (wg->peers[i].in_use && wg->peers[i].hs.in_progress
            && wg->peers[i].hs.local_index == receiver_idx) {
            peer = &wg->peers[i];
            break;
        }
    }
    if (peer == NULL) {
        ++wg->stats_rx_drops;
        return;
    }

    uint8_t ck[32];
    uint8_t h[32];
    uint8_t k[32];
    uint8_t tau[32];
    uint8_t dh[32];
    uint8_t t_send[32];
    uint8_t t_recv[32];
    const uint8_t *ephem_r = &msg[12];

    net_copy(ck, peer->hs.chaining_key, 32U);
    net_copy(h, peer->hs.hash, 32U);

    net_wg_kdf1(ck, ck, ephem_r, 32U);
    net_wg_blake2s_2(h, h, 32U, ephem_r, 32U);

    if (!net_wg_x25519(dh, peer->hs.ephemeral_priv, ephem_r)) {
        ++wg->stats_rx_drops;
        goto cleanup;
    }
    net_wg_kdf1(ck, ck, dh, 32U);

    if (!net_wg_x25519(dh, wg->private_key, ephem_r)) {
        ++wg->stats_rx_drops;
        goto cleanup;
    }
    net_wg_kdf1(ck, ck, dh, 32U);

    net_wg_kdf3(ck, tau, k, ck, peer->psk, 32U);
    net_wg_blake2s_2(h, h, 32U, tau, 32U);

    if (!net_wg_aead_open(k, 0U, h, 32U, NULL, 0U, &msg[44], NULL)) {
        ++wg->stats_rx_drops;
        goto cleanup;
    }

    /* Handshake authenticated! Install transport session and wipe ephemeral handshake state. */
    net_wg_kdf2(t_send, t_recv, ck, NULL, 0U);
    net_wg_zero(&peer->prev, sizeof(peer->prev));
    if (peer->cur.valid) {
        net_copy(&peer->prev, &peer->cur, sizeof(peer->prev));
    }
    net_wg_zero(&peer->cur, sizeof(peer->cur));
    peer->cur.valid = true;
    peer->cur.is_initiator = true;
    peer->cur.local_index = peer->hs.local_index;
    peer->cur.remote_index = sender_idx;
    net_copy(peer->cur.send_key, t_send, 32U);
    net_copy(peer->cur.recv_key, t_recv, 32U);
    peer->cur.created_ms = now_ms;
    peer->latest_handshake_ms = now_ms;
    peer->last_rx_ms = now_ms;
    if (src_port != 0U) {
        peer->endpoint_family = src_family;
        net_copy(peer->endpoint_ip, src_ip, 16U);
        peer->endpoint_port = src_port;
    }
    net_wg_zero(&peer->hs, sizeof(peer->hs));
    ++wg->stats_handshakes_ok;

    /* Immediately flush staged inner packet (or send 0-byte confirmation keepalive). */
    if (peer->staged_len > 0U) {
        uint16_t slen = peer->staged_len;

        peer->staged_len = 0U;
        (void)wg_send_transport_payload(state, io, peer, peer->staged_pkt, slen, now_ms);
    } else {
        (void)wg_send_transport_payload(state, io, peer, NULL, 0U, now_ms);
    }

cleanup:
    net_wg_zero(ck, sizeof(ck));
    net_wg_zero(h, sizeof(h));
    net_wg_zero(k, sizeof(k));
    net_wg_zero(tau, sizeof(tau));
    net_wg_zero(dh, sizeof(dh));
    net_wg_zero(t_send, sizeof(t_send));
    net_wg_zero(t_recv, sizeof(t_recv));
}

static __attribute__((noinline)) void wg_handle_transport(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t src_family,
    const uint8_t src_ip[16],
    uint16_t src_port,
    const uint8_t *msg,
    size_t len,
    uint64_t now_ms
)
{
    struct micros_net_wg_state *wg = &state->wg;

    if (len < WG_TRANSPORT_OVERHEAD || len - WG_TRANSPORT_OVERHEAD > MICROS_NET_MTU_DEFAULT) {
        ++wg->stats_rx_drops;
        return;
    }
    uint32_t receiver_idx = net_rd32_le(&msg[4]);
    uint64_t counter = wg_rd64_le(&msg[8]);
    struct micros_net_wg_peer *peer = NULL;
    struct micros_net_wg_session *sess = NULL;

    for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
        struct micros_net_wg_peer *p = &wg->peers[i];

        if (!p->in_use) {
            continue;
        }
        if (p->cur.valid && p->cur.local_index == receiver_idx) {
            peer = p;
            sess = &p->cur;
            break;
        }
        if (p->next.valid && p->next.local_index == receiver_idx) {
            peer = p;
            sess = &p->next;
            break;
        }
        if (p->prev.valid && p->prev.local_index == receiver_idx) {
            peer = p;
            sess = &p->prev;
            break;
        }
    }
    if (peer == NULL || sess == NULL) {
        ++wg->stats_rx_drops;
        return;
    }
    if (now_ms >= sess->created_ms && now_ms - sess->created_ms >= WG_REJECT_AFTER_TIME_MS) {
        ++wg->stats_rx_drops;
        return;
    }
    if (!wg_replay_can_accept(sess, counter)) {
        ++wg->stats_replay_drops;
        return;
    }

    size_t pt_len = len - WG_TRANSPORT_OVERHEAD;

    if (!net_wg_aead_open(
            sess->recv_key, counter, NULL, 0U,
            &msg[16], pt_len, &msg[16U + pt_len], wg->rx_buf
        )) {
        ++wg->stats_rx_drops;
        return;
    }

    /*
     * Authenticated! If this packet arrived on responder's unconfirmed peer->next
     * session, promote next -> cur (moving cur -> prev) per WireGuard Section 6.1.
     */
    if (sess == &peer->next) {
        net_wg_zero(&peer->prev, sizeof(peer->prev));
        if (peer->cur.valid) {
            net_copy(&peer->prev, &peer->cur, sizeof(peer->prev));
        }
        net_copy(&peer->cur, &peer->next, sizeof(peer->cur));
        net_wg_zero(&peer->next, sizeof(peer->next));
        sess = &peer->cur;
        peer->latest_handshake_ms = now_ms;
        ++wg->stats_handshakes_ok;
    }

    /* Advance replay window and update roaming endpoint. */
    wg_replay_update(sess, counter);
    peer->last_rx_ms = now_ms;
    if (src_port != 0U) {
        peer->endpoint_family = src_family;
        net_copy(peer->endpoint_ip, src_ip, 16U);
        peer->endpoint_port = src_port;
    }

    if (pt_len == 0U) {
        /* Valid empty keepalive packet */
        return;
    }

    uint8_t ver = (uint8_t)(wg->rx_buf[0] >> 4);

    if (ver == 4U) {
        if (pt_len < 20U) {
            ++wg->stats_rx_drops;
            return;
        }
        uint16_t ip_len = net_rd16(&wg->rx_buf[2]);

        if (ip_len < 20U || (size_t)ip_len > pt_len) {
            ++wg->stats_rx_drops;
            return;
        }
        /* Strict WireGuard Cryptokey Routing (RPF): inner src IP must route to sender peer. */
        if (wg_find_peer_for_ip(wg, 4U, &wg->rx_buf[12]) != peer) {
            ++wg->stats_ckr_drops;
            return;
        }
        ++peer->rx_packets;
        peer->rx_bytes += ip_len;
        ++wg->stats_rx_packets;
        wg->stats_rx_bytes += ip_len;

        bool prev_deliv = wg->delivering;

        wg->delivering = true;
        net_ipv4_rx(state, io, 0U, MICROS_NET_IFACE_WG0, wg->rx_buf, ip_len);
        wg->delivering = prev_deliv;
    } else if (ver == 6U) {
        if (pt_len < 40U) {
            ++wg->stats_rx_drops;
            return;
        }
        uint16_t pl = net_rd16(&wg->rx_buf[4]);
        size_t ip6_len = 40U + (size_t)pl;

        if (ip6_len > pt_len) {
            ++wg->stats_rx_drops;
            return;
        }
        if (wg_find_peer_for_ip(wg, 6U, &wg->rx_buf[8]) != peer) {
            ++wg->stats_ckr_drops;
            return;
        }
        ++peer->rx_packets;
        peer->rx_bytes += ip6_len;
        ++wg->stats_rx_packets;
        wg->stats_rx_bytes += ip6_len;

        bool prev_deliv = wg->delivering;

        wg->delivering = true;
        net_ipv6_rx(state, io, 0U, MICROS_NET_IFACE_WG0, wg->rx_buf, ip6_len);
        wg->delivering = prev_deliv;
    } else {
        ++wg->stats_rx_drops;
    }
}

void net_wg_init(struct micros_net_state *state)
{
    if (state == NULL) {
        return;
    }
    net_wg_zero(&state->wg, sizeof(state->wg));
    state->wg.mtu = MICROS_NET_WG_MTU_DEFAULT;
    state->wg.listen_port = 51820U;
    net_wg_rng_mix(&state->wg.rng, state->cfg.mac, 6U);
}

bool net_wg_is_v6_routed(const struct micros_net_state *state, const uint8_t dst[16])
{
    if (
        state == NULL
        || !state->wg.link_up
        || state->wg.encapsulating
        || net_ipv6_is_linklocal(dst)
        || net_ipv6_is_multicast(dst)
    ) {
        return false;
    }
    if (
        state->wg.ipv6_prefix_len > 0U
        && !net_ipv6_is_zero(state->wg.ipv6)
        && wg_prefix_match(dst, state->wg.ipv6, state->wg.ipv6_prefix_len, 16U)
    ) {
        return true;
    }
    for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
        const struct micros_net_wg_peer *p = &state->wg.peers[i];

        if (!p->in_use) {
            continue;
        }
        for (size_t j = 0U; j < p->allowed_count; ++j) {
            if (p->allowed[j].family == 6U
                && wg_prefix_match(dst, p->allowed[j].ip, p->allowed[j].prefix_len, 16U)) {
                return true;
            }
        }
    }
    return false;
}

bool net_wg_tx_packet(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const uint8_t *ip_pkt,
    size_t len,
    bool is_v6
)
{
    if (state == NULL || ip_pkt == NULL || !state->wg.link_up || !state->wg.has_privkey
        || state->wg.encapsulating) {
        return false;
    }
    uint32_t mtu = state->wg.mtu != 0U ? state->wg.mtu : MICROS_NET_WG_MTU_DEFAULT;

    if (len > mtu || len > MICROS_NET_WG_MTU_MAX || len < (is_v6 ? 40U : 20U)) {
        return false;
    }
    const uint8_t *dst_ip = is_v6 ? &ip_pkt[24] : &ip_pkt[16];
    struct micros_net_wg_peer *peer = wg_find_peer_for_ip(&state->wg, is_v6 ? 6U : 4U, dst_ip);

    if (peer == NULL || peer->endpoint_family == 0U || peer->endpoint_port == 0U) {
        return false;
    }
    uint64_t now_ms = wg_now_ms(io);

    if (peer->cur.valid && peer->cur.send_counter < WG_REJECT_AFTER_MESSAGES
        && !(now_ms >= peer->cur.created_ms
             && now_ms - peer->cur.created_ms >= WG_REJECT_AFTER_TIME_MS)) {
        bool ok = wg_send_transport_payload(state, io, peer, ip_pkt, len, now_ms);

        /* Trigger proactive rekey after REKEY_AFTER_TIME_MS while continuing traffic. */
        if (ok && now_ms >= peer->cur.created_ms
            && now_ms - peer->cur.created_ms >= WG_REKEY_AFTER_TIME_MS
            && (!peer->hs.in_progress
                || (now_ms >= peer->hs.last_sent_ms
                    && now_ms - peer->hs.last_sent_ms >= WG_REKEY_TIMEOUT_MS))) {
            (void)wg_send_initiation(state, io, peer, now_ms);
        }
        return ok;
    }

    /* No active session: stage inner packet and initiate Noise_IKpsk2 handshake! */
    net_copy(peer->staged_pkt, ip_pkt, len);
    peer->staged_len = (uint16_t)len;
    peer->staged_is_v6 = is_v6;

    if (!peer->hs.in_progress
        || (now_ms >= peer->hs.last_sent_ms
            && now_ms - peer->hs.last_sent_ms >= WG_REKEY_TIMEOUT_MS)) {
        peer->hs.retries = 0U;
        (void)wg_send_initiation(state, io, peer, now_ms);
    }
    return true;
}

bool net_wg_rx_udp(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    uint8_t src_family,
    const uint8_t src_ip[16],
    uint16_t src_port,
    const uint8_t *payload,
    size_t len
)
{
    if (state == NULL || payload == NULL || !state->wg.link_up || !state->wg.has_privkey) {
        return false;
    }
    if (len < 4U || payload[1] != 0U || payload[2] != 0U || payload[3] != 0U) {
        return false;
    }
    uint64_t now_ms = wg_now_ms(io);

    /* Mix monotonic clock into RNG on WireGuard activity. */
    uint8_t ts[8];
    wg_wr64_le(ts, now_ms);
    net_wg_rng_mix(&state->wg.rng, ts, sizeof(ts));

    switch (payload[0]) {
    case WG_MSG_INITIATION:
        if (len == WG_INITIATION_SIZE) {
            wg_handle_initiation(state, io, src_family, src_ip, src_port, payload, now_ms);
            return true;
        }
        ++state->wg.stats_rx_drops;
        return true;
    case WG_MSG_RESPONSE:
        if (len == WG_RESPONSE_SIZE) {
            wg_handle_response(state, io, src_family, src_ip, src_port, payload, now_ms);
            return true;
        }
        ++state->wg.stats_rx_drops;
        return true;
    case WG_MSG_TRANSPORT:
        wg_handle_transport(state, io, src_family, src_ip, src_port, payload, len, now_ms);
        return true;
    default:
        return false;
    }
}

void net_wg_tick(
    struct micros_net_state *state,
    const struct micros_net_io *io
)
{
    if (state == NULL || !state->wg.link_up || !state->wg.has_privkey) {
        return;
    }
    uint64_t now_ms = wg_now_ms(io);

    for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
        struct micros_net_wg_peer *p = &state->wg.peers[i];

        if (!p->in_use) {
            continue;
        }
        if (p->cur.valid && now_ms >= p->cur.created_ms
            && now_ms - p->cur.created_ms >= WG_REJECT_AFTER_TIME_MS) {
            net_wg_zero(&p->cur, sizeof(p->cur));
        }
        if (p->next.valid && now_ms >= p->next.created_ms
            && now_ms - p->next.created_ms >= WG_REJECT_AFTER_TIME_MS) {
            net_wg_zero(&p->next, sizeof(p->next));
        }
        if (p->prev.valid && now_ms >= p->prev.created_ms
            && now_ms - p->prev.created_ms >= WG_REJECT_AFTER_TIME_MS) {
            net_wg_zero(&p->prev, sizeof(p->prev));
        }
        if (p->hs.in_progress && now_ms >= p->hs.last_sent_ms
            && now_ms - p->hs.last_sent_ms >= WG_REKEY_TIMEOUT_MS) {
            if (p->hs.retries < WG_HANDSHAKE_MAX_RETRIES) {
                ++p->hs.retries;
                (void)wg_send_initiation(state, io, p, now_ms);
            } else {
                net_wg_zero(&p->hs, sizeof(p->hs));
                p->staged_len = 0U;
            }
        }
        if (p->keepalive_sec > 0U && p->endpoint_family != 0U && p->endpoint_port != 0U) {
            uint64_t ka_ms = (uint64_t)p->keepalive_sec * 1000U;

            if (p->cur.valid) {
                if (now_ms >= p->last_tx_ms && now_ms - p->last_tx_ms >= ka_ms) {
                    (void)wg_send_transport_payload(state, io, p, NULL, 0U, now_ms);
                }
            } else if (!p->hs.in_progress
                       && (p->last_tx_ms == 0U
                           || (now_ms >= p->last_tx_ms && now_ms - p->last_tx_ms >= ka_ms))) {
                p->last_tx_ms = now_ms;
                (void)wg_send_initiation(state, io, p, now_ms);
            }
        }
    }
}

static void wg_consider_dl(uint64_t *earliest, uint64_t d)
{
    if (d == 0U) {
        d = 1U;
    }
    if (*earliest == 0U || d < *earliest) {
        *earliest = d;
    }
}

uint64_t net_wg_next_timeout_ms(const struct micros_net_state *state)
{
    uint64_t earliest = 0U;

    if (state == NULL || !state->wg.link_up || !state->wg.has_privkey) {
        return 0U;
    }
    for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
        const struct micros_net_wg_peer *p = &state->wg.peers[i];

        if (!p->in_use) {
            continue;
        }
        if (p->cur.valid) {
            wg_consider_dl(&earliest, p->cur.created_ms + WG_REJECT_AFTER_TIME_MS);
        }
        if (p->next.valid) {
            wg_consider_dl(&earliest, p->next.created_ms + WG_REJECT_AFTER_TIME_MS);
        }
        if (p->prev.valid) {
            wg_consider_dl(&earliest, p->prev.created_ms + WG_REJECT_AFTER_TIME_MS);
        }
        if (p->hs.in_progress) {
            wg_consider_dl(&earliest, p->hs.last_sent_ms + WG_REKEY_TIMEOUT_MS);
        }
        if (p->keepalive_sec > 0U && p->endpoint_family != 0U && p->endpoint_port != 0U) {
            uint64_t ka_ms = (uint64_t)p->keepalive_sec * 1000U;

            if (p->cur.valid) {
                wg_consider_dl(&earliest, p->last_tx_ms + ka_ms);
            } else if (!p->hs.in_progress) {
                wg_consider_dl(&earliest, p->last_tx_ms == 0U ? 1U : (p->last_tx_ms + ka_ms));
            }
        }
    }
    return earliest;
}

static void wg_recompute_all_ss(struct micros_net_wg_state *wg)
{
    for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
        struct micros_net_wg_peer *p = &wg->peers[i];

        if (!p->in_use) {
            continue;
        }
        /* Interface static private key rotated: wipe stale sessions, handshakes, and TAI64N. */
        net_wg_zero(&p->hs, sizeof(p->hs));
        net_wg_zero(&p->cur, sizeof(p->cur));
        net_wg_zero(&p->next, sizeof(p->next));
        net_wg_zero(&p->prev, sizeof(p->prev));
        net_wg_zero(p->last_tai64n, sizeof(p->last_tai64n));
        p->has_tai64n = false;
        p->staged_len = 0U;
        net_wg_zero(p->precomputed_ss, 32U);
        p->has_ss = wg->has_privkey
            && !net_wg_ct_eq(wg->public_key, p->public_key, 32U)
            && net_wg_x25519(p->precomputed_ss, wg->private_key, p->public_key);
    }
}

enum micros_vfs_result net_cfg_wg_dispatch(
    struct micros_net_state *state,
    const struct micros_net_io *io,
    const struct micros_net_config_req *req,
    uint32_t *val_out
)
{
    struct micros_net_wg_state *wg = &state->wg;

    (void)val_out;
    switch (req->cmd) {
    case MICROS_NET_CFG_WG_SET_IFACE: {
        uint32_t allowed = MICROS_NET_WG_IFACE_SET_PRIVKEY
            | MICROS_NET_WG_IFACE_SET_PORT
            | MICROS_NET_WG_IFACE_SET_ENTROPY
            | MICROS_NET_WG_IFACE_SET_IPV6;

        if (req->flags == 0U || (req->flags & ~allowed) != 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_WG_IFACE_SET_ENTROPY) != 0U
            && (req->flags & MICROS_NET_WG_IFACE_SET_IPV6) != 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_WG_IFACE_SET_PORT) != 0U && req->u16_a == 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_WG_IFACE_SET_IPV6) != 0U) {
            if (req->u8_a > 128U || (req->u8_a == 0U && !net_ipv6_is_zero(req->ip_a))) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        if ((req->flags & MICROS_NET_WG_IFACE_SET_ENTROPY) != 0U) {
            uint8_t ent[32];

            net_copy(ent, req->ip_a, 16U);
            net_copy(ent + 16U, req->ip_b, 16U);
            net_wg_rng_mix(&wg->rng, ent, 32U);
            net_wg_zero(ent, sizeof(ent));
        }
        if ((req->flags & MICROS_NET_WG_IFACE_SET_PRIVKEY) != 0U) {
            uint8_t pub[32];
            uint8_t ts[8];

            if (!net_wg_x25519_base(pub, req->key_a)) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
            net_copy(wg->private_key, req->key_a, 32U);
            net_copy(wg->public_key, pub, 32U);
            wg->has_privkey = true;
            wg_wr64_le(ts, wg_now_ms(io));
            net_wg_rng_mix(&wg->rng, wg->private_key, 32U);
            net_wg_rng_mix(&wg->rng, ts, sizeof(ts));
            wg_recompute_all_ss(wg);
        }
        if ((req->flags & MICROS_NET_WG_IFACE_SET_PORT) != 0U) {
            wg->listen_port = req->u16_a;
        }
        if ((req->flags & MICROS_NET_WG_IFACE_SET_IPV6) != 0U) {
            net_copy(wg->ipv6, req->ip_a, 16U);
            wg->ipv6_prefix_len = req->u8_a;
        }
        return MICROS_VFS_RESULT_OK;
    }

    case MICROS_NET_CFG_WG_SET_PEER: {
        uint32_t allowed = MICROS_NET_WG_PEER_SET_ENDPOINT
            | MICROS_NET_WG_PEER_SET_KEEPALIVE
            | MICROS_NET_WG_PEER_REPLACE_ALLOWED
            | MICROS_NET_WG_PEER_INITIATE;

        if ((req->flags & ~allowed) != 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        uint8_t nz = 0U;

        for (size_t i = 0U; i < 32U; ++i) {
            nz |= req->key_a[i];
        }
        if (nz == 0U) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if (wg->has_privkey && net_wg_ct_eq(wg->public_key, req->key_a, 32U)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((req->flags & MICROS_NET_WG_PEER_SET_ENDPOINT) != 0U) {
            if ((req->u8_a != 4U && req->u8_a != 6U) || req->u16_a == 0U) {
                return MICROS_VFS_RESULT_MALFORMED;
            }
        }
        struct micros_net_wg_peer *peer = wg_find_peer_by_pub(wg, req->key_a);

        if (peer == NULL) {
            for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
                if (!wg->peers[i].in_use) {
                    peer = &wg->peers[i];
                    net_wg_zero(peer, sizeof(*peer));
                    peer->in_use = true;
                    net_copy(peer->public_key, req->key_a, 32U);
                    break;
                }
            }
            if (peer == NULL) {
                return MICROS_VFS_RESULT_NO_SPACE;
            }
        }
        if (wg->has_privkey) {
            peer->has_ss = net_wg_x25519(peer->precomputed_ss, wg->private_key, peer->public_key);
        }
        if ((req->flags & MICROS_NET_WG_PEER_SET_ENDPOINT) != 0U) {
            peer->endpoint_family = req->u8_a;
            net_copy(peer->endpoint_ip, req->ip_a, 16U);
            peer->endpoint_port = req->u16_a;
        }
        if ((req->flags & MICROS_NET_WG_PEER_SET_KEEPALIVE) != 0U) {
            peer->keepalive_sec = req->u16_b;
        }
        if ((req->flags & MICROS_NET_WG_PEER_REPLACE_ALLOWED) != 0U) {
            peer->allowed_count = 0U;
            net_zero(peer->allowed, sizeof(peer->allowed));
        }
        if ((req->flags & MICROS_NET_WG_PEER_INITIATE) != 0U && wg->link_up) {
            (void)wg_send_initiation(state, io, peer, wg_now_ms(io));
        }
        return MICROS_VFS_RESULT_OK;
    }

    case MICROS_NET_CFG_WG_SET_PEER_PSK: {
        struct micros_net_wg_peer *peer = wg_find_peer_by_pub(wg, req->key_a);

        if (peer == NULL) {
            return MICROS_VFS_RESULT_NOT_FOUND;
        }
        net_copy(peer->psk, req->ip_a, 16U);
        net_copy(peer->psk + 16U, req->ip_b, 16U);
        uint8_t nz = 0U;

        for (size_t i = 0U; i < 32U; ++i) {
            nz |= peer->psk[i];
        }
        peer->has_psk = (nz != 0U);
        return MICROS_VFS_RESULT_OK;
    }

    case MICROS_NET_CFG_WG_ADD_ALLOWED_IP: {
        struct micros_net_wg_peer *peer = wg_find_peer_by_pub(wg, req->key_a);

        if (peer == NULL) {
            return MICROS_VFS_RESULT_NOT_FOUND;
        }
        uint8_t fam = req->u8_a;
        uint8_t pfx = req->u8_b;

        if ((fam != 4U || pfx > 32U) && (fam != 6U || pfx > 128U)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        uint8_t masked[16];

        net_copy(masked, req->ip_a, 16U);
        wg_mask_prefix(masked, pfx, fam == 6U ? 16U : 4U);
        if (fam == 4U) {
            net_zero(masked + 4U, 12U);
        }
        /* Idempotent if already present on this peer; check capacity BEFORE mutating other peers. */
        for (size_t i = 0U; i < peer->allowed_count; ++i) {
            if (peer->allowed[i].family == fam && peer->allowed[i].prefix_len == pfx
                && net_eq(peer->allowed[i].ip, masked, 16U)) {
                return MICROS_VFS_RESULT_OK;
            }
        }
        if (peer->allowed_count >= MICROS_NET_WG_ALLOWED_IPS_MAX) {
            return MICROS_VFS_RESULT_NO_SPACE;
        }
        /* WireGuard Cryptokey Routing uniqueness: steal matching CIDR from any other peer. */
        for (size_t k = 0U; k < MICROS_NET_WG_PEER_CAPACITY; ++k) {
            struct micros_net_wg_peer *other = &wg->peers[k];

            if (!other->in_use || other == peer) {
                continue;
            }
            for (size_t j = 0U; j < other->allowed_count; ) {
                if (other->allowed[j].family == fam && other->allowed[j].prefix_len == pfx
                    && net_eq(other->allowed[j].ip, masked, 16U)) {
                    for (size_t m = j + 1U; m < other->allowed_count; ++m) {
                        net_copy(&other->allowed[m - 1U], &other->allowed[m], sizeof(other->allowed[0]));
                    }
                    --other->allowed_count;
                    net_zero(&other->allowed[other->allowed_count], sizeof(other->allowed[0]));
                } else {
                    ++j;
                }
            }
        }
        struct micros_net_wg_allowed_ip *dst = &peer->allowed[peer->allowed_count++];

        dst->family = fam;
        dst->prefix_len = pfx;
        net_copy(dst->ip, masked, 16U);
        return MICROS_VFS_RESULT_OK;
    }

    case MICROS_NET_CFG_WG_DEL_PEER: {
        struct micros_net_wg_peer *peer = wg_find_peer_by_pub(wg, req->key_a);

        if (peer == NULL) {
            return MICROS_VFS_RESULT_NOT_FOUND;
        }
        net_wg_zero(peer, sizeof(*peer));
        return MICROS_VFS_RESULT_OK;
    }

    case MICROS_NET_CFG_WG_FLUSH: {
        /* Preserve CSPRNG entropy pool (ratcheted forward) and TAI64N monotonicity across flush. */
        struct net_wg_rng saved_rng;
        uint32_t saved_tai = wg->tai_bump;
        uint8_t ts[8];

        net_copy(&saved_rng, &wg->rng, sizeof(saved_rng));
        net_wg_zero(wg, sizeof(*wg));
        wg->mtu = MICROS_NET_WG_MTU_DEFAULT;
        wg->listen_port = 51820U;
        net_copy(&wg->rng, &saved_rng, sizeof(wg->rng));
        wg->tai_bump = saved_tai;
        net_wg_zero(&saved_rng, sizeof(saved_rng));
        wg_wr64_le(ts, wg_now_ms(io));
        net_wg_rng_mix(&wg->rng, ts, sizeof(ts));
        net_wg_rng_bytes(&wg->rng, NULL, 0U);
        net_route_sync_system(state);
        return MICROS_VFS_RESULT_OK;
    }

    default:
        return MICROS_VFS_RESULT_BAD_TYPE;
    }
}

void micros_net_fill_wg_snapshot(
    const struct micros_net_state *state,
    struct micros_net_wg_snapshot *out
)
{
    if (out == NULL) {
        return;
    }
    net_zero(out, sizeof(*out));
    out->version = MICROS_NET_PROTOCOL_VERSION;
    if (state == NULL || !state->initialized) {
        return;
    }
    const struct micros_net_wg_state *wg = &state->wg;

    out->flags = (wg->link_up ? MICROS_NET_WG_SNAP_LINK_UP : 0U)
        | (wg->has_privkey ? MICROS_NET_WG_SNAP_HAS_PRIVKEY : 0U);
    out->mtu = wg->mtu;
    out->ipv4_be = wg->ipv4_be;
    out->netmask_be = wg->netmask_be;
    out->listen_port = wg->listen_port;
    out->ipv6_prefix_len = wg->ipv6_prefix_len;
    net_copy(out->public_key, wg->public_key, 32U);
    net_copy(out->ipv6, wg->ipv6, 16U);
    out->rx_packets = wg->stats_rx_packets;
    out->rx_bytes = wg->stats_rx_bytes;
    out->tx_packets = wg->stats_tx_packets;
    out->tx_bytes = wg->stats_tx_bytes;
    out->rx_drops = wg->stats_rx_drops;
    out->handshakes_ok = wg->stats_handshakes_ok;
    out->replay_drops = wg->stats_replay_drops;
    out->ckr_drops = wg->stats_ckr_drops;

    uint8_t n = 0U;

    for (size_t i = 0U; i < MICROS_NET_WG_PEER_CAPACITY; ++i) {
        const struct micros_net_wg_peer *p = &wg->peers[i];

        if (!p->in_use) {
            continue;
        }
        struct micros_net_wg_peer_info *dst = &out->peers[n++];

        net_copy(dst->public_key, p->public_key, 32U);
        net_copy(dst->endpoint_ip, p->endpoint_ip, 16U);
        dst->endpoint_port = p->endpoint_port;
        dst->endpoint_family = p->endpoint_family;
        dst->has_psk = p->has_psk ? 1U : 0U;
        dst->has_session = p->cur.valid ? 1U : 0U;
        dst->allowed_count = p->allowed_count;
        dst->keepalive_sec = p->keepalive_sec;
        dst->latest_handshake_ms = p->latest_handshake_ms;
        dst->rx_bytes = p->rx_bytes;
        dst->tx_bytes = p->tx_bytes;
        dst->rx_packets = p->rx_packets;
        dst->tx_packets = p->tx_packets;
        for (size_t j = 0U; j < p->allowed_count && j < MICROS_NET_WG_ALLOWED_IPS_MAX; ++j) {
            dst->allowed[j].family = p->allowed[j].family;
            dst->allowed[j].prefix_len = p->allowed[j].prefix_len;
            net_copy(dst->allowed[j].ip, p->allowed[j].ip, 16U);
        }
    }
    out->peer_count = n;
}

#define _XOPEN_SOURCE 700

#include "user/posix_net_utils/nu_tls.h"

#include <string.h>

void tls_hmac_sha256(
    const uint8_t *key,
    size_t key_len,
    const uint8_t *msg,
    size_t msg_len,
    uint8_t out[32]
)
{
    uint8_t kpad[64];
    uint8_t ipad[64];
    uint8_t opad[64];
    uint8_t inner[32];
    struct ssh_sha256_ctx ctx;

    memset(kpad, 0, sizeof(kpad));
    if (key_len > sizeof(kpad)) {
        ssh_sha256(key, key_len, kpad);
    } else if (key_len > 0U && key != NULL) {
        memcpy(kpad, key, key_len);
    }
    for (size_t i = 0U; i < 64U; ++i) {
        ipad[i] = kpad[i] ^ 0x36U;
        opad[i] = kpad[i] ^ 0x5cU;
    }

    ssh_sha256_init(&ctx);
    ssh_sha256_update(&ctx, ipad, sizeof(ipad));
    if (msg_len > 0U && msg != NULL) {
        ssh_sha256_update(&ctx, msg, msg_len);
    }
    ssh_sha256_final(&ctx, inner);

    ssh_sha256_init(&ctx);
    ssh_sha256_update(&ctx, opad, sizeof(opad));
    ssh_sha256_update(&ctx, inner, sizeof(inner));
    ssh_sha256_final(&ctx, out);

    ssh_zero_mem(&ctx, sizeof(ctx));
    ssh_zero_mem(kpad, sizeof(kpad));
    ssh_zero_mem(ipad, sizeof(ipad));
    ssh_zero_mem(opad, sizeof(opad));
    ssh_zero_mem(inner, sizeof(inner));
}

void tls_hkdf_extract(
    const uint8_t *salt,
    size_t salt_len,
    const uint8_t *ikm,
    size_t ikm_len,
    uint8_t prk[32]
)
{
    uint8_t zeros[32];

    memset(zeros, 0, sizeof(zeros));
    if (salt == NULL || salt_len == 0U) {
        salt = zeros;
        salt_len = sizeof(zeros);
    }
    tls_hmac_sha256(salt, salt_len, ikm, ikm_len, prk);
}

bool tls_hkdf_expand(
    const uint8_t prk[32],
    const uint8_t *info,
    size_t info_len,
    uint8_t *okm,
    size_t okm_len
)
{
    if (okm_len > 255U * 32U || (okm_len > 0U && okm == NULL)) {
        return false;
    }
    if (okm_len == 0U) {
        return true;
    }
    uint8_t t[32];
    uint8_t kpad[64];
    uint8_t ipad[64];
    uint8_t opad[64];

    memset(kpad, 0, sizeof(kpad));
    memcpy(kpad, prk, 32U);
    for (size_t i = 0U; i < 64U; ++i) {
        ipad[i] = kpad[i] ^ 0x36U;
        opad[i] = kpad[i] ^ 0x5cU;
    }

    size_t done = 0U;
    uint8_t ctr = 1U;

    while (done < okm_len) {
        struct ssh_sha256_ctx ctx;
        uint8_t inner[32];

        ssh_sha256_init(&ctx);
        ssh_sha256_update(&ctx, ipad, sizeof(ipad));
        if (ctr > 1U) {
            ssh_sha256_update(&ctx, t, sizeof(t));
        }
        if (info_len > 0U && info != NULL) {
            ssh_sha256_update(&ctx, info, info_len);
        }
        ssh_sha256_update(&ctx, &ctr, 1U);
        ssh_sha256_final(&ctx, inner);

        ssh_sha256_init(&ctx);
        ssh_sha256_update(&ctx, opad, sizeof(opad));
        ssh_sha256_update(&ctx, inner, sizeof(inner));
        ssh_sha256_final(&ctx, t);

        size_t take = okm_len - done;

        if (take > 32U) take = 32U;
        memcpy(okm + done, t, take);
        done += take;
        ++ctr;
        ssh_zero_mem(&ctx, sizeof(ctx));
        ssh_zero_mem(inner, sizeof(inner));
    }

    ssh_zero_mem(t, sizeof(t));
    ssh_zero_mem(kpad, sizeof(kpad));
    ssh_zero_mem(ipad, sizeof(ipad));
    ssh_zero_mem(opad, sizeof(opad));
    return true;
}

bool tls_hkdf_expand_label(
    const uint8_t secret[32],
    const char *label,
    const uint8_t *context,
    size_t context_len,
    uint8_t *out,
    size_t out_len
)
{
    if (label == NULL || out_len > 65535U || context_len > 255U) {
        return false;
    }
    size_t llen = strlen(label);

    if (llen > 64U || context_len > 64U) {
        return false;
    }
    uint8_t hkdf_label[2U + 1U + 6U + 64U + 1U + 64U];
    size_t pos = 0U;

    hkdf_label[pos++] = (uint8_t)((out_len >> 8) & 0xffU);
    hkdf_label[pos++] = (uint8_t)(out_len & 0xffU);
    hkdf_label[pos++] = (uint8_t)(6U + llen);
    memcpy(hkdf_label + pos, "tls13 ", 6U);
    pos += 6U;
    memcpy(hkdf_label + pos, label, llen);
    pos += llen;
    hkdf_label[pos++] = (uint8_t)context_len;
    if (context_len > 0U && context != NULL) {
        memcpy(hkdf_label + pos, context, context_len);
        pos += context_len;
    }
    bool ok = tls_hkdf_expand(secret, hkdf_label, pos, out, out_len);

    ssh_zero_mem(hkdf_label, pos);
    return ok;
}

bool tls_derive_secret(
    const uint8_t secret[32],
    const char *label,
    const uint8_t transcript_hash[32],
    uint8_t out[32]
)
{
    return tls_hkdf_expand_label(secret, label, transcript_hash, 32U, out, 32U);
}

bool tls_derive_traffic_keys(
    const uint8_t traffic_secret[32],
    uint8_t key_out[32],
    uint8_t iv_out[12]
)
{
    return tls_hkdf_expand_label(traffic_secret, "key", NULL, 0U, key_out, 32U)
        && tls_hkdf_expand_label(traffic_secret, "iv", NULL, 0U, iv_out, 12U);
}

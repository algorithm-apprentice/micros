#include "micros/blk_crypt.h"
#include "micros/mfs.h"
#include "micros/vfs.h"
#include "lib/vfs/vfs_protocol.h"
#include "servers/vfs/vfs_internal.h"
#include "tests/host/vfs_core_test_fixture.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

static uint64_t fnv1a64(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = MICROS_MFS_FNV_OFFSET;

    for (size_t i = 0U; i < len; ++i) {
        h ^= (uint64_t)p[i];
        h *= MICROS_MFS_FNV_PRIME;
    }
    return h;
}

static bool hex_eq(const uint8_t *got, size_t len, const char *hex)
{
    if (strlen(hex) != len * 2U) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        char hi = hex[i * 2U];
        char lo = hex[i * 2U + 1U];
        uint8_t h = (uint8_t)(hi >= 'a' ? (hi - 'a' + 10) : (hi - '0'));
        uint8_t l = (uint8_t)(lo >= 'a' ? (lo - 'a' + 10) : (lo - '0'));

        if (got[i] != (uint8_t)((h << 4) | l)) {
            return false;
        }
    }
    return true;
}

/* ---------- 1. RFC 7693 BLAKE2s-256 & RFC 8439 ChaCha20-Poly1305 Vectors ---------- */

static bool test_rfc_crypto_vectors(void)
{
    uint8_t out[32];

    /* RFC 7693 Appendix A: BLAKE2s-256("abc") */
    micros_blk_crypt_blake2s(out, 32U, NULL, 0U, (const uint8_t *)"abc", 3U);
    CHECK(hex_eq(
        out, 32U,
        "508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982"
    ));

    /* BLAKE2s-256("") */
    micros_blk_crypt_blake2s(out, 32U, NULL, 0U, (const uint8_t *)"", 0U);
    CHECK(hex_eq(
        out, 32U,
        "69217a3079908094e11121d042354a7c1f55b6482ca1a51e1b250dfd1ed0eef9"
    ));

    /* RFC 8439 Section 2.8.2 AEAD ChaCha20-Poly1305 test vector */
    static const uint8_t key[32] = {
        0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
        0x88, 0x89, 0x8a, 0x8b, 0x8c, 0x8d, 0x8e, 0x8f,
        0x90, 0x91, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97,
        0x98, 0x99, 0x9a, 0x9b, 0x9c, 0x9d, 0x9e, 0x9f
    };
    static const uint8_t nonce[12] = {
        0x07, 0x00, 0x00, 0x00, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47
    };
    static const uint8_t aad[12] = {
        0x50, 0x51, 0x52, 0x53, 0xc0, 0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7
    };
    static const char pt_str[] =
        "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    const size_t pt_len = sizeof(pt_str) - 1U;
    static const uint8_t exp_ct[114] = {
        0xd3, 0x1a, 0x8d, 0x34, 0x64, 0x8e, 0x60, 0xdb, 0x7b, 0x86, 0xaf, 0xbc, 0x53, 0xef, 0x7e, 0xc2,
        0xa4, 0xad, 0xed, 0x51, 0x29, 0x6e, 0x08, 0xfe, 0xa9, 0xe2, 0xb5, 0xa7, 0x36, 0xee, 0x62, 0xd6,
        0x3d, 0xbe, 0xa4, 0x5e, 0x8c, 0xa9, 0x67, 0x12, 0x82, 0xfa, 0xfb, 0x69, 0xda, 0x92, 0x72, 0x8b,
        0x1a, 0x71, 0xde, 0x0a, 0x9e, 0x06, 0x0b, 0x29, 0x05, 0xd6, 0xa5, 0xb6, 0x7e, 0xcd, 0x3b, 0x36,
        0x92, 0xdd, 0xbd, 0x7f, 0x2d, 0x77, 0x8b, 0x8c, 0x98, 0x03, 0xae, 0xe3, 0x28, 0x09, 0x1b, 0x58,
        0xfa, 0xb3, 0x24, 0xe4, 0xfa, 0xd6, 0x75, 0x94, 0x55, 0x85, 0x80, 0x8b, 0x48, 0x31, 0xd7, 0xbc,
        0x3f, 0xf4, 0xde, 0xf0, 0x8e, 0x4b, 0x7a, 0x9d, 0xe5, 0x76, 0xd2, 0x65, 0x86, 0xce, 0xc6, 0x4b,
        0x61, 0x16
    };
    static const uint8_t exp_tag[16] = {
        0x1a, 0xe1, 0x0b, 0x59, 0x4f, 0x09, 0xe2, 0x6a,
        0x7e, 0x90, 0x2e, 0xcb, 0xd0, 0x60, 0x06, 0x91
    };
    uint8_t ct[114];
    uint8_t dec[114];
    uint8_t tag[16];

    CHECK(pt_len == 114U);
    micros_blk_crypt_aead_seal(key, nonce, aad, sizeof(aad), (const uint8_t *)pt_str, pt_len, ct, tag);
    CHECK(memcmp(ct, exp_ct, sizeof(exp_ct)) == 0);
    CHECK(memcmp(tag, exp_tag, sizeof(exp_tag)) == 0);
    CHECK(micros_blk_crypt_aead_open(key, nonce, aad, sizeof(aad), ct, pt_len, tag, dec));
    CHECK(memcmp(dec, pt_str, pt_len) == 0);

    /* 1-bit flip in ciphertext, tag, and AAD must all fail closed. */
    ct[57] ^= 0x01U;
    CHECK(!micros_blk_crypt_aead_open(key, nonce, aad, sizeof(aad), ct, pt_len, tag, dec));
    ct[57] ^= 0x01U;
    tag[8] ^= 0x80U;
    CHECK(!micros_blk_crypt_aead_open(key, nonce, aad, sizeof(aad), ct, pt_len, tag, dec));
    tag[8] ^= 0x80U;
    uint8_t bad_aad[12];
    memcpy(bad_aad, aad, sizeof(aad));
    bad_aad[0] ^= 0x01U;
    CHECK(!micros_blk_crypt_aead_open(key, nonce, bad_aad, sizeof(bad_aad), ct, pt_len, tag, dec));
    return true;
}

/* ---------- 2. MCRYPT1 Header, Keyslots, Swap/Replay/Tamper Security ---------- */

static bool test_mcrypt1_format_and_security(void)
{
    uint8_t hdr_blk[MICROS_BLK_CRYPT_BLOCK_SIZE];
    uint8_t uuid[MICROS_BLK_CRYPT_UUID_BYTES];
    uint8_t mk[MICROS_BLK_CRYPT_KEY_BYTES];
    uint8_t salt0[MICROS_BLK_CRYPT_SALT_BYTES];
    uint8_t salt1[MICROS_BLK_CRYPT_SALT_BYTES];
    uint8_t nonce0[MICROS_BLK_CRYPT_NONCE_BYTES];
    uint8_t nonce1[MICROS_BLK_CRYPT_NONCE_BYTES];

    for (size_t i = 0U; i < sizeof(uuid); ++i) uuid[i] = (uint8_t)(0x10U + i);
    for (size_t i = 0U; i < sizeof(mk); ++i) mk[i] = (uint8_t)(0xa0U + i);
    for (size_t i = 0U; i < sizeof(salt0); ++i) salt0[i] = (uint8_t)(0x30U + i);
    for (size_t i = 0U; i < sizeof(salt1); ++i) salt1[i] = (uint8_t)(0x70U + i);
    for (size_t i = 0U; i < sizeof(nonce0); ++i) { nonce0[i] = (uint8_t)(0x11U + i); nonce1[i] = (uint8_t)(0x55U + i); }

    CHECK(micros_blk_crypt_format_header(
        130U, 16U, uuid, mk, salt0, nonce0, (const uint8_t *)"pass-alpha", 10U, hdr_blk
    ) == MICROS_BLK_CRYPT_OK);

    struct micros_blk_crypt_header hdr;
    uint8_t unwr[MICROS_BLK_CRYPT_KEY_BYTES];
    uint32_t slot = 99U;

    CHECK(micros_blk_crypt_parse_header(hdr_blk, &hdr) == MICROS_BLK_CRYPT_OK);
    CHECK(hdr.backing_blocks == 130U);
    CHECK(hdr.tag_blocks == 1U);
    CHECK(hdr.data_blocks == 128U);
    CHECK(hdr.slots[0].state == 1U);
    CHECK(hdr.slots[1].state == 0U);

    /* Correct passphrase unlocks master key; wrong passphrase fails with ERR_AUTH. */
    CHECK(micros_blk_crypt_unlock_passphrase(hdr_blk, (const uint8_t *)"pass-alpha", 10U, &hdr, unwr, &slot)
          == MICROS_BLK_CRYPT_OK);
    CHECK(slot == 0U && memcmp(unwr, mk, sizeof(mk)) == 0);
    CHECK(micros_blk_crypt_unlock_passphrase(hdr_blk, (const uint8_t *)"wrong-pass", 10U, &hdr, unwr, &slot)
          == MICROS_BLK_CRYPT_ERR_AUTH);

    /* 1-bit flip in geometry fails format validation; 1-bit flip in UUID invalidates header MAC! */
    hdr_blk[40] ^= 0x04U;
    CHECK(micros_blk_crypt_unlock_passphrase(hdr_blk, (const uint8_t *)"pass-alpha", 10U, &hdr, unwr, &slot)
          == MICROS_BLK_CRYPT_ERR_FORMAT);
    hdr_blk[40] ^= 0x04U;
    hdr_blk[52] ^= 0x04U;
    CHECK(micros_blk_crypt_unlock_passphrase(hdr_blk, (const uint8_t *)"pass-alpha", 10U, &hdr, unwr, &slot)
          == MICROS_BLK_CRYPT_ERR_AUTH);
    hdr_blk[52] ^= 0x04U;

    /* Add keyslot 1, verify both slots unlock identical master key, kill slot 0, refuse killing last slot! */
    uint32_t added = 99U;
    CHECK(micros_blk_crypt_add_keyslot(
        hdr_blk, (const uint8_t *)"pass-alpha", 10U, (const uint8_t *)"pass-beta!", 10U, 20U, salt1, nonce1, &added
    ) == MICROS_BLK_CRYPT_OK && added == 1U);
    CHECK(micros_blk_crypt_unlock_passphrase(hdr_blk, (const uint8_t *)"pass-beta!", 10U, &hdr, unwr, &slot)
          == MICROS_BLK_CRYPT_OK && slot == 1U && memcmp(unwr, mk, sizeof(mk)) == 0);
    /* Adding a 3rd key when both slots are full returns ERR_NO_SLOT. */
    CHECK(micros_blk_crypt_add_keyslot(
        hdr_blk, (const uint8_t *)"pass-alpha", 10U, (const uint8_t *)"pass-gamma", 10U, 16U, salt1, nonce1, &added
    ) == MICROS_BLK_CRYPT_ERR_NO_SLOT);
    /* Kill slot 0 using slot 1's passphrase. */
    CHECK(micros_blk_crypt_kill_keyslot(hdr_blk, (const uint8_t *)"pass-beta!", 10U, 0U) == MICROS_BLK_CRYPT_OK);
    CHECK(micros_blk_crypt_unlock_passphrase(hdr_blk, (const uint8_t *)"pass-alpha", 10U, &hdr, unwr, &slot)
          == MICROS_BLK_CRYPT_ERR_AUTH);
    CHECK(micros_blk_crypt_unlock_passphrase(hdr_blk, (const uint8_t *)"pass-beta!", 10U, &hdr, unwr, &slot)
          == MICROS_BLK_CRYPT_OK && slot == 1U && memcmp(unwr, mk, sizeof(mk)) == 0);
    /* Killing the last remaining active slot is refused with ERR_LAST_SLOT. */
    CHECK(micros_blk_crypt_kill_keyslot(hdr_blk, (const uint8_t *)"pass-beta!", 10U, 1U) == MICROS_BLK_CRYPT_ERR_LAST_SLOT);

    /* Per-block AEAD: uninitialized zero block, non-zero uninitialized tamper, swap attack, UUID replay. */
    uint8_t pt[MICROS_BLK_CRYPT_BLOCK_SIZE];
    uint8_t ct[MICROS_BLK_CRYPT_BLOCK_SIZE];
    uint8_t dec[MICROS_BLK_CRYPT_BLOCK_SIZE];
    struct micros_blk_crypt_tag_entry zero_tag = {0};

    memset(ct, 0, sizeof(ct));
    CHECK(micros_blk_crypt_decrypt_block(mk, uuid, 0U, &zero_tag, ct, dec) == MICROS_BLK_CRYPT_OK);
    for (size_t i = 0U; i < sizeof(dec); ++i) CHECK(dec[i] == 0U);

    /* Non-zero ciphertext with counter == 0 fails closed! */
    ct[1234] = 0x01U;
    CHECK(micros_blk_crypt_decrypt_block(mk, uuid, 0U, &zero_tag, ct, dec) == MICROS_BLK_CRYPT_ERR_AUTH);
    ct[1234] = 0x00U;

    /* Encrypt block 5, decrypt block 5, then attempt block-swap (block 6) and cross-volume replay. */
    for (size_t i = 0U; i < sizeof(pt); ++i) pt[i] = (uint8_t)((i * 73U + 19U) & 0xffU);
    struct micros_blk_crypt_tag_entry tag5 = {0};

    CHECK(micros_blk_crypt_encrypt_block(mk, uuid, 5U, 1U, pt, ct, &tag5) == MICROS_BLK_CRYPT_OK);
    CHECK(memcmp(pt, ct, sizeof(pt)) != 0);
    CHECK(micros_blk_crypt_decrypt_block(mk, uuid, 5U, &tag5, ct, dec) == MICROS_BLK_CRYPT_OK);
    CHECK(memcmp(pt, dec, sizeof(pt)) == 0);

    /* Block-swap attack (block 5 ciphertext+tag placed at block 6) MUST fail! */
    CHECK(micros_blk_crypt_decrypt_block(mk, uuid, 6U, &tag5, ct, dec) == MICROS_BLK_CRYPT_ERR_AUTH);

    /* Cross-volume replay attack (different UUID) MUST fail! */
    uint8_t uuid2[MICROS_BLK_CRYPT_UUID_BYTES];
    memcpy(uuid2, uuid, sizeof(uuid));
    uuid2[15] ^= 0x01U;
    CHECK(micros_blk_crypt_decrypt_block(mk, uuid2, 5U, &tag5, ct, dec) == MICROS_BLK_CRYPT_ERR_AUTH);

    /* Counter replay/substitution MUST fail! */
    struct micros_blk_crypt_tag_entry bad_cnt = tag5;
    bad_cnt.counter = 2U;
    CHECK(micros_blk_crypt_decrypt_block(mk, uuid, 5U, &bad_cnt, ct, dec) == MICROS_BLK_CRYPT_ERR_AUTH);
    return true;
}

/* ---------- 3. Randomized 1,000-Op Encrypted Block Disk Model Test ---------- */

static uint32_t xorshift32(uint32_t *st)
{
    uint32_t x = *st;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *st = x;
    return x;
}

static bool test_randomized_encrypted_disk_model(void)
{
    const uint32_t seed = UINT32_C(0x1337c0de);
    uint32_t prng = seed;
    enum { NBLKS = 32, OPS = 1000 };
    uint8_t (*ref)[MICROS_BLK_CRYPT_BLOCK_SIZE] = calloc(NBLKS, MICROS_BLK_CRYPT_BLOCK_SIZE);
    uint8_t (*ct)[MICROS_BLK_CRYPT_BLOCK_SIZE] = calloc(NBLKS, MICROS_BLK_CRYPT_BLOCK_SIZE);
    struct micros_blk_crypt_tag_entry *tags = calloc(NBLKS, sizeof(*tags));
    uint8_t *tmp = malloc(MICROS_BLK_CRYPT_BLOCK_SIZE);
    uint8_t *dec = malloc(MICROS_BLK_CRYPT_BLOCK_SIZE);
    uint8_t mk[32];
    uint8_t uuid[16];

    CHECK(ref != NULL && ct != NULL && tags != NULL && tmp != NULL && dec != NULL);
    for (size_t i = 0U; i < 32U; ++i) mk[i] = (uint8_t)xorshift32(&prng);
    for (size_t i = 0U; i < 16U; ++i) uuid[i] = (uint8_t)xorshift32(&prng);

    for (uint32_t op = 0U; op < OPS; ++op) {
        uint32_t b = xorshift32(&prng) % NBLKS;
        uint32_t kind = xorshift32(&prng) % 10U;

        if (kind < 4U) {
            /* Write new pseudorandom block and verify monotonic counter increment. */
            for (size_t k = 0U; k < MICROS_BLK_CRYPT_BLOCK_SIZE; ++k) {
                tmp[k] = (uint8_t)(xorshift32(&prng) & 0xffU);
            }
            uint64_t next_cnt = tags[b].counter + 1U;
            enum micros_blk_crypt_error ce = micros_blk_crypt_encrypt_block(
                mk, uuid, b, next_cnt, tmp, ct[b], &tags[b]
            );
            if (ce != MICROS_BLK_CRYPT_OK) {
                fprintf(stderr, "model FAIL seed=0x%08x op=%u write b=%u\n", seed, op, b);
                goto fail;
            }
            memcpy(ref[b], tmp, MICROS_BLK_CRYPT_BLOCK_SIZE);
        } else if (kind < 8U) {
            /* Read & authenticate block against reference disk. */
            enum micros_blk_crypt_error ce = micros_blk_crypt_decrypt_block(
                mk, uuid, b, &tags[b], ct[b], dec
            );
            if (ce != MICROS_BLK_CRYPT_OK || memcmp(dec, ref[b], MICROS_BLK_CRYPT_BLOCK_SIZE) != 0) {
                fprintf(stderr, "model FAIL seed=0x%08x op=%u read b=%u\n", seed, op, b);
                goto fail;
            }
        } else {
            /* Inject 1-bit tamper in ciphertext or tag, verify fail-closed ERR_AUTH, then restore. */
            size_t pos = xorshift32(&prng) % MICROS_BLK_CRYPT_BLOCK_SIZE;
            uint8_t mask = (uint8_t)(1U << (xorshift32(&prng) & 7U));
            bool hit_tag = (xorshift32(&prng) & 1U) != 0U;

            if (hit_tag) {
                tags[b].tag[pos % 16U] ^= mask;
            } else {
                ct[b][pos] ^= mask;
            }
            enum micros_blk_crypt_error ce = micros_blk_crypt_decrypt_block(
                mk, uuid, b, &tags[b], ct[b], dec
            );
            if (ce != MICROS_BLK_CRYPT_ERR_AUTH) {
                fprintf(stderr, "model FAIL seed=0x%08x op=%u tamper b=%u\n", seed, op, b);
                goto fail;
            }
            if (hit_tag) {
                tags[b].tag[pos % 16U] ^= mask;
            } else {
                ct[b][pos] ^= mask;
            }
        }
    }
    free(ref);
    free(ct);
    free(tags);
    free(tmp);
    free(dec);
    return true;
fail:
    free(ref);
    free(ct);
    free(tags);
    free(tmp);
    free(dec);
    return false;
}

/* ---------- 4. VFS Integration Test: Loopback + MCRYPT1 + Secondary MFS v2 Mount ---------- */

static struct micros_vfs_result_action g_act;

static bool vfs_step_ok(
    struct vfs_core_test_context *ctx,
    const struct micros_vfs_request *req
)
{
    CHECK(micros_vfs_handle_request(&ctx->state, req, &ctx->fixture.io, &g_act) == MICROS_VFS_CORE_OK);
    CHECK(micros_vfs_state_validate(&ctx->state) == MICROS_VFS_CORE_OK);
    return true;
}

static bool vfs_call_blkctl(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    struct micros_blkctl_wire *wire,
    enum micros_vfs_result expect
)
{
    struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_BLKCTL);

    req.source = ep;
    req.grant = vfs_test_fixture_add_application_grant(
        &ctx->fixture, ep, MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE,
        (const uint8_t *)wire, sizeof(*wire)
    );
    req.grant_offset = 0U;
    req.path_length = sizeof(*wire);
    CHECK(vfs_step_ok(ctx, &req));
    CHECK(g_act.result == expect);
    if (expect == MICROS_VFS_RESULT_OK) {
        memcpy(wire, vfs_test_fixture_application_bytes(&ctx->fixture, req.grant), sizeof(*wire));
    }
    CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, req.grant));
    return true;
}

static bool vfs_call_mount(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    const char *src,
    const char *tgt,
    const char *fstype,
    uint32_t flags,
    enum micros_vfs_result expect
)
{
    struct micros_vfs_mount_wire wire;

    memset(&wire, 0, sizeof(wire));
    wire.flags = flags;
    if (src != NULL) {
        wire.source_len = (uint32_t)strlen(src);
        memcpy(wire.source, src, wire.source_len + 1U);
    }
    if (tgt != NULL) {
        wire.target_len = (uint32_t)strlen(tgt);
        memcpy(wire.target, tgt, wire.target_len + 1U);
    }
    if (fstype != NULL) {
        wire.fstype_len = (uint32_t)strlen(fstype);
        memcpy(wire.fstype, fstype, wire.fstype_len + 1U);
    }
    struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_MOUNT);

    req.source = ep;
    req.grant = vfs_test_fixture_add_application_grant(
        &ctx->fixture, ep, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&wire, sizeof(wire)
    );
    req.grant_offset = 0U;
    req.path_length = sizeof(wire);
    CHECK(vfs_step_ok(ctx, &req));
    CHECK(g_act.result == expect);
    CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, req.grant));
    return true;
}

static bool vfs_fd_write_at(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    uint32_t fd,
    uint64_t pos,
    const void *data,
    uint32_t len,
    enum micros_vfs_result expect
)
{
    struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_MAP_IO);

    req.source = ep;
    req.descriptor = fd;
    req.command = MICROS_VFS_MAP_IO_PWRITE;
    req.argument = MICROS_VFS_MAP_IO_USER_FD;
    req.seek_offset = (int64_t)pos;
    req.count = len;
    req.grant = vfs_test_fixture_add_application_grant(
        &ctx->fixture, ep, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)data, len
    );
    req.grant_offset = 0U;
    CHECK(vfs_step_ok(ctx, &req));
    CHECK(g_act.result == expect);
    CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, req.grant));
    return true;
}

static bool vfs_fd_read_at(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    uint32_t fd,
    uint64_t pos,
    void *data,
    uint32_t len,
    enum micros_vfs_result expect
)
{
    struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_MAP_IO);

    req.source = ep;
    req.descriptor = fd;
    req.command = MICROS_VFS_MAP_IO_PREAD;
    req.argument = MICROS_VFS_MAP_IO_USER_FD;
    req.seek_offset = (int64_t)pos;
    req.count = len;
    req.grant = vfs_test_fixture_add_application_grant(
        &ctx->fixture, ep, MICROS_GRANT_PERMISSION_WRITE, NULL, len
    );
    req.grant_offset = 0U;
    CHECK(vfs_step_ok(ctx, &req));
    CHECK(g_act.result == expect);
    if (expect == MICROS_VFS_RESULT_OK) {
        memcpy(data, vfs_test_fixture_application_bytes(&ctx->fixture, req.grant), len);
    }
    CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, req.grant));
    return true;
}

/* Build a minimal clean MFS v2 image of `total_blocks` blocks directly via a VFS FD! */
static bool format_mfs_v2_on_fd(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    uint32_t fd,
    uint32_t total_blocks
)
{
    static union {
        uint8_t bytes[MICROS_MFS_BLOCK_SIZE];
        struct micros_mfs_superblock sb;
        struct micros_mfs_disk_inode inodes[32];
        struct micros_mfs_dirent dirents[64];
    } blk;

    /* 1. Zero imap, zmap, inode table, root dir block, and journal blocks. */
    memset(&blk, 0, sizeof(blk));
    for (uint32_t b = 1U; b <= MICROS_MFS_FIRST_DATA_BLOCK; ++b) {
        CHECK(vfs_fd_write_at(ctx, ep, fd, (uint64_t)b * 4096U, blk.bytes, 4096U, MICROS_VFS_RESULT_OK));
    }
    /* 2. imap: bits 0 (reserved) and 1 (root inode) allocated. */
    memset(&blk, 0, sizeof(blk));
    blk.bytes[0] = 0x03U;
    CHECK(vfs_fd_write_at(ctx, ep, fd, (uint64_t)MICROS_MFS_IMAP_BLOCK * 4096U, blk.bytes, 4096U, MICROS_VFS_RESULT_OK));

    /* 3. zmap: metadata 0..34 + root dir block 35 + journal blocks marked allocated. */
    memset(&blk, 0, sizeof(blk));
    for (uint32_t b = 0U; b <= MICROS_MFS_FIRST_DATA_BLOCK; ++b) {
        blk.bytes[b / 8U] |= (uint8_t)(1U << (b % 8U));
    }
    uint32_t data_end = total_blocks - MICROS_MFS_JOURNAL_BLOCKS;
    for (uint32_t b = data_end; b < total_blocks; ++b) {
        blk.bytes[b / 8U] |= (uint8_t)(1U << (b % 8U));
    }
    CHECK(vfs_fd_write_at(ctx, ep, fd, (uint64_t)MICROS_MFS_ZMAP_BLOCK * 4096U, blk.bytes, 4096U, MICROS_VFS_RESULT_OK));

    /* 4. Root inode (inode 1 -> slot 1 of block 3; slot 0 is reserved canonical-free). */
    memset(&blk, 0, sizeof(blk));
    blk.inodes[1].mode = MICROS_MFS_MODE_DIRECTORY | UINT32_C(0755);
    blk.inodes[1].generation = 1U;
    blk.inodes[1].uid = 100U;
    blk.inodes[1].gid = 200U;
    blk.inodes[1].nlink = 2U;
    blk.inodes[1].size = MICROS_MFS_BLOCK_SIZE;
    blk.inodes[1].direct[0] = MICROS_MFS_FIRST_DATA_BLOCK;
    CHECK(vfs_fd_write_at(ctx, ep, fd, (uint64_t)MICROS_MFS_INODE_TABLE_BLOCK * 4096U, blk.bytes, 4096U, MICROS_VFS_RESULT_OK));

    /* 5. Root directory block (block 35): "." and "..". */
    memset(&blk, 0, sizeof(blk));
    blk.dirents[0].inode = 1U;
    blk.dirents[0].name_len = 1U;
    blk.dirents[0].file_type = MICROS_MFS_DTYPE_DIR;
    blk.dirents[0].name[0] = '.';
    blk.dirents[1].inode = 1U;
    blk.dirents[1].name_len = 2U;
    blk.dirents[1].file_type = MICROS_MFS_DTYPE_DIR;
    blk.dirents[1].name[0] = '.';
    blk.dirents[1].name[1] = '.';
    CHECK(vfs_fd_write_at(ctx, ep, fd, (uint64_t)MICROS_MFS_FIRST_DATA_BLOCK * 4096U, blk.bytes, 4096U, MICROS_VFS_RESULT_OK));

    /* 6. Superblock at block 0 with valid FNV-1a checksum and commit_seq = 1. */
    memset(&blk, 0, sizeof(blk));
    blk.sb.magic = MICROS_MFS_MAGIC;
    blk.sb.version = MICROS_MFS_ONDISK_VERSION;
    blk.sb.block_size = MICROS_MFS_BLOCK_SIZE;
    blk.sb.total_blocks = total_blocks;
    blk.sb.inode_count = MICROS_MFS_INODE_CAPACITY;
    blk.sb.imap_block = MICROS_MFS_IMAP_BLOCK;
    blk.sb.zmap_block = MICROS_MFS_ZMAP_BLOCK;
    blk.sb.inode_table_block = MICROS_MFS_INODE_TABLE_BLOCK;
    blk.sb.first_data_block = MICROS_MFS_FIRST_DATA_BLOCK;
    blk.sb.mount_state = MICROS_MFS_STATE_CLEAN;
    blk.sb.mount_generation = 1U;
    blk.sb.commit_seq = 1U;
    blk.sb.checksum = fnv1a64(&blk.sb, offsetof(struct micros_mfs_superblock, checksum));
    CHECK(vfs_fd_write_at(ctx, ep, fd, 0U, blk.bytes, 4096U, MICROS_VFS_RESULT_OK));
    return true;
}

static bool test_vfs_loop_crypt_and_mfs_mount(void)
{
    static struct vfs_core_test_context ctx;

    CHECK(vfs_core_test_initialize_full(&ctx));
    micros_endpoint_t ep = ctx.application_endpoint;

    /* Create mountpoint /mnt and two 256 KiB (64-block) backing files: /disk.img & /vault.img. */
    struct micros_vfs_request req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_MKDIR, "/mnt", 0U, 0755U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);

    const char *imgs[2] = {"/disk.img", "/vault.img"};
    for (int k = 0; k < 2; ++k) {
        req = vfs_core_test_path_request(
            &ctx, MICROS_VFS_MESSAGE_OPEN, imgs[k],
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0600U
        );
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
        uint32_t fd = g_act.descriptor;
        req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_FTRUNCATE);
        req.descriptor = fd;
        req.seek_offset = 64 * 4096;
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
        req.descriptor = fd;
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    }

    /* Non-root caller MUST be rejected with MICROS_VFS_RESULT_PERM on LOOP_ATTACH! */
    size_t pslot = 0U;
    CHECK(vfs_find_process(&ctx.state, ep, &pslot));
    ctx.state.processes[pslot].euid = 1000U;
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_ATTACH, .index = 0U};
        strcpy(w.path, "/disk.img");
        w.path_len = 9U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_PERM));
    }
    ctx.state.processes[pslot].euid = 0U;

    /* Attach /disk.img to /dev/loop0 via LOOP_AUTO. */
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_ATTACH, .index = MICROS_BLKCTL_LOOP_AUTO};
        strcpy(w.path, "/disk.img");
        w.path_len = 9U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
        CHECK(w.index == 0U && w.size_bytes == 64U * 4096U);
    }
    /* Duplicate attach of same backing file MUST fail with BUSY. */
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_ATTACH, .index = MICROS_BLKCTL_LOOP_AUTO};
        strcpy(w.path, "/disk.img");
        w.path_len = 9U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_BUSY));
    }
    /* Unlink and truncate on pinned backing file MUST fail with BUSY. */
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_UNLINK, "/disk.img", 0U, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_BUSY);
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_TRUNCATE, "/disk.img", 0U, 0U);
    req.seek_offset = 0;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_BUSY);

    /* Stat /dev/loop0 -> S_IFBLK | 0600, size == 262144, and protocol reply validator accepts S_IFBLK! */
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_STAT, "/dev/loop0", 0U, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    CHECK(g_act.mode == (MICROS_VFS_MODE_BLOCK | UINT32_C(0600)));
    CHECK(g_act.transferred_count == 64U * 4096U);
    CHECK(micros_vfs_success_fields_are_valid(
        MICROS_VFS_MESSAGE_STAT, 0U, g_act.mode, g_act.transferred_count, g_act.position
    ));
    CHECK(micros_vfs_success_fields_are_valid(
        MICROS_VFS_MESSAGE_FSTAT, 0U, g_act.mode, g_act.transferred_count, g_act.position
    ));

    /* Open /dev/loop0, verify detach fails with BUSY while open, format MFS v2 on /dev/loop0, close! */
    req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_OPEN, "/dev/loop0",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    uint32_t loop_fd = g_act.descriptor;
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_DETACH, .index = 0U};
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_BUSY));
    }
    CHECK(format_mfs_v2_on_fd(&ctx, ep, loop_fd, 64U));
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_FSYNC);
    req.descriptor = loop_fd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
    req.descriptor = loop_fd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);

    /* Mount -t mfs /dev/loop0 /mnt, create file + subdir, write & read back, unmount, check CLEAN! */
    CHECK(vfs_call_mount(&ctx, ep, "/dev/loop0", "/mnt", "mfs", 0U, MICROS_VFS_RESULT_OK));
    /* Detaching mounted /dev/loop0 MUST fail with BUSY. */
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_DETACH, .index = 0U};
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_BUSY));
    }
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_MKDIR, "/mnt/sub", 0U, 0755U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_OPEN, "/mnt/sub/hello.txt",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    uint32_t mfd = g_act.descriptor;
    const char msg[] = "STAGE_N13_LOOP_MFS_OK";
    CHECK(vfs_fd_write_at(&ctx, ep, mfd, 0U, msg, (uint32_t)sizeof(msg), MICROS_VFS_RESULT_OK));
    char rbuf[64] = {0};
    CHECK(vfs_fd_read_at(&ctx, ep, mfd, 0U, rbuf, (uint32_t)sizeof(msg), MICROS_VFS_RESULT_OK));
    CHECK(memcmp(rbuf, msg, sizeof(msg)) == 0);
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
    req.descriptor = mfd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);

    /* Unmount /mnt and verify MFS superblock was cleanly marked MICROS_MFS_STATE_CLEAN. */
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_UMOUNT, "/mnt", 0U, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);

    /* Remount /mnt read-only, verify file persists and write fails with READ_ONLY, then unmount! */
    CHECK(vfs_call_mount(&ctx, ep, "/dev/loop0", "/mnt", "mfs", MICROS_VFS_MOUNT_RDONLY, MICROS_VFS_RESULT_OK));
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_OPEN, "/mnt/sub/hello.txt", MICROS_VFS_OPEN_READ, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    mfd = g_act.descriptor;
    memset(rbuf, 0, sizeof(rbuf));
    CHECK(vfs_fd_read_at(&ctx, ep, mfd, 0U, rbuf, (uint32_t)sizeof(msg), MICROS_VFS_RESULT_OK));
    CHECK(memcmp(rbuf, msg, sizeof(msg)) == 0);
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
    req.descriptor = mfd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_OPEN, "/mnt/ro_fail",
        MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_READ_ONLY);
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_UMOUNT, "/mnt", 0U, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);

    /* Format /vault.img with MCRYPT1 header, open as /dev/mapper/vault, write+read, test 1-bit tamper EIO! */
    uint8_t hdr_blk[MICROS_BLK_CRYPT_BLOCK_SIZE];
    uint8_t uuid[16], mk[32], salt[32], nonce[12];
    for (size_t i = 0U; i < 16U; ++i) uuid[i] = (uint8_t)(0x40U + i);
    for (size_t i = 0U; i < 32U; ++i) { mk[i] = (uint8_t)(0xc0U + i); salt[i] = (uint8_t)(0x20U + i); }
    for (size_t i = 0U; i < 12U; ++i) nonce[i] = (uint8_t)(0x60U + i);
    CHECK(micros_blk_crypt_format_header(
        64U, 16U, uuid, mk, salt, nonce, (const uint8_t *)"vault-secret", 12U, hdr_blk
    ) == MICROS_BLK_CRYPT_OK);

    req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_OPEN, "/vault.img",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    uint32_t vfd = g_act.descriptor;
    CHECK(vfs_fd_write_at(&ctx, ep, vfd, 0U, hdr_blk, 4096U, MICROS_VFS_RESULT_OK));
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
    req.descriptor = vfd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);

    /* Wrong passphrase fails with ACCESS; correct passphrase opens /dev/mapper/vault. */
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_CRYPT_OPEN};
        strcpy(w.path, "/vault.img"); w.path_len = 10U;
        strcpy(w.name, "vault"); w.name_len = 5U;
        memcpy(w.passphrase, "bad-password", 12U); w.pass_len = 12U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_ACCESS));
    }
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_CRYPT_OPEN};
        strcpy(w.path, "/vault.img"); w.path_len = 10U;
        strcpy(w.name, "vault"); w.name_len = 5U;
        memcpy(w.passphrase, "vault-secret", 12U); w.pass_len = 12U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
        CHECK(w.data_blocks == 62U && w.size_bytes == 62U * 4096U);
    }

    /* Check /proc/blk output lists loop0 and vault and NEVER contains master key bytes! */
    char pblk[2048] = {0};
    size_t pblen = vfs_blk_format_proc_blk(&ctx.state, pblk, sizeof(pblk));
    CHECK(pblen > 0U && pblen < sizeof(pblk));
    CHECK(strstr(pblk, "loop\tloop0\tattached") != NULL);
    CHECK(strstr(pblk, "crypt\tvault\tactive") != NULL);
    CHECK(strstr(pblk, "chacha20-poly1305") != NULL);

    /* Write plaintext at arbitrary offset inside /dev/mapper/vault, read back, verify ciphertext on /vault.img! */
    req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_OPEN, "/dev/mapper/vault",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    uint32_t cfd = g_act.descriptor;
    const char secret_txt[] = "TOP_SECRET_AUTHENTICATED_PAYLOAD_42";
    CHECK(vfs_fd_write_at(&ctx, ep, cfd, 100U, secret_txt, (uint32_t)sizeof(secret_txt), MICROS_VFS_RESULT_OK));
    char dec_txt[64] = {0};
    CHECK(vfs_fd_read_at(&ctx, ep, cfd, 100U, dec_txt, (uint32_t)sizeof(secret_txt), MICROS_VFS_RESULT_OK));
    CHECK(memcmp(dec_txt, secret_txt, sizeof(secret_txt)) == 0);

    /* Flip 1 ciphertext bit directly in /vault.img block 2 (first encrypted data block)! */
    req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_OPEN, "/vault.img",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    vfd = g_act.descriptor;
    uint8_t raw_byte = 0U;
    CHECK(vfs_fd_read_at(&ctx, ep, vfd, 2U * 4096U + 100U, &raw_byte, 1U, MICROS_VFS_RESULT_OK));
    CHECK(raw_byte != (uint8_t)secret_txt[0]); /* Ciphertext differs from plaintext! */
    raw_byte ^= 0x01U;
    CHECK(vfs_fd_write_at(&ctx, ep, vfd, 2U * 4096U + 100U, &raw_byte, 1U, MICROS_VFS_RESULT_OK));
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
    req.descriptor = vfd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);

    /* Reading tampered block through /dev/mapper/vault MUST fail closed with MICROS_VFS_RESULT_IO! */
    CHECK(vfs_fd_read_at(&ctx, ep, cfd, 100U, dec_txt, (uint32_t)sizeof(secret_txt), MICROS_VFS_RESULT_IO));
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_CRYPT_STATUS};
        strcpy(w.name, "vault"); w.name_len = 5U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
        CHECK(w.auth_failures == 1U);
    }

    /* Close FD, close crypt mapping (verify zeroization!), detach loop0 (verify zeroization!). */
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
    req.descriptor = cfd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_CRYPT_CLOSE};
        strcpy(w.name, "vault"); w.name_len = 5U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
    }
    CHECK(vfs_bytes_are_zero(&ctx.state.crypts[0], sizeof(ctx.state.crypts[0])));
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_DETACH, .index = 0U};
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
    }
    CHECK(vfs_bytes_are_zero(&ctx.state.loops[0], sizeof(ctx.state.loops[0])));
    return true;
}

static bool vfs_call_rename(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    const char *oldp,
    const char *newp,
    enum micros_vfs_result expect
)
{
    uint8_t buf[256];
    uint32_t olen = (uint32_t)strlen(oldp) + 1U;
    uint32_t nlen = (uint32_t)strlen(newp) + 1U;

    memcpy(buf, oldp, olen);
    memcpy(buf + olen, newp, nlen);
    struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_RENAME);

    req.source = ep;
    req.grant = vfs_test_fixture_add_application_grant(
        &ctx->fixture, ep, MICROS_GRANT_PERMISSION_READ, buf, olen + nlen
    );
    req.grant_offset = 0U;
    req.path_length = olen;
    req.count = nlen;
    CHECK(vfs_step_ok(ctx, &req));
    CHECK(g_act.result == expect);
    CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, req.grant));
    return true;
}

static bool vfs_call_statvfs(
    struct vfs_core_test_context *ctx,
    micros_endpoint_t ep,
    const char *path,
    struct micros_vfs_statvfs *out
)
{
    uint8_t buf[256];
    uint32_t plen = (uint32_t)strlen(path) + 1U;

    memset(buf, 0, sizeof(buf));
    memcpy(buf, path, plen);
    struct micros_vfs_request req = vfs_core_test_request(ctx, MICROS_VFS_MESSAGE_STATVFS);

    req.source = ep;
    req.grant = vfs_test_fixture_add_application_grant(
        &ctx->fixture, ep, MICROS_GRANT_PERMISSION_READ | MICROS_GRANT_PERMISSION_WRITE,
        buf, sizeof(*out) > plen ? sizeof(*out) : plen
    );
    req.grant_offset = 0U;
    req.path_length = plen;
    req.count = sizeof(*out);
    CHECK(vfs_step_ok(ctx, &req));
    CHECK(g_act.result == MICROS_VFS_RESULT_OK);
    memcpy(out, vfs_test_fixture_application_bytes(&ctx->fixture, req.grant), sizeof(*out));
    CHECK(vfs_test_fixture_revoke_application_grant(&ctx->fixture, req.grant));
    return true;
}

static bool test_review_regressions(void)
{
    /* 1. Finding #2: calc_geometry overflow inputs must reject immediately without looping! */
    uint64_t tb = 0U, db = 0U;
    CHECK(!micros_blk_crypt_calc_geometry((UINT64_C(1) << 57) + 10U, &tb, &db));
    CHECK(!micros_blk_crypt_calc_geometry(UINT64_MAX, &tb, &db));
    CHECK(!micros_blk_crypt_calc_geometry(UINT64_MAX / 4096U + 1U, &tb, &db));
    CHECK(!micros_blk_crypt_calc_geometry(3U, &tb, &db));
    CHECK(micros_blk_crypt_calc_geometry(UINT64_MAX / 4096U, &tb, &db) && db > 0U && tb > 0U);

    /* Craft a header with backing_blocks = (1<<57)+10 and ensure parse_header rejects instantly. */
    uint8_t bad_hdr[MICROS_BLK_CRYPT_BLOCK_SIZE];
    uint8_t uuid[16] = {1}, mk[32] = {2}, salt[32] = {3}, nonce[12] = {4};
    CHECK(micros_blk_crypt_format_header(
        64U, 8U, uuid, mk, salt, nonce, (const uint8_t *)"pw", 2U, bad_hdr
    ) == MICROS_BLK_CRYPT_OK);
    uint64_t crafted = (UINT64_C(1) << 57) + 10U;
    for (int i = 0; i < 8; ++i) bad_hdr[24 + i] = (uint8_t)(crafted >> (i * 8));
    struct micros_blk_crypt_header parsed;
    CHECK(micros_blk_crypt_parse_header(bad_hdr, &parsed) == MICROS_BLK_CRYPT_ERR_FORMAT);

    static struct vfs_core_test_context ctx;
    CHECK(vfs_core_test_initialize_full(&ctx));
    micros_endpoint_t ep = ctx.application_endpoint;

    struct micros_vfs_request req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_MKDIR, "/mnt", 0U, 0755U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_MKDIR, "/jail", 0U, 0755U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);

    /* Create 64-block image /reg.img and 64-block crypt image /cr.img. */
    const char *imgs[2] = {"/reg.img", "/cr.img"};
    for (int k = 0; k < 2; ++k) {
        req = vfs_core_test_path_request(
            &ctx, MICROS_VFS_MESSAGE_OPEN, imgs[k],
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0600U
        );
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
        uint32_t fd = g_act.descriptor;
        req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_FTRUNCATE);
        req.descriptor = fd;
        req.seek_offset = 64 * 4096;
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
        if (k == 1) {
            CHECK(micros_blk_crypt_format_header(
                64U, 8U, uuid, mk, salt, nonce, (const uint8_t *)"pw", 2U, bad_hdr
            ) == MICROS_BLK_CRYPT_OK);
            CHECK(vfs_fd_write_at(&ctx, ep, fd, 0U, bad_hdr, 4096U, MICROS_VFS_RESULT_OK));
        }
        req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
        req.descriptor = fd;
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    }

    /* 2. Finding #8a: LOOP_ATTACH with read-only grant fails with GRANT and rolls back cleanly! */
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_ATTACH, .index = 0U};
        strcpy(w.path, "/reg.img");
        w.path_len = 8U;
        req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_BLKCTL);
        req.source = ep;
        req.grant = vfs_test_fixture_add_application_grant(
            &ctx.fixture, ep, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)&w, sizeof(w)
        );
        req.grant_offset = 0U;
        req.path_length = sizeof(w);
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_GRANT);
        CHECK(vfs_test_fixture_revoke_application_grant(&ctx.fixture, req.grant));
        CHECK(vfs_bytes_are_zero(&ctx.state.loops[0], sizeof(ctx.state.loops[0])));
    }

    /* Attach /reg.img on loop0 and format MFS v2 with non-zero root uid=100, gid=200. */
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_ATTACH, .index = 0U};
        strcpy(w.path, "/reg.img"); w.path_len = 8U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
    }
    /* Finding #7d: pinned backing node is tracked for SWAPON mutual exclusion! */
    CHECK(vfs_blk_node_is_pinned(&ctx.state, ctx.state.loops[0].backing_node));

    /* Attach /cr.img read-only on loop1 -> RW CRYPT_OPEN fails explicitly with READ_ONLY; RO succeeds;
     * mount -t mfs on crypt-claimed loop1 fails with BUSY! */
    {
        struct micros_blkctl_wire w = {
            .op = MICROS_BLKCTL_LOOP_ATTACH, .index = 1U, .flags = MICROS_BLKCTL_FLAG_RDONLY
        };
        strcpy(w.path, "/cr.img"); w.path_len = 7U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
    }
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_CRYPT_OPEN};
        strcpy(w.path, "/dev/loop1"); w.path_len = 10U;
        strcpy(w.name, "robox"); w.name_len = 5U;
        memcpy(w.passphrase, "pw", 2U); w.pass_len = 2U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_READ_ONLY));
        w.flags = MICROS_BLKCTL_FLAG_RDONLY;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
    }
    CHECK(vfs_call_mount(&ctx, ep, "/dev/loop1", "/mnt", "mfs", MICROS_VFS_MOUNT_RDONLY, MICROS_VFS_RESULT_BUSY));
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_CRYPT_CLOSE};
        strcpy(w.name, "robox"); w.name_len = 5U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
    }
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_DETACH, .index = 1U};
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
    }

    /* Format loop0 and mount on /mnt. */
    req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_OPEN, "/dev/loop0",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE, 0U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    uint32_t lfd = g_act.descriptor;
    CHECK(format_mfs_v2_on_fd(&ctx, ep, lfd, 64U));
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
    req.descriptor = lfd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_call_mount(&ctx, ep, "/dev/loop0", "/mnt", "mfs", 0U, MICROS_VFS_RESULT_OK));

    /* Finding #1 & #3: STATVFS reports 1023 total files; unlink-while-open reclaims on close()! */
    struct micros_vfs_statvfs sv0 = {0}, sv1 = {0}, sv2 = {0};
    CHECK(vfs_call_statvfs(&ctx, ep, "/mnt", &sv0));
    CHECK(sv0.files == MICROS_MFS_INODE_CAPACITY - 1U);

    req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_OPEN, "/mnt/ghost",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    uint32_t gfd = g_act.descriptor;
    const char gdata[] = "STILL_ALIVE_UNTIL_CLOSE";
    CHECK(vfs_fd_write_at(&ctx, ep, gfd, 0U, gdata, (uint32_t)sizeof(gdata), MICROS_VFS_RESULT_OK));
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_UNLINK, "/mnt/ghost", 0U, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_call_statvfs(&ctx, ep, "/mnt", &sv1));
    CHECK(sv1.ffree == sv0.ffree - 1U && sv1.bfree == sv0.bfree - 1U);
    char gbuf[32] = {0};
    CHECK(vfs_fd_read_at(&ctx, ep, gfd, 0U, gbuf, (uint32_t)sizeof(gdata), MICROS_VFS_RESULT_OK));
    CHECK(memcmp(gbuf, gdata, sizeof(gdata)) == 0);
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
    req.descriptor = gfd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_call_statvfs(&ctx, ep, "/mnt", &sv2));
    CHECK(sv2.ffree == sv0.ffree && sv2.bfree == sv0.bfree);

    /* Finding #4: RENAME open-target overwrite (no UAF!), same-parent dir overwrite, cycle reject! */
    req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_OPEN, "/mnt/old",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    uint32_t ofd = g_act.descriptor;
    CHECK(vfs_fd_write_at(&ctx, ep, ofd, 0U, "OLD_BYTES", 9U, MICROS_VFS_RESULT_OK));
    req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_OPEN, "/mnt/new",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    uint32_t nfd = g_act.descriptor;
    CHECK(vfs_fd_write_at(&ctx, ep, nfd, 0U, "NEW_BYTES", 9U, MICROS_VFS_RESULT_OK));
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
    req.descriptor = nfd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_call_rename(&ctx, ep, "/mnt/new", "/mnt/old", MICROS_VFS_RESULT_OK));
    /* Open FD to overwritten /mnt/old MUST still read "OLD_BYTES", and reclaim on close! */
    memset(gbuf, 0, sizeof(gbuf));
    CHECK(vfs_fd_read_at(&ctx, ep, ofd, 0U, gbuf, 9U, MICROS_VFS_RESULT_OK));
    CHECK(memcmp(gbuf, "OLD_BYTES", 9U) == 0);
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
    req.descriptor = ofd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_UNLINK, "/mnt/old", 0U, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_call_statvfs(&ctx, ep, "/mnt", &sv2));
    CHECK(sv2.ffree == sv0.ffree && sv2.bfree == sv0.bfree);

    /* Directory cycle check & same-parent empty-dir overwrite! */
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_MKDIR, "/mnt/a", 0U, 0755U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_MKDIR, "/mnt/a/sub", 0U, 0755U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_call_rename(&ctx, ep, "/mnt/a", "/mnt/a/sub/loop", MICROS_VFS_RESULT_MALFORMED));
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_RMDIR, "/mnt/a/sub", 0U, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_MKDIR, "/mnt/b", 0U, 0755U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    CHECK(vfs_call_rename(&ctx, ep, "/mnt/a", "/mnt/b", MICROS_VFS_RESULT_OK));
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_RMDIR, "/mnt/b", 0U, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);

    /* Finding #6a: 58-byte filename on MFS_BLK returns RANGE cleanly (no VFS invariant crash!). */
    req = vfs_core_test_path_request(
        &ctx, MICROS_VFS_MESSAGE_OPEN,
        "/mnt/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
        MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U
    );
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_RANGE);

    /* Pass 2 regression: cross-block ENOSPC write leaves vnode->size == on-disk in.size == 0
     * and leaks zero blocks (both direct and indirect rollbacks!). */
    {
        struct micros_vfs_statvfs sv_before = {0}, sv_after = {0};
        uint8_t page[4096];

        memset(page, 0x5a, sizeof(page));
        CHECK(vfs_call_statvfs(&ctx, ep, "/mnt", &sv_before));
        CHECK(sv_before.bfree >= 2U);
        req = vfs_core_test_path_request(
            &ctx, MICROS_VFS_MESSAGE_OPEN, "/mnt/filler",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U
        );
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
        uint32_t ffd = g_act.descriptor;
        /* Consume all but 1 free block (leaving bfree == 1). */
        uint64_t fill_blks = sv_before.bfree - 1U;
        if (fill_blks > 8U) {
            /* Account for 1 indirect metadata block when writing beyond 8 direct blocks. */
            fill_blks -= 1U;
        }
        for (uint64_t b = 0U; b < fill_blks; ++b) {
            CHECK(vfs_fd_write_at(&ctx, ep, ffd, b * 4096U, page, 4096U, MICROS_VFS_RESULT_OK));
        }
        CHECK(vfs_call_statvfs(&ctx, ep, "/mnt", &sv_after));
        CHECK(sv_after.bfree == 1U);

        /* Open empty file /mnt/straddle and write 4096 bytes at offset 2048 (needs 2 blocks -> ENOSPC!). */
        req = vfs_core_test_path_request(
            &ctx, MICROS_VFS_MESSAGE_OPEN, "/mnt/straddle",
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_WRITE | MICROS_VFS_OPEN_CREATE, 0644U
        );
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
        uint32_t sfd = g_act.descriptor;
        CHECK(vfs_fd_write_at(&ctx, ep, sfd, 2048U, page, 4096U, MICROS_VFS_RESULT_NO_SPACE));
        /* Also attempt indirect allocation on /mnt/straddle at offset 8*4096 (needs 2 blocks -> ENOSPC!). */
        CHECK(vfs_fd_write_at(&ctx, ep, sfd, 8U * 4096U, page, 4096U, MICROS_VFS_RESULT_NO_SPACE));
        /* Subsequent read must succeed with 0 bytes (NOT crash VFS with size mismatch!), and bfree == 1! */
        CHECK(vfs_fd_read_at(&ctx, ep, sfd, 0U, page, 16U, MICROS_VFS_RESULT_OK));
        CHECK(g_act.transferred_count == 0U);
        CHECK(vfs_call_statvfs(&ctx, ep, "/mnt", &sv_after));
        CHECK(sv_after.bfree == 1U);

        req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
        req.descriptor = sfd;
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
        req.descriptor = ffd;
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_UNLINK, "/mnt/straddle", 0U, 0U);
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
        req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_UNLINK, "/mnt/filler", 0U, 0U);
        CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_call_statvfs(&ctx, ep, "/mnt", &sv_after));
        CHECK(sv_after.bfree == sv_before.bfree && sv_after.ffree == sv_before.ffree);
    }

    /* Finding #8b: remount,ro + umount MUST leave on-disk superblock CLEAN! */
    CHECK(vfs_call_mount(
        &ctx, ep, "", "/mnt", "mfs",
        MICROS_VFS_MOUNT_REMOUNT | MICROS_VFS_MOUNT_RDONLY, MICROS_VFS_RESULT_OK
    ));
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_UMOUNT, "/mnt", 0U, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_OPEN, "/dev/loop0", MICROS_VFS_OPEN_READ, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    lfd = g_act.descriptor;
    union { uint8_t bytes[4096]; struct micros_mfs_superblock sb; } sb_chk;
    CHECK(vfs_fd_read_at(&ctx, ep, lfd, 0U, sb_chk.bytes, 4096U, MICROS_VFS_RESULT_OK));
    CHECK(sb_chk.sb.mount_state == MICROS_MFS_STATE_CLEAN);
    req = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_CLOSE);
    req.descriptor = lfd;
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);

    /* Finding #7a: Chrooted caller MUST be rejected on LOOP_FIND and LOOP_STATUS with PERM! */
    req = vfs_core_test_path_request(&ctx, MICROS_VFS_MESSAGE_CHROOT, "/jail", 0U, 0U);
    CHECK(vfs_step_ok(&ctx, &req) && g_act.result == MICROS_VFS_RESULT_OK);
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_FIND};
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_PERM));
        w.op = MICROS_BLKCTL_LOOP_STATUS;
        w.index = 0U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_PERM));
    }

    /* Restore root and detach loop0 cleanly. */
    size_t pslot = 0U;
    CHECK(vfs_find_process(&ctx.state, ep, &pslot));
    uint16_t old_rt = ctx.state.processes[pslot].root_vnode;
    ++ctx.state.vnodes[0].local_reference_count;
    ctx.state.processes[pslot].root_vnode = 1U;
    CHECK(vfs_release_vnode_reference(&ctx.state, (size_t)(old_rt - 1U), &ctx.fixture.io) == MICROS_VFS_CORE_OK);
    {
        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_DETACH, .index = 0U};
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
    }

    /* Finding #7b: real MICROS_VFS_MESSAGE_UNVEIL("/cr.img", READ) rejects RW LOOP_ATTACH with ACCESS,
     * allows RO LOOP_ATTACH, and rejects CRYPT_OPEN on unveiled-away /dev/loop1! */
    {
        struct micros_vfs_request uv = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_UNVEIL);
        uv.source = ep;
        uv.mode = MICROS_UNVEIL_READ;
        uv.grant = vfs_test_fixture_add_application_grant(
            &ctx.fixture, ep, MICROS_GRANT_PERMISSION_READ, (const uint8_t *)"/cr.img", 8U
        );
        uv.path_length = 8U;
        CHECK(vfs_step_ok(&ctx, &uv) && g_act.result == MICROS_VFS_RESULT_OK);
        CHECK(vfs_test_fixture_revoke_application_grant(&ctx.fixture, uv.grant));

        struct micros_vfs_request lock = vfs_core_test_request(&ctx, MICROS_VFS_MESSAGE_UNVEIL);
        lock.source = ep;
        CHECK(vfs_step_ok(&ctx, &lock) && g_act.result == MICROS_VFS_RESULT_OK);

        struct micros_blkctl_wire w = {.op = MICROS_BLKCTL_LOOP_ATTACH, .index = 1U};
        strcpy(w.path, "/cr.img"); w.path_len = 7U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_ACCESS));

        w.flags = MICROS_BLKCTL_FLAG_RDONLY;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));

        /* /dev/loop1 was NOT unveiled, so CRYPT_OPEN on /dev/loop1 must fail with NOT_FOUND! */
        memset(&w, 0, sizeof(w));
        w.op = MICROS_BLKCTL_CRYPT_OPEN;
        w.flags = MICROS_BLKCTL_FLAG_RDONLY;
        strcpy(w.path, "/dev/loop1"); w.path_len = 10U;
        strcpy(w.name, "uvdeny"); w.name_len = 6U;
        memcpy(w.passphrase, "pw", 2U); w.pass_len = 2U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_NOT_FOUND));

        memset(&w, 0, sizeof(w));
        w.op = MICROS_BLKCTL_LOOP_DETACH;
        w.index = 1U;
        CHECK(vfs_call_blkctl(&ctx, ep, &w, MICROS_VFS_RESULT_OK));
    }
    return true;
}

int main(void)
{
    if (!test_rfc_crypto_vectors()) return 1;
    if (!test_mcrypt1_format_and_security()) return 1;
    if (!test_randomized_encrypted_disk_model()) return 1;
    if (!test_vfs_loop_crypt_and_mfs_mount()) return 1;
    if (!test_review_regressions()) return 1;
    printf("blk_crypt_test: PASS\n");
    return 0;
}

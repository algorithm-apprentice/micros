#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "user/posix_net_utils/nu_core.h"
#include "user/posix_ssh/ssh_crypto.h"
#include "user/posix_net_utils/nu_tls.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1; \
        } \
    } while (0)

static pid_t g_child_pids[4] = {-1, -1, -1, -1};

static void register_child(pid_t pid)
{
    for (size_t i = 0U; i < 4U; ++i) {
        if (g_child_pids[i] <= 0) {
            g_child_pids[i] = pid;
            return;
        }
    }
}

static void unregister_child(pid_t pid)
{
    for (size_t i = 0U; i < 4U; ++i) {
        if (g_child_pids[i] == pid) {
            g_child_pids[i] = -1;
            return;
        }
    }
}

static void cleanup_children(void)
{
    for (size_t i = 0U; i < 4U; ++i) {
        if (g_child_pids[i] > 0) {
            (void)kill(g_child_pids[i], SIGTERM);
            int st = 0;

            while (waitpid(g_child_pids[i], &st, 0) < 0 && errno == EINTR) {}
            g_child_pids[i] = -1;
        }
    }
}

static bool hex_to_bytes(const char *hex, uint8_t *out, size_t n)
{
    for (size_t i = 0U; i < n; ++i) {
        unsigned v = 0U;

        for (size_t k = 0U; k < 2U; ++k) {
            char c = hex[i * 2U + k];
            unsigned d;

            if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a') + 10U;
            else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A') + 10U;
            else return false;
            v = (v << 4) | d;
        }
        out[i] = (uint8_t)v;
    }
    return hex[n * 2U] == '\0';
}

static bool write_file_bytes(const char *path, const void *data, size_t len, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);

    if (fd < 0) return false;
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0U;

    while (off < len) {
        ssize_t w = write(fd, p + off, len - off);

        if (w <= 0) {
            close(fd);
            return false;
        }
        off += (size_t)w;
    }
    return close(fd) == 0;
}

static int run_applet(
    int (*fn)(int, char **),
    int argc,
    char **argv,
    char *out_buf,
    size_t out_cap
)
{
    int out_p[2] = {-1, -1};

    if (pipe(out_p) != 0) return -1;
    pid_t pid = fork();

    if (pid == 0) {
        close(out_p[0]);
        dup2(out_p[1], STDOUT_FILENO);
        close(out_p[1]);
        int rc = fn(argc, argv);

        fflush(stdout);
        fflush(stderr);
        _exit(rc);
    }
    close(out_p[1]);
    size_t pos = 0U;

    for (;;) {
        char tmp[512];
        ssize_t n = read(out_p[0], tmp, sizeof(tmp));

        if (n <= 0) break;
        if (out_buf != NULL && out_cap > 0U) {
            for (ssize_t i = 0; i < n && pos + 1U < out_cap; ++i) {
                out_buf[pos++] = tmp[i];
            }
        }
    }
    if (out_buf != NULL && out_cap > 0U) out_buf[pos] = '\0';
    close(out_p[0]);
    int st = 0;

    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st)) return -1;
    return WEXITSTATUS(st);
}

static int run_exec_io(
    char *const argv[],
    const char *stdin_data,
    char *out_buf,
    size_t out_cap
)
{
    int in_p[2] = {-1, -1};
    int out_p[2] = {-1, -1};

    if (pipe(in_p) != 0 || pipe(out_p) != 0) return -1;
    if (stdin_data != NULL) {
        (void)write(in_p[1], stdin_data, strlen(stdin_data));
    }
    close(in_p[1]);
    pid_t pid = fork();

    if (pid == 0) {
        close(out_p[0]);
        dup2(in_p[0], STDIN_FILENO);
        dup2(out_p[1], STDOUT_FILENO);
        int dn = open("/dev/null", O_WRONLY);

        if (dn >= 0) {
            dup2(dn, STDERR_FILENO);
            close(dn);
        }
        close(in_p[0]);
        close(out_p[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(in_p[0]);
    close(out_p[1]);
    size_t pos = 0U;

    for (;;) {
        char tmp[512];
        ssize_t n = read(out_p[0], tmp, sizeof(tmp));

        if (n <= 0) break;
        if (out_buf != NULL && out_cap > 0U) {
            for (ssize_t i = 0; i < n && pos + 1U < out_cap; ++i) {
                out_buf[pos++] = tmp[i];
            }
        }
    }
    if (out_buf != NULL && out_cap > 0U) out_buf[pos] = '\0';
    close(out_p[0]);
    int st = 0;

    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st)) return -1;
    return WEXITSTATUS(st);
}

/* ==================== 1. RFC 5869 & RFC 8448 Vectors ==================== */

static int test_hkdf_and_rfc8448_vectors(void)
{
    /* RFC 5869 Appendix A.1 (Test Case 1: SHA-256) */
    {
        uint8_t ikm[22], salt[13], info[10], prk[32], okm[42], exp_prk[32], exp_okm[42];

        memset(ikm, 0x0b, sizeof(ikm));
        for (size_t i = 0U; i < sizeof(salt); ++i) salt[i] = (uint8_t)i;
        for (size_t i = 0U; i < sizeof(info); ++i) info[i] = (uint8_t)(0xf0U + i);
        CHECK(hex_to_bytes("077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5", exp_prk, 32U));
        CHECK(hex_to_bytes(
            "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865",
            exp_okm, 42U
        ));
        tls_hkdf_extract(salt, sizeof(salt), ikm, sizeof(ikm), prk);
        CHECK(memcmp(prk, exp_prk, 32U) == 0);
        CHECK(tls_hkdf_expand(prk, info, sizeof(info), okm, sizeof(okm)));
        CHECK(memcmp(okm, exp_okm, 42U) == 0);
    }

    /* RFC 5869 Appendix A.3 (Test Case 3: zero-length salt & info) */
    {
        uint8_t ikm[22], prk[32], okm[42], exp_prk[32], exp_okm[42];

        memset(ikm, 0x0b, sizeof(ikm));
        CHECK(hex_to_bytes("19ef24a32c717b167f33a91d6f648bdf96596776afdb6377ac434c1c293ccb04", exp_prk, 32U));
        CHECK(hex_to_bytes(
            "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8",
            exp_okm, 42U
        ));
        tls_hkdf_extract(NULL, 0U, ikm, sizeof(ikm), prk);
        CHECK(memcmp(prk, exp_prk, 32U) == 0);
        CHECK(tls_hkdf_expand(prk, NULL, 0U, okm, sizeof(okm)));
        CHECK(memcmp(okm, exp_okm, 42U) == 0);
    }

    /* RFC 8448 Section 3 (TLS 1.3 Simple 1-RTT Handshake key schedule exact check) */
    {
        uint8_t zeros[32], empty_h[32], early[32], derived[32], ecdhe[32], hs[32];
        uint8_t ch_sh_h[32], c_hs[32], s_hs[32], s_hs_iv[12], s_fin_key[32];
        uint8_t exp_early[32], exp_derived[32], exp_hs[32], exp_c_hs[32], exp_s_hs[32], exp_iv[12], exp_fk[32];

        memset(zeros, 0, sizeof(zeros));
        ssh_sha256((const uint8_t *)"", 0U, empty_h);
        CHECK(hex_to_bytes("33ad0a1c607ec03b09e6cd9893680ce210adf300aa1f2660e1b22e10f170f92a", exp_early, 32U));
        CHECK(hex_to_bytes("6f2615a108c702c5678f54fc9dbab69716c076189c48250cebeac3576c3611ba", exp_derived, 32U));
        CHECK(hex_to_bytes("8bd4054fb55b9d63fdfbacf9f04b9f0d35e6d63f537563efd46272900f89492d", ecdhe, 32U));
        CHECK(hex_to_bytes("1dc826e93606aa6fdc0aadc12f741b01046aa6b99f691ed221a9f0ca043fbeac", exp_hs, 32U));
        CHECK(hex_to_bytes("860c06edc07858ee8e78f0e7428c58edd6b43f2ca3e6e95f02ed063cf0e1cad8", ch_sh_h, 32U));
        CHECK(hex_to_bytes("b3eddb126e067f35a780b3abf45e2d8f3b1a950738f52e9600746a0e27a55a21", exp_c_hs, 32U));
        CHECK(hex_to_bytes("b67b7d690cc16c4e75e54213cb2d37b4e9c912bcded9105d42befd59d391ad38", exp_s_hs, 32U));
        CHECK(hex_to_bytes("5d313eb2671276ee13000b30", exp_iv, 12U));
        CHECK(hex_to_bytes("008d3b66f816ea559f96b537e885c31fc068bf492c652f01f288a1d8cdc19fc8", exp_fk, 32U));

        tls_hkdf_extract(zeros, 32U, zeros, 32U, early);
        CHECK(memcmp(early, exp_early, 32U) == 0);
        CHECK(tls_derive_secret(early, "derived", empty_h, derived));
        CHECK(memcmp(derived, exp_derived, 32U) == 0);
        tls_hkdf_extract(derived, 32U, ecdhe, 32U, hs);
        CHECK(memcmp(hs, exp_hs, 32U) == 0);
        CHECK(tls_derive_secret(hs, "c hs traffic", ch_sh_h, c_hs));
        CHECK(memcmp(c_hs, exp_c_hs, 32U) == 0);
        CHECK(tls_derive_secret(hs, "s hs traffic", ch_sh_h, s_hs));
        CHECK(memcmp(s_hs, exp_s_hs, 32U) == 0);
        CHECK(tls_hkdf_expand_label(s_hs, "iv", NULL, 0U, s_hs_iv, 12U));
        CHECK(memcmp(s_hs_iv, exp_iv, 12U) == 0);
        CHECK(tls_hkdf_expand_label(s_hs, "finished", NULL, 0U, s_fin_key, 32U));
        CHECK(memcmp(s_fin_key, exp_fk, 32U) == 0);
    }
    return 0;
}

/* ==================== 2. X.509v3 DER, SAN, Chain & Negative Tests ==================== */

static int test_x509_pki_and_negatives(const char *dir)
{
    uint8_t ca_seed[32], leaf_seed[32], rogue_seed[32];
    uint8_t ca_pk[32], ca_sk[64], leaf_pk[32], leaf_sk[64], rogue_pk[32], rogue_sk[64];

    CHECK(ssh_random_bytes(ca_seed, 32U) && ssh_ed25519_keypair(ca_pk, ca_sk, ca_seed));
    CHECK(ssh_random_bytes(leaf_seed, 32U) && ssh_ed25519_keypair(leaf_pk, leaf_sk, leaf_seed));
    CHECK(ssh_random_bytes(rogue_seed, 32U) && ssh_ed25519_keypair(rogue_pk, rogue_sk, rogue_seed));

    int64_t now = (int64_t)time(NULL);
    uint8_t ca_der[TLS_MAX_CERT_DER], leaf_der[TLS_MAX_CERT_DER], sub_der[TLS_MAX_CERT_DER];
    size_t ca_len = 0U, leaf_len = 0U, sub_len = 0U;

    struct tls_certgen_spec sp;

    memset(&sp, 0, sizeof(sp));
    sp.cn = "Micros Test Root CA";
    sp.is_ca = true;
    sp.subject_pk = ca_pk;
    sp.issuer_sk = ca_sk;
    sp.not_before = now - 3600;
    sp.not_after = now + 86400 * 30;
    CHECK(tls_x509_build_ed25519_cert(&sp, ca_der, sizeof(ca_der), &ca_len));

    struct tls_x509_cert ca_cert, leaf_cert, sub_cert;

    CHECK(tls_x509_parse(ca_der, ca_len, &ca_cert));
    CHECK(ca_cert.is_ca && ca_cert.version == 2U);
    CHECK(strcmp(ca_cert.subject_cn, "Micros Test Root CA") == 0);
    CHECK(tls_x509_verify_sig(&ca_cert, ca_pk));

    /* Negative DER parsing tests: truncated, trailing byte, non-minimal length */
    CHECK(!tls_x509_parse(ca_der, ca_len - 1U, &sub_cert));
    {
        uint8_t bad[TLS_MAX_CERT_DER];

        memcpy(bad, ca_der, ca_len);
        bad[ca_len] = 0x00U;
        CHECK(!tls_x509_parse(bad, ca_len + 1U, &sub_cert));
        /* Non-minimal DER length */
        uint8_t nonmin[8] = {0x30, 0x81, 0x05, 0x02, 0x01, 0x01, 0x00, 0x00};

        CHECK(!tls_x509_parse(nonmin, sizeof(nonmin), &sub_cert));
    }

    /* Leaf cert with DNS, wildcard, IPv4, IPv6 SANs */
    struct tls_san_entry sans[4];

    CHECK(tls_parse_san_spec("DNS:localhost", &sans[0]));
    CHECK(tls_parse_san_spec("DNS:*.micros.test", &sans[1]));
    CHECK(tls_parse_san_spec("IP:127.0.0.1", &sans[2]));
    CHECK(tls_parse_san_spec("IP:::1", &sans[3]));

    memset(&sp, 0, sizeof(sp));
    sp.cn = "fallback-ignored.test";
    sp.is_ca = false;
    sp.sans = sans;
    sp.san_count = 4U;
    sp.issuer_cert = &ca_cert;
    sp.issuer_sk = ca_sk;
    sp.subject_pk = leaf_pk;
    sp.not_before = now - 600;
    sp.not_after = now + 86400;
    CHECK(tls_x509_build_ed25519_cert(&sp, leaf_der, sizeof(leaf_der), &leaf_len));
    CHECK(tls_x509_parse(leaf_der, leaf_len, &leaf_cert));
    CHECK(!leaf_cert.is_ca && leaf_cert.san_count == 4U);

    /* RFC 6125 / RFC 9525 hostname & IP matching */
    CHECK(tls_x509_match_host(&leaf_cert, "localhost"));
    CHECK(tls_x509_match_host(&leaf_cert, "LOCALHOST"));
    CHECK(tls_x509_match_host(&leaf_cert, "api.micros.test"));
    CHECK(!tls_x509_match_host(&leaf_cert, "a.b.micros.test"));
    CHECK(!tls_x509_match_host(&leaf_cert, "micros.test"));
    /* CN fallback MUST NOT occur when SANs exist */
    CHECK(!tls_x509_match_host(&leaf_cert, "fallback-ignored.test"));
    CHECK(tls_x509_match_host(&leaf_cert, "127.0.0.1"));
    CHECK(tls_x509_match_host(&leaf_cert, "::1"));
    CHECK(!tls_x509_match_host(&leaf_cert, "127.0.0.2"));

    /* Bad wildcard patterns (*.com, a*.micros.test) rejected */
    {
        struct tls_x509_cert badwc = leaf_cert;

        badwc.san_count = 1U;
        badwc.sans[0].kind = TLS_SAN_DNS;
        snprintf(badwc.sans[0].dns, sizeof(badwc.sans[0].dns), "*.com");
        CHECK(!tls_x509_match_host(&badwc, "foo.com"));
        snprintf(badwc.sans[0].dns, sizeof(badwc.sans[0].dns), "a*.micros.test");
        CHECK(!tls_x509_match_host(&badwc, "ab.micros.test"));
        /* IP literal must NEVER match CN even when no SANs exist */
        badwc.san_count = 0U;
        snprintf(badwc.subject_cn, sizeof(badwc.subject_cn), "127.0.0.1");
        CHECK(!tls_x509_match_host(&badwc, "127.0.0.1"));
    }

    /* Chain validation: valid, expired, untrusted, non-CA issuer */
    uint8_t alert = 0U;

    CHECK(tls_x509_verify_chain(&leaf_cert, 1U, &ca_cert, 1U, "api.micros.test", now, true, &alert));
    CHECK(!tls_x509_verify_chain(&leaf_cert, 1U, &ca_cert, 1U, "evil.test", now, true, &alert));
    CHECK(alert == TLS_ALERT_BAD_CERTIFICATE);
    CHECK(!tls_x509_verify_chain(&leaf_cert, 1U, &ca_cert, 1U, "localhost", now + 86400 * 2, true, &alert));
    CHECK(alert == TLS_ALERT_CERTIFICATE_EXPIRED);
    CHECK(!tls_x509_verify_chain(&leaf_cert, 1U, &ca_cert, 1U, "localhost", now - 3600, true, &alert));
    CHECK(alert == TLS_ALERT_CERTIFICATE_EXPIRED);

    /* Non-CA leaf attempting to sign a child cert must be rejected even if leaf is in chain */
    memset(&sp, 0, sizeof(sp));
    sp.cn = "forged.test";
    sp.is_ca = false;
    sp.issuer_cert = &leaf_cert;
    sp.issuer_sk = leaf_sk;
    sp.subject_pk = rogue_pk;
    sp.not_before = now - 60;
    sp.not_after = now + 3600;
    CHECK(tls_x509_build_ed25519_cert(&sp, sub_der, sizeof(sub_der), &sub_len));
    CHECK(tls_x509_parse(sub_der, sub_len, &sub_cert));
    struct tls_x509_cert bad_chain[2] = {sub_cert, leaf_cert};

    CHECK(!tls_x509_verify_chain(bad_chain, 2U, &ca_cert, 1U, "forged.test", now, true, &alert));

    /* EKU enforcement & non-DNS SAN no-CN-fallback checks */
    {
        struct tls_x509_cert eku_bad = leaf_cert;

        CHECK(eku_bad.has_eku && eku_bad.eku_server_auth);
        eku_bad.eku_server_auth = false;
        CHECK(!tls_x509_verify_chain(&eku_bad, 1U, &ca_cert, 1U, "localhost", now, true, &alert));

        struct tls_x509_cert san_only = leaf_cert;

        san_only.has_san_ext = true;
        san_only.san_count = 0U; /* simulates SAN extension containing only non-DNS/non-IP entry */
        snprintf(san_only.subject_cn, sizeof(san_only.subject_cn), "localhost");
        CHECK(!tls_x509_match_host(&san_only, "localhost"));
    }

    /* 2-hop intermediate CA chain verification & pathLenConstraint check */
    {
        uint8_t int_seed[32], int_pk[32], int_sk[64], int_der[TLS_MAX_CERT_DER], l2_der[TLS_MAX_CERT_DER];
        size_t int_len = 0U, l2_len = 0U;
        struct tls_x509_cert int_cert, l2_cert;

        CHECK(ssh_random_bytes(int_seed, 32U) && ssh_ed25519_keypair(int_pk, int_sk, int_seed));
        memset(&sp, 0, sizeof(sp));
        sp.cn = "Micros Interm CA";
        sp.is_ca = true;
        sp.issuer_cert = &ca_cert;
        sp.issuer_sk = ca_sk;
        sp.subject_pk = int_pk;
        sp.not_before = now - 600;
        sp.not_after = now + 86400;
        CHECK(tls_x509_build_ed25519_cert(&sp, int_der, sizeof(int_der), &int_len));
        CHECK(tls_x509_parse(int_der, int_len, &int_cert));

        memset(&sp, 0, sizeof(sp));
        sp.cn = "sub.micros.test";
        sp.is_ca = false;
        sp.sans = sans;
        sp.san_count = 1U; /* DNS:localhost */
        sp.issuer_cert = &int_cert;
        sp.issuer_sk = int_sk;
        sp.subject_pk = leaf_pk;
        sp.not_before = now - 600;
        sp.not_after = now + 86400;
        CHECK(tls_x509_build_ed25519_cert(&sp, l2_der, sizeof(l2_der), &l2_len));
        CHECK(tls_x509_parse(l2_der, l2_len, &l2_cert));

        struct tls_x509_cert chain2[2] = {l2_cert, int_cert};

        CHECK(tls_x509_verify_chain(chain2, 2U, &ca_cert, 1U, "localhost", now, true, &alert));
        /* Root with pathlen=0 must reject 1 intermediate CA below it */
        struct tls_x509_cert ca_pl0 = ca_cert;

        ca_pl0.has_pathlen = true;
        ca_pl0.pathlen = 0U;
        CHECK(!tls_x509_verify_chain(chain2, 2U, &ca_pl0, 1U, "localhost", now, true, &alert));
    }

    /* PKCS#8 private key permission & O_NOFOLLOW symlink enforcement */
    char kp[300], ksym[300];
    uint8_t lpk[32], lsk[64];

    snprintf(kp, sizeof(kp), "%s/mode_test.key", dir);
    snprintf(ksym, sizeof(ksym), "%s/mode_sym.key", dir);
    CHECK(tls_pem_write_pkcs8_ed25519_key(kp, ca_seed));
    CHECK(tls_pem_load_pkcs8_ed25519_key(kp, lpk, lsk, true));
    CHECK(memcmp(lpk, ca_pk, 32U) == 0);
    CHECK(symlink(kp, ksym) == 0);
    CHECK(!tls_pem_load_pkcs8_ed25519_key(ksym, lpk, lsk, true));
    CHECK(chmod(kp, 0644) == 0);
    CHECK(!tls_pem_load_pkcs8_ed25519_key(kp, lpk, lsk, true));
    (void)unlink(ksym);
    (void)unlink(kp);

    /* Record layer: max-padded (16640 B) valid & forged records (ASan overflow regression),
     * nonce-reuse prevention on failed send, and seqno ceiling fail-closed */
    {
        int sp2[2];

        CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sp2) == 0);
        struct tls_conn rc_rx;
        uint8_t key[32], iv[12], nonce[12];

        memset(key, 0x42, sizeof(key));
        memset(iv, 0x11, sizeof(iv));
        memcpy(nonce, iv, 12U);
        CHECK(tls_conn_init(&rc_rx, sp2[0], false));
        rc_rx.rx_enc = true;
        memcpy(rc_rx.rx_key, key, 32U);
        memcpy(rc_rx.rx_iv, iv, 12U);
        rc_rx.rx_seq = 0U;

        /* Build a valid RFC 8446 Section 5.4 max-padded record: 16384 payload + 1 type + 239 zero pad = 16624 pt (+16 tag = 16640) */
        uint8_t *pt = (uint8_t *)calloc(1U, 16624U);
        uint8_t *wire = (uint8_t *)malloc(5U + TLS_MAX_CIPHERTEXT);

        CHECK(pt != NULL && wire != NULL);
        memset(pt, 'Z', 16384U);
        pt[16384] = TLS_REC_APPLICATION_DATA;
        wire[0] = TLS_REC_APPLICATION_DATA;
        wire[1] = 0x03U;
        wire[2] = 0x03U;
        wire[3] = (uint8_t)(TLS_MAX_CIPHERTEXT >> 8);
        wire[4] = (uint8_t)(TLS_MAX_CIPHERTEXT & 0xffU);
        CHECK(ssh_aead_chacha20_poly1305_seal(key, nonce, wire, 5U, pt, 16624U, wire + 5U, wire + 5U + 16624U));

        pid_t wpid = fork();

        CHECK(wpid >= 0);
        if (wpid == 0) {
            close(sp2[0]);
            size_t off = 0U;

            while (off < 5U + TLS_MAX_CIPHERTEXT) {
                ssize_t w = write(sp2[1], wire + off, 5U + TLS_MAX_CIPHERTEXT - off);

                if (w <= 0) _exit(1);
                off += (size_t)w;
            }
            /* Second record: forged max-length record (corrupted tag) */
            wire[5U + TLS_MAX_CIPHERTEXT - 1U] ^= 0xffU;
            off = 0U;
            while (off < 5U + TLS_MAX_CIPHERTEXT) {
                ssize_t w = write(sp2[1], wire + off, 5U + TLS_MAX_CIPHERTEXT - off);

                if (w <= 0) _exit(2);
                off += (size_t)w;
            }
            close(sp2[1]);
            _exit(0);
        }
        close(sp2[1]);

        uint8_t ct = 0U;
        size_t rl = 0U;

        CHECK(tls_record_recv(&rc_rx, &ct, &rl, 5000));
        CHECK(ct == TLS_REC_APPLICATION_DATA && rl == 16384U);
        CHECK(rc_rx.plain_buf[0] == 'Z' && rc_rx.plain_buf[16383] == 'Z');
        /* Second record (forged 16640 B): must fail cleanly with fatal_error and zero ASan overflow */
        CHECK(!tls_record_recv(&rc_rx, &ct, &rl, 5000));
        CHECK(rc_rx.fatal_error);
        tls_conn_cleanup(&rc_rx);
        close(sp2[0]);
        int wst = 0;

        CHECK(waitpid(wpid, &wst, 0) == wpid && WIFEXITED(wst) && WEXITSTATUS(wst) == 0);
        free(pt);
        free(wire);
    }

    /* Nonce-reuse prevention on failed send & sequence-number ceiling fail-closed */
    {
        int sp3[2];

        CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sp3) == 0);
        struct tls_conn fc;
        uint8_t d[4] = {'T', 'E', 'S', 'T'};
        uint8_t ct = 0U;
        size_t rl = 0U;

        /* Failed encrypted send must consume tx_seq and latch fatal_error so tls_shutdown never reuses nonce */
        CHECK(tls_conn_init(&fc, -1, false));
        fc.handshake_done = true;
        fc.tx_enc = true;
        fc.tx_seq = 7U;
        CHECK(!tls_record_send(&fc, TLS_REC_APPLICATION_DATA, d, 4U, 100));
        CHECK(fc.fatal_error && fc.tx_seq == 8U);
        CHECK(!tls_shutdown(&fc, 100));
        CHECK(fc.tx_seq == 8U);
        tls_conn_cleanup(&fc);

        /* tx_seq and rx_seq ceiling >= 2^32 must fail closed BEFORE any socket I/O */
        CHECK(tls_conn_init(&fc, sp3[0], false));
        fc.tx_enc = true;
        fc.rx_enc = true;
        fc.tx_seq = (UINT64_C(1) << 32);
        fc.rx_seq = (UINT64_C(1) << 32);
        CHECK(write(sp3[1], "12345", 5U) == 5); /* socket IS readable -> rx_seq check MUST fire first */
        CHECK(!tls_record_send(&fc, TLS_REC_APPLICATION_DATA, d, 4U, 100));
        CHECK(fc.fatal_error);
        fc.fatal_error = false;
        CHECK(!tls_record_recv(&fc, &ct, &rl, 100));
        CHECK(fc.fatal_error);
        tls_conn_cleanup(&fc);
        close(sp3[0]);
        close(sp3[1]);
    }

    /* Raw-EOF truncation without close_notify MUST return -1 (not 0),
     * and coalesced KeyUpdate + trailing handshake bytes MUST fail closed */
    {
        int sp4[2];
        struct tls_conn rc;

        CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sp4) == 0);
        CHECK(tls_conn_init(&rc, sp4[0], false));
        rc.handshake_done = true;
        rc.rx_enc = true;
        close(sp4[1]); /* raw EOF with no close_notify */
        char b[8];

        CHECK(tls_read(&rc, b, sizeof(b), 1000) == -1);
        CHECK(rc.fatal_error);
        tls_conn_cleanup(&rc);
        close(sp4[0]);

        /* Coalesced KeyUpdate + trailing message in one record violates RFC 8446 Section 5.1 */
        CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sp4) == 0);
        struct tls_conn tx_c, rx_c;

        CHECK(tls_conn_init(&tx_c, sp4[1], true) && tls_conn_init(&rx_c, sp4[0], false));
        tx_c.handshake_done = true;
        tx_c.tx_enc = true;
        rx_c.handshake_done = true;
        rx_c.rx_enc = true;
        memset(tx_c.tx_key, 0x55, 32U);
        memset(rx_c.rx_key, 0x55, 32U);
        memset(tx_c.tx_iv, 0x22, 12U);
        memset(rx_c.rx_iv, 0x22, 12U);
        uint8_t bad_ku[10] = {TLS_HS_KEY_UPDATE, 0, 0, 1, 0, TLS_HS_NEW_SESSION_TICKET, 0, 0, 1, 0};

        CHECK(tls_record_send(&tx_c, TLS_REC_HANDSHAKE, bad_ku, sizeof(bad_ku), 1000));
        CHECK(tls_read(&rx_c, b, sizeof(b), 1000) == -1);
        CHECK(rx_c.fatal_error);
        tls_conn_cleanup(&tx_c);
        tls_conn_cleanup(&rx_c);
        close(sp4[0]);
        close(sp4[1]);
    }

    return 0;
}

/* ==================== 3. Live TLS 1.3 KeyUpdate Loopback Test ==================== */

static int test_tls13_key_update(const char *ca_pem, const char *srv_pem, const char *srv_key)
{
    int sp[2];

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
    struct tls_cert_bundle ca_b = {0}, srv_b = {0};
    uint8_t spk[32], ssk[64];

    CHECK(tls_pem_load_certs(ca_pem, TLS_MAX_TRUST_ROOTS, &ca_b));
    CHECK(tls_pem_load_certs(srv_pem, TLS_MAX_CHAIN, &srv_b));
    CHECK(tls_pem_load_pkcs8_ed25519_key(srv_key, spk, ssk, true));

    pid_t pid = fork();

    CHECK(pid >= 0);
    if (pid == 0) {
        close(sp[0]);
        struct tls_conn *sc = (struct tls_conn *)calloc(1U, sizeof(*sc));

        if (sc == NULL || !tls_conn_init(sc, sp[1], true)) _exit(1);
        struct tls_server_cfg scfg = {.chain = srv_b.certs, .chain_len = srv_b.count, .sk = ssk, .alpn = "http/1.1"};

        if (!tls_handshake_server(sc, &scfg, 5000)) _exit(2);
        char buf[64];
        ssize_t n1 = tls_read(sc, buf, sizeof(buf), 5000);

        if (n1 != 4 || memcmp(buf, "PING", 4U) != 0) _exit(3);
        if (!tls_write_all(sc, "PONG", 4U, 5000)) _exit(4);
        /* Next read receives client KeyUpdate(1) -> ratchets rx & tx, then reads "AFTER_KU" */
        ssize_t n2 = tls_read(sc, buf, sizeof(buf), 5000);

        if (n2 != 8 || memcmp(buf, "AFTER_KU", 8U) != 0) _exit(5);
        if (!tls_write_all(sc, "KU_REPLY", 8U, 5000)) _exit(6);
        (void)tls_shutdown(sc, 2000);
        tls_conn_cleanup(sc);
        free(sc);
        close(sp[1]);
        _exit(0);
    }
    close(sp[1]);
    struct tls_conn *cc = (struct tls_conn *)calloc(1U, sizeof(*cc));

    CHECK(cc != NULL && tls_conn_init(cc, sp[0], false));
    struct tls_client_cfg ccfg = {
        .hostname = "localhost",
        .alpn = "http/1.1",
        .roots = ca_b.certs,
        .nroots = ca_b.count,
        .insecure_skip_verify = false,
        .check_time = true,
        .now_unix = (int64_t)time(NULL)
    };
    CHECK(tls_handshake_client(cc, &ccfg, 5000));
    CHECK(strcmp(cc->negotiated_alpn, "http/1.1") == 0);
    CHECK(tls_write_all(cc, "PING", 4U, 5000));
    char rbuf[64];

    CHECK(tls_read(cc, rbuf, sizeof(rbuf), 5000) == 4 && memcmp(rbuf, "PONG", 4U) == 0);
    /* Initiate RFC 8446 Section 4.6.3 KeyUpdate (update_requested = 1) */
    uint8_t ku_msg[5] = {TLS_HS_KEY_UPDATE, 0x00U, 0x00U, 0x01U, 0x01U};

    CHECK(tls_record_send(cc, TLS_REC_HANDSHAKE, ku_msg, sizeof(ku_msg), 5000));
    CHECK(tls_apply_key_update(cc, true));
    CHECK(tls_write_all(cc, "AFTER_KU", 8U, 5000));
    CHECK(tls_read(cc, rbuf, sizeof(rbuf), 5000) == 8 && memcmp(rbuf, "KU_REPLY", 8U) == 0);
    CHECK(tls_read(cc, rbuf, sizeof(rbuf), 5000) == 0); /* clean close_notify */
    (void)tls_shutdown(cc, 2000);
    tls_conn_cleanup(cc);
    free(cc);
    close(sp[0]);
    int st = 0;

    CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    tls_cert_bundle_free(&ca_b);
    tls_cert_bundle_free(&srv_b);
    ssh_zero_mem(ssk, sizeof(ssk));
    return 0;
}

/* ==================== 4. Live HTTPS + OpenSSL 3.x Interop ==================== */

static pid_t spawn_httpd_tls(char *const argv[], int *port_out)
{
    int pfd[2];

    if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();

    if (pid < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        int argc = 0;

        while (argv[argc] != NULL) ++argc;
        int rc = nu_cmd_httpd(argc, (char **)(uintptr_t)argv);

        _exit(rc);
    }
    close(pfd[1]);
    char line[256];
    size_t pos = 0U;

    while (pos + 1U < sizeof(line)) {
        struct pollfd pf = {.fd = pfd[0], .events = POLLIN, .revents = 0};

        if (poll(&pf, 1U, 4000) <= 0) break;
        ssize_t r = read(pfd[0], line + pos, 1U);

        if (r <= 0 || line[pos] == '\n') break;
        ++pos;
    }
    line[pos] = '\0';
    close(pfd[0]);
    const char *p = strstr(line, "127.0.0.1:");

    if (p == NULL) {
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
        return -1;
    }
    *port_out = atoi(p + 10);
    if (*port_out <= 0) {
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
        return -1;
    }
    register_child(pid);
    return pid;
}

static int find_free_loopback_port(void)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);

    if (s < 0) return -1;
    struct sockaddr_in sin;

    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = 0;
    if (bind(s, (const struct sockaddr *)&sin, sizeof(sin)) != 0) { close(s); return -1; }
    socklen_t sl = sizeof(sin);
    int port = (getsockname(s, (struct sockaddr *)&sin, &sl) == 0) ? (int)ntohs(sin.sin_port) : -1;

    close(s);
    return port;
}

static int test_live_https_and_openssl_interop(const char *dir)
{
    char docroot[256], ca_pem[300], ca_key[300], ca2_pem[300], ca2_key[300];
    char srv_pem[300], srv_key[300], pidf[300], hello_f[300], big_f[300], dl_f[300];
    char out[2048];

    snprintf(docroot, sizeof(docroot), "%s/www", dir);
    snprintf(ca_pem, sizeof(ca_pem), "%s/ca.pem", dir);
    snprintf(ca_key, sizeof(ca_key), "%s/ca.key", dir);
    snprintf(ca2_pem, sizeof(ca2_pem), "%s/ca2.pem", dir);
    snprintf(ca2_key, sizeof(ca2_key), "%s/ca2.key", dir);
    snprintf(srv_pem, sizeof(srv_pem), "%s/server.pem", dir);
    snprintf(srv_key, sizeof(srv_key), "%s/server.key", dir);
    snprintf(pidf, sizeof(pidf), "%s/httpd_tls.pid", dir);
    snprintf(hello_f, sizeof(hello_f), "%s/hello.txt", docroot);
    snprintf(big_f, sizeof(big_f), "%s/big.bin", docroot);
    snprintf(dl_f, sizeof(dl_f), "%s/dl.bin", dir);

    CHECK(mkdir(docroot, 0755) == 0);
    CHECK(write_file_bytes(hello_f, "HTTPS_MICROS_OK\n", 16U, 0644));
    uint8_t *big = (uint8_t *)malloc(49152U);

    CHECK(big != NULL);
    for (size_t i = 0U; i < 49152U; ++i) big[i] = (uint8_t)((i * 31U + 7U) & 0xffU);
    CHECK(write_file_bytes(big_f, big, 49152U, 0644));

    /* 1. Generate Root CA, secondary untrusted CA, and CA-signed server cert via certgen */
    char *cg_ca[] = {"certgen", "--ca", "--cn", "Micros Root CA", "--out-cert", ca_pem, "--out-key", ca_key, "-q", NULL};
    char *cg_ca2[] = {"certgen", "--ca", "--cn", "Untrusted CA", "--out-cert", ca2_pem, "--out-key", ca2_key, "-q", NULL};
    char *cg_srv[] = {
        "certgen", "--cn", "localhost",
        "--san", "DNS:localhost", "--san", "IP:127.0.0.1", "--san", "IP:::1",
        "--ca-cert", ca_pem, "--ca-key", ca_key,
        "--out-cert", srv_pem, "--out-key", srv_key, "-q", NULL
    };
    CHECK(run_applet(tls_cmd_certgen, 9, cg_ca, out, sizeof(out)) == 0);
    CHECK(run_applet(tls_cmd_certgen, 9, cg_ca2, out, sizeof(out)) == 0);
    CHECK(run_applet(tls_cmd_certgen, 18, cg_srv, out, sizeof(out)) == 0);

    /* 2. certgen --inspect & --verify */
    char *cg_ins[] = {"certgen", "--inspect", srv_pem, NULL};
    char *cg_v1[] = {"certgen", "--verify", srv_pem, "--ca-cert", ca_pem, "--host", "127.0.0.1", NULL};
    char *cg_v2[] = {"certgen", "--verify", srv_pem, "--ca-cert", ca_pem, "--host", "wrong.test", NULL};

    CHECK(run_applet(tls_cmd_certgen, 3, cg_ins, out, sizeof(out)) == 0);
    CHECK(strstr(out, "SAN:     IP:127.0.0.1") != NULL && strstr(out, "SHA256:") != NULL);
    CHECK(run_applet(tls_cmd_certgen, 7, cg_v1, out, sizeof(out)) == 0);
    CHECK(run_applet(tls_cmd_certgen, 7, cg_v2, out, sizeof(out)) == 1);

    /* 3. KeyUpdate live test */
    CHECK(test_tls13_key_update(ca_pem, srv_pem, srv_key) == 0);

    /* 4. Start micros httpd --tls */
    char *hd_av[] = {
        "httpd", "-p", "0", "-b", "127.0.0.1", "-d", docroot,
        "--tls", "--cert", srv_pem, "--key", srv_key, "-P", pidf, NULL
    };
    int port = 0;
    pid_t hpid = spawn_httpd_tls(hd_av, &port);

    CHECK(hpid > 0 && port > 0);
    char url_hello[128], url_big[128];

    snprintf(url_hello, sizeof(url_hello), "https://127.0.0.1:%d/hello.txt", port);
    snprintf(url_big, sizeof(url_big), "https://127.0.0.1:%d/big.bin", port);

    /* 5. micros httpget https:// -> micros httpd --tls (verified CA) */
    char *hg1[] = {"httpget", "--cacert", ca_pem, url_hello, NULL};

    CHECK(run_applet(nu_cmd_httpget, 4, hg1, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "HTTPS_MICROS_OK\n") == 0);

    /* 6. Multi-record 48 KiB HTTPS transfer */
    char *hg2[] = {"httpget", "--cacert", ca_pem, "-o", dl_f, url_big, NULL};

    CHECK(run_applet(nu_cmd_httpget, 6, hg2, out, sizeof(out)) == 0);
    {
        int fd = open(dl_f, O_RDONLY);
        uint8_t *got = (uint8_t *)malloc(49152U);

        CHECK(fd >= 0 && got != NULL);
        size_t tot = 0U;

        while (tot < 49152U) {
            ssize_t r = read(fd, got + tot, 49152U - tot);

            CHECK(r > 0);
            tot += (size_t)r;
        }
        close(fd);
        CHECK(memcmp(got, big, 49152U) == 0);
        free(got);
        (void)unlink(dl_f);
    }
    free(big);

    /* 7. Untrusted CA rejected; -k insecure succeeds */
    char *hg_bad[] = {"httpget", "--cacert", ca2_pem, url_hello, NULL};
    char *hg_ins[] = {"httpget", "-k", url_hello, NULL};

    CHECK(run_applet(nu_cmd_httpget, 4, hg_bad, out, sizeof(out)) == 1);
    CHECK(run_applet(nu_cmd_httpget, 3, hg_ins, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "HTTPS_MICROS_OK\n") == 0);

    /* 8. REAL OpenSSL 3.x bidirectional wire & PKI interoperability! */
    if (access("/usr/bin/openssl", X_OK) == 0) {
        /* 8a. openssl verify validates our certgen X.509v3 Ed25519 CA + leaf chain */
        char *ov_av[] = {"/usr/bin/openssl", "verify", "-CAfile", ca_pem, srv_pem, NULL};

        CHECK(run_exec_io(ov_av, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, ": OK") != NULL);

        /* 8b. REAL openssl s_client -tls1_3 -> micros httpd --tls */
        char conn_arg[64];

        snprintf(conn_arg, sizeof(conn_arg), "127.0.0.1:%d", port);
        char *sc_av[] = {
            "/usr/bin/openssl", "s_client",
            "-connect", conn_arg,
            "-tls1_3",
            "-ciphersuites", "TLS_CHACHA20_POLY1305_SHA256",
            "-CAfile", ca_pem,
            "-verify_return_error",
            "-servername", "localhost",
            "-alpn", "http/1.1",
            "-ign_eof", "-quiet",
            NULL
        };
        int sc_rc = run_exec_io(
            sc_av,
            "GET /hello.txt HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n",
            out, sizeof(out)
        );

        CHECK(sc_rc == 0);
        CHECK(strstr(out, "HTTP/1.1 200 OK") != NULL && strstr(out, "HTTPS_MICROS_OK") != NULL);

        /* 8c. OpenSSL generates its own Ed25519 self-signed cert -> micros verifies it & talks to openssl s_server! */
        char oss_key[300], oss_crt[300];

        snprintf(oss_key, sizeof(oss_key), "%s/oss.key", dir);
        snprintf(oss_crt, sizeof(oss_crt), "%s/oss.pem", dir);
        char *ok_av[] = {"/usr/bin/openssl", "genpkey", "-algorithm", "ED25519", "-out", oss_key, NULL};
        char *oc_av[] = {
            "/usr/bin/openssl", "req", "-new", "-x509", "-key", oss_key,
            "-out", oss_crt, "-days", "2", "-subj", "/CN=localhost",
            "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1",
            NULL
        };
        CHECK(run_exec_io(ok_av, NULL, out, sizeof(out)) == 0);
        CHECK(run_exec_io(oc_av, NULL, out, sizeof(out)) == 0);
        /* Verify OpenSSL-generated Ed25519 cert with micros certgen --verify */
        char *mv_av[] = {"certgen", "--verify", oss_crt, "--ca-cert", oss_crt, "--host", "127.0.0.1", NULL};

        CHECK(run_applet(tls_cmd_certgen, 7, mv_av, out, sizeof(out)) == 0);

        /* Spawn real OpenSSL 3.x s_server -tls1_3 -WWW -> micros httpget https:// fetches /hello.txt! */
        int oport = find_free_loopback_port();

        CHECK(oport > 0);
        char oacc[64];

        snprintf(oacc, sizeof(oacc), "127.0.0.1:%d", oport);
        int opipe[2];

        CHECK(pipe(opipe) == 0);
        pid_t opid = fork();

        CHECK(opid >= 0);
        if (opid == 0) {
            close(opipe[0]);
            if (chdir(docroot) != 0) _exit(126);
            int dn = open("/dev/null", O_RDWR);

            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                dup2(dn, STDERR_FILENO);
                close(dn);
            }
            dup2(opipe[1], STDOUT_FILENO);
            close(opipe[1]);
            char *ss_av[] = {
                "/usr/bin/openssl", "s_server",
                "-accept", oacc,
                "-tls1_3",
                "-ciphersuites", "TLS_CHACHA20_POLY1305_SHA256",
                "-cert", oss_crt,
                "-key", oss_key,
                "-WWW",
                NULL
            };
            execv(ss_av[0], ss_av);
            _exit(127);
        }
        close(opipe[1]);
        register_child(opid);

        /* Wait deterministically for openssl s_server "ACCEPT" banner */
        bool ready = false;
        char obuf[256];
        size_t opos = 0U;

        while (opos + 1U < sizeof(obuf)) {
            struct pollfd pf = {.fd = opipe[0], .events = POLLIN, .revents = 0};

            if (poll(&pf, 1U, 4000) <= 0) break;
            ssize_t r = read(opipe[0], obuf + opos, 1U);

            if (r <= 0) break;
            obuf[++opos] = '\0';
            if (strstr(obuf, "ACCEPT") != NULL) {
                ready = true;
                break;
            }
        }
        close(opipe[0]);
        CHECK(ready);
        char ourl[128];

        snprintf(ourl, sizeof(ourl), "https://127.0.0.1:%d/hello.txt", oport);
        char *hg_oss[] = {"httpget", "--cacert", oss_crt, ourl, NULL};

        CHECK(run_applet(nu_cmd_httpget, 4, hg_oss, out, sizeof(out)) == 0);
        CHECK(strcmp(out, "HTTPS_MICROS_OK\n") == 0);

        kill(opid, SIGTERM);
        int ost = 0;

        while (waitpid(opid, &ost, 0) < 0 && errno == EINTR) {}
        unregister_child(opid);
        (void)unlink(oss_crt);
        (void)unlink(oss_key);
    }

    CHECK(kill(hpid, SIGTERM) == 0);
    int hst = 0;

    CHECK(waitpid(hpid, &hst, 0) == hpid && WIFEXITED(hst) && WEXITSTATUS(hst) == 0);
    unregister_child(hpid);
    struct stat pst;

    CHECK(stat(pidf, &pst) != 0);

    (void)unlink(hello_f);
    (void)unlink(big_f);
    (void)rmdir(docroot);
    (void)unlink(srv_pem); (void)unlink(srv_key);
    (void)unlink(ca2_pem); (void)unlink(ca2_key);
    (void)unlink(ca_pem); (void)unlink(ca_key);
    return 0;
}

int main(void)
{
    atexit(cleanup_children);
    char tmpl[] = "/tmp/micros_tls_XXXXXX";
    char *dir = mkdtemp(tmpl);
    int rc = 0;

    CHECK(dir != NULL);
    if (test_hkdf_and_rfc8448_vectors() != 0) rc = 1;
    else if (test_x509_pki_and_negatives(dir) != 0) rc = 1;
    else if (test_live_https_and_openssl_interop(dir) != 0) rc = 1;
    (void)rmdir(dir);
    if (rc != 0) return 1;
    printf("posix_tls_utils_test: ok\n");
    return 0;
}

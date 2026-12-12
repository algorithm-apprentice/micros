#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "user/posix_ssh/ssh_crypto.h"
#include "user/posix_ssh/ssh_proto.h"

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
#include <unistd.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1; \
        } \
    } while (0)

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

static bool write_text(const char *path, const char *text, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);

    if (fd < 0) return false;
    size_t l = strlen(text);
    bool ok = (write(fd, text, l) == (ssize_t)l);

    if (close(fd) != 0) ok = false;
    return ok;
}

static int run_applet(
    int (*fn)(int, char **),
    int argc,
    char **argv,
    const char *stdin_data,
    char *out_buf,
    size_t out_cap
)
{
    int in_p[2] = {-1, -1};
    int out_p[2] = {-1, -1};
    int saved_in = dup(STDIN_FILENO);
    int saved_out = dup(STDOUT_FILENO);

    if (saved_in < 0 || saved_out < 0 || pipe(in_p) != 0 || pipe(out_p) != 0) {
        if (saved_in >= 0) close(saved_in);
        if (saved_out >= 0) close(saved_out);
        if (in_p[0] >= 0) { close(in_p[0]); close(in_p[1]); }
        if (out_p[0] >= 0) { close(out_p[0]); close(out_p[1]); }
        return -1;
    }
    if (stdin_data != NULL) {
        (void)write(in_p[1], stdin_data, strlen(stdin_data));
    }
    close(in_p[1]);

    pid_t pid = fork();

    if (pid == 0) {
        close(saved_in);
        close(saved_out);
        close(out_p[0]);
        dup2(in_p[0], STDIN_FILENO);
        dup2(out_p[1], STDOUT_FILENO);
        close(in_p[0]);
        close(out_p[1]);
        int rc = fn(argc, argv);

        fflush(stdout);
        fflush(stderr);
        _exit(rc);
    }
    close(in_p[0]);
    close(out_p[1]);
    size_t pos = 0U;

    for (;;) {
        char tmp[256];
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
    close(saved_in);
    close(saved_out);
    int st = 0;

    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st)) return -1;
    return WEXITSTATUS(st);
}

static int run_exec_capture(char *const argv[], char *out_buf, size_t out_cap)
{
    int p[2];

    if (pipe(p) != 0) return -1;
    pid_t pid = fork();

    if (pid == 0) {
        close(p[0]);
        dup2(p[1], STDOUT_FILENO);
        close(p[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(p[1]);
    size_t pos = 0U;

    for (;;) {
        char tmp[256];
        ssize_t n = read(p[0], tmp, sizeof(tmp));

        if (n <= 0) break;
        if (out_buf != NULL && out_cap > 0U) {
            for (ssize_t i = 0; i < n && pos + 1U < out_cap; ++i) {
                out_buf[pos++] = tmp[i];
            }
        }
    }
    if (out_buf != NULL && out_cap > 0U) out_buf[pos] = '\0';
    close(p[0]);
    int st = 0;

    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st)) return -1;
    return WEXITSTATUS(st);
}

static int test_rfc_crypto_vectors(void)
{
    /* 1. SHA-256 ("abc") */
    uint8_t d256[32], exp256[32];

    ssh_sha256((const uint8_t *)"abc", 3U, d256);
    CHECK(hex_to_bytes("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", exp256, 32U));
    CHECK(memcmp(d256, exp256, 32U) == 0);

    /* 2. SHA-512 ("abc" and 112-byte NIST multi-block vector) */
    uint8_t d512[64], exp512[64];

    ssh_sha512((const uint8_t *)"abc", 3U, d512);
    CHECK(hex_to_bytes(
        "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
        "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
        exp512, 64U
    ));
    CHECK(memcmp(d512, exp512, 64U) == 0);

    const char *m112 =
        "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
        "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    ssh_sha512((const uint8_t *)m112, strlen(m112), d512);
    CHECK(hex_to_bytes(
        "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
        "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909",
        exp512, 64U
    ));
    CHECK(memcmp(d512, exp512, 64U) == 0);

    /* 3. RFC 8439 Section 2.5.2 Poly1305 test vector */
    uint8_t pkey[32], ptag[16], exptag[16];
    const char *pmsg = "Cryptographic Forum Research Group";

    CHECK(hex_to_bytes("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b", pkey, 32U));
    CHECK(hex_to_bytes("a8061dc1305136c6c22b8baf0c0127a9", exptag, 16U));
    ssh_poly1305_mac(pkey, (const uint8_t *)pmsg, strlen(pmsg), ptag);
    CHECK(memcmp(ptag, exptag, 16U) == 0);

    /* 4. RFC 8439 Section 2.8.2 AEAD_CHACHA20_POLY1305 */
    uint8_t akey[32], anonce[12], aaad[12], expct[114], expatag[16], gotct[114], gotpt[114], gottag[16];
    const char *apt =
        "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";

    CHECK(strlen(apt) == 114U);
    CHECK(hex_to_bytes("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f", akey, 32U));
    CHECK(hex_to_bytes("070000004041424344454647", anonce, 12U));
    CHECK(hex_to_bytes("50515253c0c1c2c3c4c5c6c7", aaad, 12U));
    CHECK(hex_to_bytes(
        "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6"
        "3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36"
        "92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
        "3ff4def08e4b7a9de576d26586cec64b6116",
        expct, 114U
    ));
    CHECK(hex_to_bytes("1ae10b594f09e26a7e902ecbd0600691", expatag, 16U));
    CHECK(ssh_aead_chacha20_poly1305_seal(akey, anonce, aaad, 12U, (const uint8_t *)apt, 114U, gotct, gottag));
    CHECK(memcmp(gotct, expct, 114U) == 0 && memcmp(gottag, expatag, 16U) == 0);
    CHECK(ssh_aead_chacha20_poly1305_open(akey, anonce, aaad, 12U, gotct, 114U, gottag, gotpt));
    CHECK(memcmp(gotpt, apt, 114U) == 0);
    gottag[0] ^= 1U;
    CHECK(!ssh_aead_chacha20_poly1305_open(akey, anonce, aaad, 12U, gotct, 114U, gottag, gotpt));

    /* 5. OpenSSH chacha20-poly1305@openssh.com packet encrypt/decrypt + tamper detection */
    uint8_t okey[64];

    for (size_t i = 0U; i < 64U; ++i) okey[i] = (uint8_t)(0x30U + i);
    uint8_t plain_pkt[20] = {0, 0, 0, 16, 4, 'H', 'E', 'L', 'L', 'O', '!', 'S', 'S', 'H', '2', '!', 1, 2, 3, 4};
    uint8_t wire[36], dec[16];

    ssh_openssh_chacha_encrypt_packet(okey, 7U, plain_pkt, 20U, wire);
    CHECK(ssh_openssh_chacha_decrypt_length(okey, 7U, wire) == 16U);
    CHECK(ssh_openssh_chacha_decrypt_packet(okey, 7U, wire, 20U, wire + 20U, dec));
    CHECK(memcmp(dec, plain_pkt + 4U, 16U) == 0);
    /* Wrong seqno or 1-bit flip must fail MAC */
    CHECK(!ssh_openssh_chacha_decrypt_packet(okey, 8U, wire, 20U, wire + 20U, dec));
    wire[10] ^= 0x80U;
    CHECK(!ssh_openssh_chacha_decrypt_packet(okey, 7U, wire, 20U, wire + 20U, dec));

    /* 6. RFC 7748 Section 5.2 & 6.1 X25519 vectors + low-order rejection */
    uint8_t sc[32], u[32], xout[32], xexp[32];

    CHECK(hex_to_bytes("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4", sc, 32U));
    CHECK(hex_to_bytes("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c", u, 32U));
    CHECK(hex_to_bytes("c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552", xexp, 32U));
    CHECK(ssh_x25519(xout, sc, u) && memcmp(xout, xexp, 32U) == 0);

    uint8_t a_priv[32], b_priv[32], a_pub[32], b_pub[32], k1[32], k2[32], exp_k[32];

    CHECK(hex_to_bytes("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", a_priv, 32U));
    CHECK(hex_to_bytes("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", b_priv, 32U));
    CHECK(hex_to_bytes("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742", exp_k, 32U));
    CHECK(ssh_x25519_base(a_pub, a_priv) && ssh_x25519_base(b_pub, b_priv));
    CHECK(ssh_x25519(k1, a_priv, b_pub) && ssh_x25519(k2, b_priv, a_pub));
    CHECK(memcmp(k1, exp_k, 32U) == 0 && memcmp(k2, exp_k, 32U) == 0);

    uint8_t low_order[32] = {0};

    CHECK(!ssh_x25519(xout, a_priv, low_order));

    /* 7. RFC 8032 Section 7.1 Ed25519 Test 1 (empty) & Test 2 (0x72) + non-canonical S rejection */
    uint8_t seed1[32], pk1[32], sk1[64], sig1[64], exp_pk1[32], exp_sig1[64];

    CHECK(hex_to_bytes("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", seed1, 32U));
    CHECK(hex_to_bytes("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", exp_pk1, 32U));
    CHECK(hex_to_bytes(
        "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
        "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
        exp_sig1, 64U
    ));
    CHECK(ssh_ed25519_keypair(pk1, sk1, seed1) && memcmp(pk1, exp_pk1, 32U) == 0);
    CHECK(ssh_ed25519_sign(sig1, (const uint8_t *)"", 0U, sk1) && memcmp(sig1, exp_sig1, 64U) == 0);
    CHECK(ssh_ed25519_verify(sig1, (const uint8_t *)"", 0U, pk1));
    sig1[10] ^= 1U;
    CHECK(!ssh_ed25519_verify(sig1, (const uint8_t *)"", 0U, pk1));
    sig1[10] ^= 1U;
    /* Add L to S (malleability attack) -> must reject */
    sig1[63] |= 0x20U;
    CHECK(!ssh_ed25519_verify(sig1, (const uint8_t *)"", 0U, pk1));

    uint8_t seed2[32], pk2[32], sk2[64], sig2[64], exp_pk2[32], exp_sig2[64];
    uint8_t msg2[1] = {0x72};

    CHECK(hex_to_bytes("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", seed2, 32U));
    CHECK(hex_to_bytes("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", exp_pk2, 32U));
    CHECK(hex_to_bytes(
        "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
        "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00",
        exp_sig2, 64U
    ));
    CHECK(ssh_ed25519_keypair(pk2, sk2, seed2) && memcmp(pk2, exp_pk2, 32U) == 0);
    CHECK(ssh_ed25519_sign(sig2, msg2, 1U, sk2) && memcmp(sig2, exp_sig2, 64U) == 0);
    CHECK(ssh_ed25519_verify(sig2, msg2, 1U, pk2));
    return 0;
}

static int test_keygen_and_openssh_interop(const char *dir)
{
    char kpath[256], kpub[270], okey[256], opub[270], out1[512], out2[512];

    snprintf(kpath, sizeof(kpath), "%s/id_micros", dir);
    snprintf(kpub, sizeof(kpub), "%s.pub", kpath);
    snprintf(okey, sizeof(okey), "%s/id_openssh", dir);
    snprintf(opub, sizeof(opub), "%s.pub", okey);

    char *av_gen[] = {"ssh-keygen", "-t", "ed25519", "-f", kpath, "-C", "alice@micros", "-N", "", "-q", NULL};

    CHECK(run_applet(ssh_cmd_keygen, 10, av_gen, NULL, out1, sizeof(out1)) == 0);
    struct stat st;

    CHECK(stat(kpath, &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(stat(kpub, &st) == 0);

    char *av_y[] = {"ssh-keygen", "-y", "-f", kpath, NULL};
    char *av_l[] = {"ssh-keygen", "-l", "-f", kpath, NULL};

    CHECK(run_applet(ssh_cmd_keygen, 4, av_y, NULL, out1, sizeof(out1)) == 0);
    CHECK(strncmp(out1, "ssh-ed25519 ", 12U) == 0);
    CHECK(run_applet(ssh_cmd_keygen, 4, av_l, NULL, out2, sizeof(out2)) == 0);
    CHECK(strstr(out2, "256 SHA256:") != NULL && strstr(out2, "(ED25519)") != NULL);

    /* Real host OpenSSH ssh-keygen interop when installed */
    if (access("/usr/bin/ssh-keygen", X_OK) == 0) {
        char host_y[512], host_l[512];
        char *hy_av[] = {"/usr/bin/ssh-keygen", "-y", "-f", kpath, NULL};
        char *hl_av[] = {"/usr/bin/ssh-keygen", "-lf", kpath, NULL};

        CHECK(run_exec_capture(hy_av, host_y, sizeof(host_y)) == 0);
        CHECK(strcmp(out1, host_y) == 0);
        CHECK(run_exec_capture(hl_av, host_l, sizeof(host_l)) == 0);
        /* Fingerprint token SHA256:... matches exactly */
        char *fp1 = strstr(out2, "SHA256:");
        char *fp2 = strstr(host_l, "SHA256:");

        CHECK(fp1 != NULL && fp2 != NULL && strncmp(fp1, fp2, 50U) == 0);

        /* OpenSSH generates key -> micros loads and verifies it */
        char *hg_av[] = {"/usr/bin/ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "host@os", "-f", okey, NULL};

        CHECK(run_exec_capture(hg_av, host_y, sizeof(host_y)) == 0);
        uint8_t pk[32], sk[64];
        char cm[64];

        CHECK(ssh_load_openssh_privkey(okey, pk, sk, cm, sizeof(cm), true));
        CHECK(strcmp(cm, "host@os") == 0);
        /* Insecure 0644 private key must be rejected when enforce_mode == true */
        CHECK(chmod(okey, 0644) == 0);
        CHECK(!ssh_load_openssh_privkey(okey, pk, sk, cm, sizeof(cm), true));
        CHECK(ssh_load_openssh_privkey(okey, pk, sk, cm, sizeof(cm), false));
        (void)unlink(okey);
        (void)unlink(opub);
    }

    /* Group-writable or symlinked authorized_keys must be rejected */
    {
        uint8_t pk[32], sk[64];
        char sym_ak[300], gw_ak[300];

        CHECK(ssh_load_openssh_privkey(kpath, pk, sk, NULL, 0U, true));
        snprintf(gw_ak, sizeof(gw_ak), "%s/gw_ak", dir);
        snprintf(sym_ak, sizeof(sym_ak), "%s/sym_ak", dir);
        CHECK(write_text(gw_ak, out1, 0600));
        CHECK(ssh_authorized_keys_match(gw_ak, pk, getuid()));
        CHECK(chmod(gw_ak, 0660) == 0);
        CHECK(!ssh_authorized_keys_match(gw_ak, pk, getuid()));
        CHECK(chmod(gw_ak, 0600) == 0);
        CHECK(symlink(gw_ak, sym_ak) == 0);
        CHECK(!ssh_authorized_keys_match(sym_ak, pk, getuid()));
        (void)unlink(sym_ak);
        (void)unlink(gw_ak);
    }

    /* Nonce wraparound ceiling fails closed before 2^32 reuse */
    {
        struct ssh_conn fake;
        uint8_t dummy[8] = {SSH_MSG_IGNORE, 0, 0, 0, 0};
        size_t rlen = 0U;

        CHECK(ssh_conn_init(&fake, -1, false));
        fake.encrypted_tx = true;
        fake.encrypted_rx = true;
        fake.tx_enc_count = (UINT64_C(1) << 31);
        fake.rx_enc_count = (UINT64_C(1) << 31);
        CHECK(!ssh_conn_send_packet(&fake, dummy, 5U, 100));
        CHECK(!ssh_conn_recv_packet(&fake, &rlen, 100));
        ssh_conn_cleanup(&fake);
    }

    (void)unlink(kpath);
    (void)unlink(kpub);
    return 0;
}

static pid_t g_test_sshd_pid = -1;

static void cleanup_test_sshd(void)
{
    if (g_test_sshd_pid > 0) {
        (void)kill(g_test_sshd_pid, SIGTERM);
        int st = 0;

        while (waitpid(g_test_sshd_pid, &st, 0) < 0 && errno == EINTR) {}
        g_test_sshd_pid = -1;
    }
}

static pid_t spawn_sshd(char *const argv[], int *port_out)
{
    int pfd[2];

    if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();

    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        int argc = 0;

        while (argv[argc] != NULL) ++argc;
        int rc = ssh_cmd_sshd(argc, (char **)(uintptr_t)argv);

        _exit(rc);
    }
    close(pfd[1]);
    char line[256];
    size_t pos = 0U;

    while (pos + 1U < sizeof(line)) {
        struct pollfd pf = {.fd = pfd[0], .events = POLLIN, .revents = 0};

        if (poll(&pf, 1U, 4000) <= 0) break;
        ssize_t r = read(pfd[0], line + pos, 1U);

        if (r <= 0) break;
        if (line[pos] == '\n') break;
        ++pos;
    }
    line[pos] = '\0';
    close(pfd[0]);
    const char *col = strrchr(line, ':');

    if (strstr(line, "listening ") == NULL || col == NULL) {
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
        return -1;
    }
    *port_out = atoi(col + 1);
    return *port_out > 0 ? pid : -1;
}

static int test_live_sshd_and_client_and_openssh(const char *dir)
{
    char authd[256], pwf[300], spf[300], hkey[300], hpub[310], ckey[300], cpub[310];
    char badkey[300], badpub[310], akf[300], khf[300], pidf[300], home[300], out[1024];

    snprintf(authd, sizeof(authd), "%s/etc", dir);
    snprintf(home, sizeof(home), "%s/home", dir);
    snprintf(pwf, sizeof(pwf), "%s/passwd", authd);
    snprintf(spf, sizeof(spf), "%s/shadow", authd);
    snprintf(hkey, sizeof(hkey), "%s/host_ed25519", dir);
    snprintf(hpub, sizeof(hpub), "%s.pub", hkey);
    snprintf(ckey, sizeof(ckey), "%s/cli_ed25519", dir);
    snprintf(cpub, sizeof(cpub), "%s.pub", ckey);
    snprintf(badkey, sizeof(badkey), "%s/bad_ed25519", dir);
    snprintf(badpub, sizeof(badpub), "%s.pub", badkey);
    snprintf(akf, sizeof(akf), "%s/authorized_keys", dir);
    snprintf(khf, sizeof(khf), "%s/known_hosts", dir);
    snprintf(pidf, sizeof(pidf), "%s/sshd.pid", dir);

    CHECK(mkdir(authd, 0755) == 0 && mkdir(home, 0755) == 0);
    const char *pw_hash = crypt("s3cr3t!", "$5$micros01");

    CHECK(pw_hash != NULL);
    char pw_line[512], sp_line[512];

    snprintf(
        pw_line, sizeof(pw_line),
        "tester:x:%u:%u:Tester:%s:/bin/sh\nlocked:x:%u:%u:Locked:%s:/bin/sh\n",
        (unsigned)getuid(), (unsigned)getgid(), home,
        (unsigned)getuid(), (unsigned)getgid(), home
    );
    snprintf(sp_line, sizeof(sp_line), "tester:%s:0:0:99999:7:::\nlocked:!%s:0:0:99999:7:::\n", pw_hash, pw_hash);
    CHECK(write_text(pwf, pw_line, 0644) && write_text(spf, sp_line, 0600));

    /* Generate host, client, and unauthorized keys */
    char *av_hk[] = {"ssh-keygen", "-t", "ed25519", "-f", hkey, "-N", "", "-q", NULL};
    char *av_ck[] = {"ssh-keygen", "-t", "ed25519", "-f", ckey, "-N", "", "-q", NULL};
    char *av_bk[] = {"ssh-keygen", "-t", "ed25519", "-f", badkey, "-N", "", "-q", NULL};

    CHECK(run_applet(ssh_cmd_keygen, 8, av_hk, NULL, out, sizeof(out)) == 0);
    CHECK(run_applet(ssh_cmd_keygen, 8, av_ck, NULL, out, sizeof(out)) == 0);
    CHECK(run_applet(ssh_cmd_keygen, 8, av_bk, NULL, out, sizeof(out)) == 0);

    /* Copy client .pub into authorized_keys */
    FILE *fp = fopen(cpub, "r");

    CHECK(fp != NULL && fgets(out, (int)sizeof(out), fp) != NULL);
    fclose(fp);
    CHECK(write_text(akf, out, 0600));

    char *sshd_av[] = {
        "sshd", "-p", "0", "-b", "127.0.0.1", "-h", hkey, "-a", authd, "-k", akf, "-P", pidf, NULL
    };
    int port = 0;
    pid_t spid = spawn_sshd(sshd_av, &port);

    CHECK(spid > 0 && port > 0);
    g_test_sshd_pid = spid;
    atexit(cleanup_test_sshd);
    struct stat pst;

    CHECK(stat(pidf, &pst) == 0);

    char port_s[16], kh_opt[340];

    snprintf(port_s, sizeof(port_s), "%d", port);
    snprintf(kh_opt, sizeof(kh_opt), "UserKnownHostsFile=%s", khf);

    /* 1. micros ssh -> micros sshd with Ed25519 publickey + exec + exact exit status + known_hosts accept-new */
    char *c1[] = {
        "ssh", "-p", port_s, "-i", ckey, "-q",
        "-o", "StrictHostKeyChecking=accept-new", "-o", kh_opt, "-o", "BatchMode=yes",
        "tester@127.0.0.1", "echo SSH_PK_OK; exit 42", NULL
    };
    CHECK(run_applet(ssh_cmd_ssh, 14, c1, NULL, out, sizeof(out)) == 42);
    CHECK(strcmp(out, "SSH_PK_OK\n") == 0);

    /* 2. Subsequent StrictHostKeyChecking=yes succeeds against saved known_hosts */
    char *c2[] = {
        "ssh", "-p", port_s, "-i", ckey, "-q",
        "-o", "StrictHostKeyChecking=yes", "-o", kh_opt, "-o", "BatchMode=yes",
        "tester@127.0.0.1", "echo KH_MATCH_OK", NULL
    };
    CHECK(run_applet(ssh_cmd_ssh, 14, c2, NULL, out, sizeof(out)) == 0);
    CHECK(strcmp(out, "KH_MATCH_OK\n") == 0);

    /* 3. Unauthorized Ed25519 key rejected (BatchMode=yes prevents password prompt) */
    char *c3[] = {
        "ssh", "-p", port_s, "-i", badkey, "-q",
        "-o", "StrictHostKeyChecking=yes", "-o", kh_opt, "-o", "BatchMode=yes",
        "tester@127.0.0.1", "echo SHOULD_FAIL", NULL
    };
    CHECK(run_applet(ssh_cmd_ssh, 14, c3, NULL, out, sizeof(out)) == 255);

    /* 4. Locked user rejected even with authorized key */
    char *c4[] = {
        "ssh", "-p", port_s, "-i", ckey, "-q",
        "-o", "StrictHostKeyChecking=yes", "-o", kh_opt, "-o", "BatchMode=yes",
        "locked@127.0.0.1", "echo SHOULD_FAIL", NULL
    };
    CHECK(run_applet(ssh_cmd_ssh, 14, c4, NULL, out, sizeof(out)) == 255);

    /* 5. Password auth via piped stdin */
    char *c5[] = {
        "ssh", "-p", port_s, "-i", badkey, "-q",
        "-o", "StrictHostKeyChecking=yes", "-o", kh_opt,
        "tester@127.0.0.1", "echo SSH_PW_OK", NULL
    };
    CHECK(run_applet(ssh_cmd_ssh, 12, c5, "s3cr3t!\n", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "SSH_PW_OK\n") == 0);

    /* 6. Interactive PTY allocation (-t) */
    char *c6[] = {
        "ssh", "-p", port_s, "-i", ckey, "-t", "-q",
        "-o", "StrictHostKeyChecking=yes", "-o", kh_opt, "-o", "BatchMode=yes",
        "tester@127.0.0.1", "tty", NULL
    };
    CHECK(run_applet(ssh_cmd_ssh, 15, c6, NULL, out, sizeof(out)) == 0);
    CHECK(strstr(out, "/dev/pts/") != NULL);

    /* 6b. > 72 KiB stderr output must replenish local window & deliver all bytes cleanly */
    {
        char errf[300];
        snprintf(errf, sizeof(errf), "%s/err_win.txt", dir);
        int efd = open(errf, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        int saved_err = dup(STDERR_FILENO);

        CHECK(efd >= 0 && saved_err >= 0);
        CHECK(dup2(efd, STDERR_FILENO) >= 0);
        close(efd);
        char *c6b[] = {
            "ssh", "-p", port_s, "-i", ckey, "-q",
            "-o", "StrictHostKeyChecking=yes", "-o", kh_opt, "-o", "BatchMode=yes",
            "tester@127.0.0.1", "dd if=/dev/zero bs=1024 count=72 2>/dev/null | tr '\\0' E >&2; echo ERR_WIN_OK", NULL
        };
        int rc6b = run_applet(ssh_cmd_ssh, 14, c6b, NULL, out, sizeof(out));

        (void)dup2(saved_err, STDERR_FILENO);
        close(saved_err);
        struct stat est;

        CHECK(rc6b == 0);
        CHECK(strcmp(out, "ERR_WIN_OK\n") == 0);
        CHECK(stat(errf, &est) == 0 && est.st_size == 73728);
        (void)unlink(errf);
    }

    /* 6c. Invalid BatchMode value rejected */
    char *c6c[] = {"ssh", "-o", "BatchMode=maybe", "127.0.0.1", "true", NULL};
    CHECK(run_applet(ssh_cmd_ssh, 5, c6c, NULL, out, sizeof(out)) == 255);

    /* 6d. Terrapin strict_kex: pre-KEXINIT SSH_MSG_IGNORE must cause sshd to reject handshake */
    {
        int tfd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in sin;

        CHECK(tfd >= 0);
        memset(&sin, 0, sizeof(sin));
        sin.sin_family = AF_INET;
        sin.sin_port = htons((uint16_t)port);
        sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(connect(tfd, (const struct sockaddr *)&sin, sizeof(sin)) == 0);
        struct ssh_conn tc;

        CHECK(ssh_conn_init(&tc, tfd, false));
        CHECK(ssh_conn_exchange_banners(&tc, 5000));
        /* Inject SSH_MSG_IGNORE before KEXINIT (CVE-2023-48795 Terrapin prefix truncation) */
        uint8_t ign[5] = {SSH_MSG_IGNORE, 0, 0, 0, 0};

        CHECK(ssh_conn_send_packet(&tc, ign, sizeof(ign), 5000));
        uint8_t spk[32];

        CHECK(!ssh_conn_kex_client(&tc, spk, 5000));
        ssh_conn_cleanup(&tc);
    }

    /* 7. Tampered known_hosts entry triggers MITM rejection */
    FILE *bfp = fopen(badpub, "r");
    char badline[300], fake_kh[512];

    CHECK(bfp != NULL && fgets(badline, (int)sizeof(badline), bfp) != NULL);
    fclose(bfp);
    snprintf(fake_kh, sizeof(fake_kh), "[127.0.0.1]:%d %s", port, badline);
    CHECK(write_text(khf, fake_kh, 0600));
    CHECK(run_applet(ssh_cmd_ssh, 14, c2, NULL, out, sizeof(out)) == 255);

    /* 8. REAL host OpenSSH 9.6 /usr/bin/ssh -> micros sshd wire interoperability! */
    if (access("/usr/bin/ssh", X_OK) == 0) {
        char *ossh_av[] = {
            "/usr/bin/ssh",
            "-F", "/dev/null",
            "-o", "StrictHostKeyChecking=no",
            "-o", "UserKnownHostsFile=/dev/null",
            "-o", "IdentitiesOnly=yes",
            "-o", "PreferredAuthentications=publickey",
            "-o", "BatchMode=yes",
            "-i", ckey,
            "-p", port_s,
            "tester@127.0.0.1",
            "echo OPENSSH_INTEROP_OK; exit 7",
            NULL
        };
        int orc = run_exec_capture(ossh_av, out, sizeof(out));

        CHECK(orc == 7);
        CHECK(strcmp(out, "OPENSSH_INTEROP_OK\n") == 0);
    }

    CHECK(kill(spid, SIGTERM) == 0);
    int st = 0;

    CHECK(waitpid(spid, &st, 0) == spid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    g_test_sshd_pid = -1;
    CHECK(stat(pidf, &pst) != 0);

    (void)unlink(khf);
    (void)unlink(akf);
    (void)unlink(badpub); (void)unlink(badkey);
    (void)unlink(cpub); (void)unlink(ckey);
    (void)unlink(hpub); (void)unlink(hkey);
    (void)unlink(spf); (void)unlink(pwf);
    (void)rmdir(home); (void)rmdir(authd);
    return 0;
}

int main(void)
{
    char tmpl[] = "/tmp/micros_ssh_XXXXXX";
    char *dir = mkdtemp(tmpl);
    int rc = 0;

    CHECK(dir != NULL);
    if (test_rfc_crypto_vectors() != 0) rc = 1;
    else if (test_keygen_and_openssh_interop(dir) != 0) rc = 1;
    else if (test_live_sshd_and_client_and_openssh(dir) != 0) rc = 1;
    (void)rmdir(dir);
    if (rc != 0) return 1;
    printf("posix_ssh_utils_test: ok\n");
    return 0;
}

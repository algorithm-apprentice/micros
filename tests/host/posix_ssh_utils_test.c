#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "user/posix_ssh/ssh_crypto.h"
#include "user/posix_ssh/ssh_proto.h"
#include "user/posix_ssh/ssh_sftp.h"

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
        close(tfd);
    }

    /* 7. SFTP v3 & SCP unit/security/live + real OpenSSH 9.6p1 /usr/bin/scp & /usr/bin/sftp interop */
    {
        /* 7a. CVE-2019-6111 unsafe remote filename rejection */
        CHECK(sftp_remote_name_is_safe("file.txt"));
        CHECK(!sftp_remote_name_is_safe(""));
        CHECK(!sftp_remote_name_is_safe("."));
        CHECK(!sftp_remote_name_is_safe(".."));
        CHECK(!sftp_remote_name_is_safe("../etc/passwd"));
        CHECK(!sftp_remote_name_is_safe("a/b"));
        CHECK(!sftp_remote_name_is_safe("/abs"));

        /* 7b. Direct SFTP server: forged/stale/reused handle, RENAME existing target,
         * invalid OPEN flags, SETSTAT size overflow, and 0000 PERMISSION_DENIED */
        {
            char f_a[300], f_b[300], f_no[300];

            snprintf(f_a, sizeof(f_a), "%s/sftp_a.txt", dir);
            snprintf(f_b, sizeof(f_b), "%s/sftp_b.txt", dir);
            snprintf(f_no, sizeof(f_no), "%s/sftp_no.txt", dir);
            CHECK(write_text(f_a, "AAA\n", 0600) && write_text(f_b, "BBB\n", 0600)
                && write_text(f_no, "NO\n", 0600));
            CHECK(chmod(f_no, 0000) == 0);

            int sp[2];

            CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
            pid_t fpid = fork();

            CHECK(fpid >= 0);
            if (fpid == 0) {
                close(sp[0]);
                int r = ssh_sftp_server_run(sp[1], sp[1]);

                close(sp[1]);
                _exit(r);
            }
            close(sp[1]);

            uint8_t req[1024], rep[256];
            struct ssh_buf wb, rb;

            /* INIT(3) -> VERSION(3) */
            uint8_t init_p[9] = {0, 0, 0, 5, SSH_FXP_INIT, 0, 0, 0, 3};

            CHECK(write(sp[0], init_p, sizeof(init_p)) == (ssize_t)sizeof(init_p));
            CHECK(read(sp[0], rep, 9U) == 9 && rep[4] == SSH_FXP_VERSION && rep[8] == 3);

            /* Helper macro to send SFTP packet in wb (at req+4) and read reply into rep */
            #define SFTP_ROUNDTRIP(rt_out, rl_out) \
                do { \
                    req[0] = (uint8_t)((wb.len >> 24) & 0xffU); \
                    req[1] = (uint8_t)((wb.len >> 16) & 0xffU); \
                    req[2] = (uint8_t)((wb.len >> 8) & 0xffU); \
                    req[3] = (uint8_t)(wb.len & 0xffU); \
                    CHECK(write(sp[0], req, 4U + wb.len) == (ssize_t)(4U + wb.len)); \
                    CHECK(read(sp[0], rep, 4U) == 4); \
                    uint32_t _rl = ((uint32_t)rep[0] << 24) | ((uint32_t)rep[1] << 16) \
                        | ((uint32_t)rep[2] << 8) | rep[3]; \
                    CHECK(_rl >= 5U && _rl <= sizeof(rep)); \
                    CHECK(read(sp[0], rep, _rl) == (ssize_t)_rl); \
                    (rt_out) = rep[0]; \
                    (rl_out) = _rl; \
                } while (0)

            uint8_t rt = 0U;
            uint32_t rl = 0U, rid = 0U, code = 0U;

            /* Forged handle CLOSE -> SSH_FX_FAILURE */
            uint8_t forged_h[8] = {0, 0, 0, 0, 0, 0, 0, 99};

            ssh_wbuf_init(&wb, req + 4U, sizeof(req) - 4U);
            ssh_put_u8(&wb, SSH_FXP_CLOSE);
            ssh_put_u32(&wb, 1U);
            ssh_put_str(&wb, forged_h, 8U);
            SFTP_ROUNDTRIP(rt, rl);
            ssh_rbuf_init(&rb, rep + 1U, rl - 1U);
            CHECK(rt == SSH_FXP_STATUS && ssh_get_u32(&rb, &rid) && rid == 1U
                && ssh_get_u32(&rb, &code) && code == SSH_FX_FAILURE);

            /* OPEN f_a -> handle1, CLOSE handle1, stale READ(handle1) -> SSH_FX_FAILURE */
            uint8_t h1[8], h2[8];
            const uint8_t *hp = NULL;
            size_t hl = 0U;

            ssh_wbuf_init(&wb, req + 4U, sizeof(req) - 4U);
            ssh_put_u8(&wb, SSH_FXP_OPEN);
            ssh_put_u32(&wb, 2U);
            ssh_put_cstr(&wb, f_a);
            ssh_put_u32(&wb, SSH_FXF_READ);
            ssh_put_u32(&wb, 0U);
            SFTP_ROUNDTRIP(rt, rl);
            ssh_rbuf_init(&rb, rep + 1U, rl - 1U);
            CHECK(rt == SSH_FXP_HANDLE && ssh_get_u32(&rb, &rid) && rid == 2U
                && ssh_get_str(&rb, &hp, &hl) && hl == 8U);
            memcpy(h1, hp, 8U);

            ssh_wbuf_init(&wb, req + 4U, sizeof(req) - 4U);
            ssh_put_u8(&wb, SSH_FXP_CLOSE);
            ssh_put_u32(&wb, 3U);
            ssh_put_str(&wb, h1, 8U);
            SFTP_ROUNDTRIP(rt, rl);
            ssh_rbuf_init(&rb, rep + 1U, rl - 1U);
            CHECK(rt == SSH_FXP_STATUS && ssh_get_u32(&rb, &rid) && rid == 3U
                && ssh_get_u32(&rb, &code) && code == SSH_FX_OK);

            /* Reopen same slot -> generation increments; old h1 MUST still fail READ */
            ssh_wbuf_init(&wb, req + 4U, sizeof(req) - 4U);
            ssh_put_u8(&wb, SSH_FXP_OPEN);
            ssh_put_u32(&wb, 4U);
            ssh_put_cstr(&wb, f_a);
            ssh_put_u32(&wb, SSH_FXF_READ);
            ssh_put_u32(&wb, 0U);
            SFTP_ROUNDTRIP(rt, rl);
            ssh_rbuf_init(&rb, rep + 1U, rl - 1U);
            CHECK(rt == SSH_FXP_HANDLE && ssh_get_u32(&rb, &rid) && rid == 4U
                && ssh_get_str(&rb, &hp, &hl) && hl == 8U);
            memcpy(h2, hp, 8U);
            CHECK(memcmp(h1, h2, 8U) != 0);

            ssh_wbuf_init(&wb, req + 4U, sizeof(req) - 4U);
            ssh_put_u8(&wb, SSH_FXP_READ);
            ssh_put_u32(&wb, 5U);
            ssh_put_str(&wb, h1, 8U);
            sftp_put_u64(&wb, 0U);
            ssh_put_u32(&wb, 16U);
            SFTP_ROUNDTRIP(rt, rl);
            ssh_rbuf_init(&rb, rep + 1U, rl - 1U);
            CHECK(rt == SSH_FXP_STATUS && ssh_get_u32(&rb, &rid) && rid == 5U
                && ssh_get_u32(&rb, &code) && code == SSH_FX_FAILURE);

            /* RENAME f_a -> existing f_b MUST fail with SSH_FX_FAILURE and preserve f_b */
            ssh_wbuf_init(&wb, req + 4U, sizeof(req) - 4U);
            ssh_put_u8(&wb, SSH_FXP_RENAME);
            ssh_put_u32(&wb, 6U);
            ssh_put_cstr(&wb, f_a);
            ssh_put_cstr(&wb, f_b);
            SFTP_ROUNDTRIP(rt, rl);
            ssh_rbuf_init(&rb, rep + 1U, rl - 1U);
            CHECK(rt == SSH_FXP_STATUS && ssh_get_u32(&rb, &rid) && rid == 6U
                && ssh_get_u32(&rb, &code) && code == SSH_FX_FAILURE);
            {
                FILE *fb = fopen(f_b, "r");
                char bbuf[16] = {0};

                CHECK(fb != NULL && fgets(bbuf, sizeof(bbuf), fb) != NULL && strcmp(bbuf, "BBB\n") == 0);
                fclose(fb);
            }

            /* OPEN with invalid pflags == 0 -> SSH_FX_BAD_MESSAGE */
            ssh_wbuf_init(&wb, req + 4U, sizeof(req) - 4U);
            ssh_put_u8(&wb, SSH_FXP_OPEN);
            ssh_put_u32(&wb, 7U);
            ssh_put_cstr(&wb, f_a);
            ssh_put_u32(&wb, 0U);
            ssh_put_u32(&wb, 0U);
            SFTP_ROUNDTRIP(rt, rl);
            ssh_rbuf_init(&rb, rep + 1U, rl - 1U);
            CHECK(rt == SSH_FXP_STATUS && ssh_get_u32(&rb, &rid) && rid == 7U
                && ssh_get_u32(&rb, &code) && code == SSH_FX_BAD_MESSAGE);

            /* SETSTAT with size > INT64_MAX -> SSH_FX_FAILURE (not stale errno) */
            ssh_wbuf_init(&wb, req + 4U, sizeof(req) - 4U);
            ssh_put_u8(&wb, SSH_FXP_SETSTAT);
            ssh_put_u32(&wb, 8U);
            ssh_put_cstr(&wb, f_a);
            ssh_put_u32(&wb, SSH_FILEXFER_ATTR_SIZE);
            sftp_put_u64(&wb, UINT64_MAX);
            SFTP_ROUNDTRIP(rt, rl);
            ssh_rbuf_init(&rb, rep + 1U, rl - 1U);
            CHECK(rt == SSH_FXP_STATUS && ssh_get_u32(&rb, &rid) && rid == 8U
                && ssh_get_u32(&rb, &code) && code == SSH_FX_FAILURE);

            /* OPEN on 0000 file when non-root -> SSH_FX_PERMISSION_DENIED */
            if (geteuid() != 0) {
                ssh_wbuf_init(&wb, req + 4U, sizeof(req) - 4U);
                ssh_put_u8(&wb, SSH_FXP_OPEN);
                ssh_put_u32(&wb, 9U);
                ssh_put_cstr(&wb, f_no);
                ssh_put_u32(&wb, SSH_FXF_READ);
                ssh_put_u32(&wb, 0U);
                SFTP_ROUNDTRIP(rt, rl);
                ssh_rbuf_init(&rb, rep + 1U, rl - 1U);
                CHECK(rt == SSH_FXP_STATUS && ssh_get_u32(&rb, &rid) && rid == 9U
                    && ssh_get_u32(&rb, &code) && code == SSH_FX_PERMISSION_DENIED);
            }
            #undef SFTP_ROUNDTRIP

            close(sp[0]);
            int fst = 0;

            CHECK(waitpid(fpid, &fst, 0) == fpid && WIFEXITED(fst) && WEXITSTATUS(fst) == 0);
            (void)chmod(f_no, 0600);
            (void)unlink(f_a); (void)unlink(f_b); (void)unlink(f_no);
        }

        /* 7b2. sshd rejects unknown subsystem & PTY-attached sftp subsystem;
         * also exercises public SSH_STRICT_YES enum directly */
        {
            struct ssh_client_opts co;
            struct ssh_conn *sc = NULL;
            int ss = -1;

            ssh_client_opts_init(&co);
            co.port = (uint32_t)port;
            co.keyfile = ckey;
            co.kh_path = khf;
            co.strict_mode = SSH_STRICT_YES;
            co.batch_mode = true;
            co.quiet = true;
            CHECK(ssh_client_connect_and_auth("test", &co, "tester@127.0.0.1", &sc, &ss));
            uint8_t wb_buf[128];
            struct ssh_buf wb;
            size_t rl = 0U;

            ssh_wbuf_init(&wb, wb_buf, sizeof(wb_buf));
            ssh_put_u8(&wb, SSH_MSG_CHANNEL_OPEN);
            ssh_put_cstr(&wb, "session");
            ssh_put_u32(&wb, 0U);
            ssh_put_u32(&wb, SSH_CHAN_WINDOW_INIT);
            ssh_put_u32(&wb, SSH_CHAN_MAX_PACKET);
            CHECK(ssh_conn_send_packet(sc, wb_buf, wb.len, 5000));
            CHECK(ssh_conn_recv_packet(sc, &rl, 5000) && sc->pkt_buf[0] == SSH_MSG_CHANNEL_OPEN_CONFIRMATION);

            /* Unknown subsystem must receive SSH_MSG_CHANNEL_FAILURE */
            ssh_wbuf_init(&wb, wb_buf, sizeof(wb_buf));
            ssh_put_u8(&wb, SSH_MSG_CHANNEL_REQUEST);
            ssh_put_u32(&wb, 0U);
            ssh_put_cstr(&wb, "subsystem");
            ssh_put_bool(&wb, true);
            ssh_put_cstr(&wb, "bogus");
            CHECK(ssh_conn_send_packet(sc, wb_buf, wb.len, 5000));
            CHECK(ssh_conn_recv_packet(sc, &rl, 5000) && sc->pkt_buf[0] == SSH_MSG_CHANNEL_FAILURE);

            /* Request PTY, then subsystem "sftp" -> must fail because PTY is attached */
            ssh_wbuf_init(&wb, wb_buf, sizeof(wb_buf));
            ssh_put_u8(&wb, SSH_MSG_CHANNEL_REQUEST);
            ssh_put_u32(&wb, 0U);
            ssh_put_cstr(&wb, "pty-req");
            ssh_put_bool(&wb, true);
            ssh_put_cstr(&wb, "vt100");
            ssh_put_u32(&wb, 80U);
            ssh_put_u32(&wb, 24U);
            ssh_put_u32(&wb, 0U);
            ssh_put_u32(&wb, 0U);
            ssh_put_str(&wb, (const uint8_t *)"\0", 1U);
            CHECK(ssh_conn_send_packet(sc, wb_buf, wb.len, 5000));
            CHECK(ssh_conn_recv_packet(sc, &rl, 5000) && sc->pkt_buf[0] == SSH_MSG_CHANNEL_SUCCESS);

            ssh_wbuf_init(&wb, wb_buf, sizeof(wb_buf));
            ssh_put_u8(&wb, SSH_MSG_CHANNEL_REQUEST);
            ssh_put_u32(&wb, 0U);
            ssh_put_cstr(&wb, "subsystem");
            ssh_put_bool(&wb, true);
            ssh_put_cstr(&wb, "sftp");
            CHECK(ssh_conn_send_packet(sc, wb_buf, wb.len, 5000));
            CHECK(ssh_conn_recv_packet(sc, &rl, 5000) && sc->pkt_buf[0] == SSH_MSG_CHANNEL_FAILURE);

            ssh_conn_cleanup(sc);
            free(sc);
            close(ss);
        }

        /* 7c. micros scp upload & download of 48 KiB binary file + -p mode preservation */
        char src48[300], rem48[340], rem48_p[300], dl48[300];
        uint8_t *buf48 = (uint8_t *)malloc(49152U);
        uint8_t *got48 = (uint8_t *)malloc(49152U);

        CHECK(buf48 != NULL && got48 != NULL);
        for (size_t i = 0U; i < 49152U; ++i) buf48[i] = (uint8_t)((i * 37U + 13U) & 0xffU);
        snprintf(src48, sizeof(src48), "%s/src48.bin", dir);
        snprintf(rem48_p, sizeof(rem48_p), "%s/up48.bin", home);
        snprintf(rem48, sizeof(rem48), "tester@127.0.0.1:%s", rem48_p);
        snprintf(dl48, sizeof(dl48), "%s/dl48.bin", dir);
        {
            int fd = open(src48, O_WRONLY | O_CREAT | O_TRUNC, 0751);

            CHECK(fd >= 0 && write(fd, buf48, 49152U) == 49152 && fchmod(fd, 0751) == 0 && close(fd) == 0);
        }
        char *scp_up[] = {
            "scp", "-P", port_s, "-i", ckey, "-p", "-q",
            "-o", "StrictHostKeyChecking=yes", "-o", kh_opt, "-o", "BatchMode=yes",
            src48, rem48, NULL
        };
        CHECK(run_applet(ssh_cmd_scp, 15, scp_up, NULL, out, sizeof(out)) == 0);
        struct stat ust;

        CHECK(stat(rem48_p, &ust) == 0 && ust.st_size == 49152 && (ust.st_mode & 0777) == 0751);

        char *scp_dn[] = {
            "scp", "-P", port_s, "-i", ckey, "-p", "-q",
            "-o", "StrictHostKeyChecking=yes", "-o", kh_opt, "-o", "BatchMode=yes",
            rem48, dl48, NULL
        };
        CHECK(run_applet(ssh_cmd_scp, 15, scp_dn, NULL, out, sizeof(out)) == 0);
        {
            int fd = open(dl48, O_RDONLY);

            CHECK(fd >= 0 && read(fd, got48, 49152U) == 49152 && close(fd) == 0);
            CHECK(memcmp(buf48, got48, 49152U) == 0);
        }
        free(buf48);
        free(got48);

        /* 7d. micros scp -r -p recursive directory upload & download (with trailing slash & 0555 dir) */
        char ltree[300], ltree_sl[310], lsub[320], lf1[340], lf2[340], rtree_p[300], rtree_s[340], dtree[300];
        char df1[340], df2[340];

        snprintf(ltree, sizeof(ltree), "%s/ltree", dir);
        snprintf(ltree_sl, sizeof(ltree_sl), "%s/ltree/", dir);
        snprintf(lsub, sizeof(lsub), "%s/sub", ltree);
        snprintf(lf1, sizeof(lf1), "%s/a.txt", ltree);
        snprintf(lf2, sizeof(lf2), "%s/b.txt", lsub);
        snprintf(rtree_p, sizeof(rtree_p), "%s/rtree", home);
        snprintf(rtree_s, sizeof(rtree_s), "tester@127.0.0.1:%s", rtree_p);
        snprintf(dtree, sizeof(dtree), "%s/dtree", dir);
        snprintf(df1, sizeof(df1), "%s/a.txt", dtree);
        snprintf(df2, sizeof(df2), "%s/sub/b.txt", dtree);
        CHECK(mkdir(ltree, 0755) == 0 && mkdir(lsub, 0755) == 0);
        CHECK(write_text(lf1, "TREE_A\n", 0644) && write_text(lf2, "TREE_B\n", 0644));
        CHECK(chmod(lsub, 0555) == 0);

        char *scp_rup[] = {
            "scp", "-r", "-p", "-P", port_s, "-i", ckey, "-q",
            "-o", "StrictHostKeyChecking=yes", "-o", kh_opt, "-o", "BatchMode=yes",
            ltree_sl, rtree_s, NULL
        };
        CHECK(run_applet(ssh_cmd_scp, 16, scp_rup, NULL, out, sizeof(out)) == 0);
        char *scp_rdn[] = {
            "scp", "-r", "-p", "-P", port_s, "-i", ckey, "-q",
            "-o", "StrictHostKeyChecking=yes", "-o", kh_opt, "-o", "BatchMode=yes",
            rtree_s, dtree, NULL
        };
        CHECK(run_applet(ssh_cmd_scp, 16, scp_rdn, NULL, out, sizeof(out)) == 0);
        {
            FILE *f1 = fopen(df1, "r"), *f2 = fopen(df2, "r");
            char b1[32] = {0}, b2[32] = {0};
            struct stat dst_sub;

            CHECK(f1 != NULL && f2 != NULL && fgets(b1, sizeof(b1), f1) != NULL && fgets(b2, sizeof(b2), f2) != NULL);
            fclose(f1); fclose(f2);
            CHECK(strcmp(b1, "TREE_A\n") == 0 && strcmp(b2, "TREE_B\n") == 0);
            char dsub_p[320];

            snprintf(dsub_p, sizeof(dsub_p), "%s/sub", dtree);
            CHECK(stat(dsub_p, &dst_sub) == 0 && (dst_sub.st_mode & 0777) == 0555);
            CHECK(chmod(dsub_p, 0755) == 0);
        }
        CHECK(chmod(lsub, 0755) == 0);

        /* Remote-to-remote scp explicitly rejected */
        char *scp_r2r[] = {"scp", "tester@127.0.0.1:/a", "tester@127.0.0.1:/b", NULL};

        CHECK(run_applet(ssh_cmd_scp, 3, scp_r2r, NULL, out, sizeof(out)) == 1);

        /* 7e. micros sftp -b batch session */
        char batchf[300], sftp_get_f[300], btxt[512];

        snprintf(batchf, sizeof(batchf), "%s/sftp.batch", dir);
        snprintf(sftp_get_f, sizeof(sftp_get_f), "%s/sftp_got.txt", dir);
        snprintf(
            btxt, sizeof(btxt),
            "pwd\nmkdir sdir\ncd sdir\nput %s f1.txt\nrename f1.txt f2.txt\nchmod 0640 f2.txt\nstat f2.txt\nls\nget f2.txt %s\nrm f2.txt\ncd ..\nrmdir sdir\nexit\n",
            lf1, sftp_get_f
        );
        CHECK(write_text(batchf, btxt, 0600));
        char *sftp_av[] = {
            "sftp", "-P", port_s, "-i", ckey, "-b", batchf, "-q",
            "-o", "StrictHostKeyChecking=yes", "-o", kh_opt,
            "tester@127.0.0.1", NULL
        };
        CHECK(run_applet(ssh_cmd_sftp, 13, sftp_av, NULL, out, sizeof(out)) == 0);
        CHECK(strstr(out, "Remote working directory:") != NULL && strstr(out, "mode=0640") != NULL);
        {
            FILE *fg = fopen(sftp_get_f, "r");
            char bg[32] = {0};

            CHECK(fg != NULL && fgets(bg, sizeof(bg), fg) != NULL);
            fclose(fg);
            CHECK(strcmp(bg, "TREE_A\n") == 0);
        }

        /* 7f. REAL OpenSSH 9.6p1 /usr/bin/scp (SFTP mode) & /usr/bin/sftp -> micros sshd! */
        if (access("/usr/bin/scp", X_OK) == 0 && access("/usr/bin/sftp", X_OK) == 0) {
            char oscp_rem_p[300], oscp_rem[340], oscp_dl[300], osftp_b[300], osftp_out[300];

            snprintf(oscp_rem_p, sizeof(oscp_rem_p), "%s/oscp_up.txt", home);
            snprintf(oscp_rem, sizeof(oscp_rem), "tester@127.0.0.1:%s", oscp_rem_p);
            snprintf(oscp_dl, sizeof(oscp_dl), "%s/oscp_dl.txt", dir);
            snprintf(osftp_b, sizeof(osftp_b), "%s/osftp.batch", dir);
            snprintf(osftp_out, sizeof(osftp_out), "%s/osftp_dl.txt", dir);

            char *oscp_up_av[] = {
                "/usr/bin/scp", "-F", "/dev/null", "-q",
                "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
                "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
                "-i", ckey, "-P", port_s, lf1, oscp_rem, NULL
            };
            CHECK(run_exec_capture(oscp_up_av, out, sizeof(out)) == 0);

            char *oscp_dn_av[] = {
                "/usr/bin/scp", "-F", "/dev/null", "-q",
                "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
                "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
                "-i", ckey, "-P", port_s, oscp_rem, oscp_dl, NULL
            };
            CHECK(run_exec_capture(oscp_dn_av, out, sizeof(out)) == 0);
            {
                FILE *fo = fopen(oscp_dl, "r");
                char bo[32] = {0};

                CHECK(fo != NULL && fgets(bo, sizeof(bo), fo) != NULL);
                fclose(fo);
                CHECK(strcmp(bo, "TREE_A\n") == 0);
            }

            snprintf(btxt, sizeof(btxt), "pwd\nls\nget %s %s\nrm %s\n", oscp_rem_p, osftp_out, oscp_rem_p);
            CHECK(write_text(osftp_b, btxt, 0600));
            char *osftp_av[] = {
                "/usr/bin/sftp", "-F", "/dev/null", "-q",
                "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
                "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
                "-i", ckey, "-P", port_s, "-b", osftp_b,
                "tester@127.0.0.1", NULL
            };
            CHECK(run_exec_capture(osftp_av, out, sizeof(out)) == 0);
            {
                FILE *fo = fopen(osftp_out, "r");
                char bo[32] = {0};

                CHECK(fo != NULL && fgets(bo, sizeof(bo), fo) != NULL);
                fclose(fo);
                CHECK(strcmp(bo, "TREE_A\n") == 0);
            }
            (void)unlink(oscp_dl);
            (void)unlink(osftp_b);
            (void)unlink(osftp_out);
        }

        /* Cleanup SFTP/SCP temp files & trees */
        char rt1[340], rt2[340], rtsub[320], dtsub[320];

        snprintf(rtsub, sizeof(rtsub), "%s/sub", rtree_p);
        snprintf(rt1, sizeof(rt1), "%s/a.txt", rtree_p);
        snprintf(rt2, sizeof(rt2), "%s/b.txt", rtsub);
        snprintf(dtsub, sizeof(dtsub), "%s/sub", dtree);
        (void)unlink(src48); (void)unlink(rem48_p); (void)unlink(dl48);
        (void)unlink(lf2); (void)rmdir(lsub); (void)unlink(lf1); (void)rmdir(ltree);
        (void)chmod(rtsub, 0755);
        (void)unlink(rt2); (void)rmdir(rtsub); (void)unlink(rt1); (void)rmdir(rtree_p);
        (void)unlink(df2); (void)rmdir(dtsub); (void)unlink(df1); (void)rmdir(dtree);
        (void)unlink(batchf); (void)unlink(sftp_get_f);
    }

    /* 8. Tampered known_hosts entry triggers MITM rejection */
    FILE *bfp = fopen(badpub, "r");
    char badline[300], fake_kh[512];

    CHECK(bfp != NULL && fgets(badline, (int)sizeof(badline), bfp) != NULL);
    fclose(bfp);
    snprintf(fake_kh, sizeof(fake_kh), "[127.0.0.1]:%d %s", port, badline);
    CHECK(write_text(khf, fake_kh, 0600));
    CHECK(run_applet(ssh_cmd_ssh, 14, c2, NULL, out, sizeof(out)) == 255);

    /* 9. REAL host OpenSSH 9.6 /usr/bin/ssh -> micros sshd wire interoperability! */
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

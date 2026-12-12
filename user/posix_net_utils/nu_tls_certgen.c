#define _XOPEN_SOURCE 700

#include "user/posix_net_utils/nu_tls.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static bool parse_u32_days(const char *s, uint32_t *out)
{
    if (s == NULL || s[0] < '0' || s[0] > '9') return false;
    char *end = NULL;

    errno = 0;
    unsigned long v = strtoul(s, &end, 10);

    if (errno == ERANGE || end == s || *end != '\0' || v == 0UL || v > 36500UL) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static __attribute__((noinline)) int cmd_inspect(const char *path)
{
    struct tls_cert_bundle b;

    if (!tls_pem_load_certs(path, TLS_MAX_CHAIN, &b)) {
        (void)fprintf(stderr, "certgen: cannot load certificate '%s'\n", path);
        return 1;
    }
    for (size_t i = 0U; i < b.count; ++i) {
        const struct tls_x509_cert *c = &b.certs[i];
        char fp[96];

        tls_x509_fingerprint_sha256(c->der, c->der_len, fp);
        (void)printf("Certificate #%zu:\n", i + 1U);
        (void)printf("  Version: v%u\n", (unsigned)c->version + 1U);
        (void)printf("  Subject: CN=%s\n", c->subject_cn);
        (void)printf("  Issuer:  CN=%s\n", c->issuer_cn);
        (void)printf("  CA:      %s\n", c->is_ca ? "TRUE" : "FALSE");
        (void)printf("  Valid:   %lld .. %lld\n", (long long)c->not_before, (long long)c->not_after);
        for (size_t j = 0U; j < c->san_count; ++j) {
            if (c->sans[j].kind == TLS_SAN_DNS) {
                (void)printf("  SAN:     DNS:%s\n", c->sans[j].dns);
            } else if (c->sans[j].kind == TLS_SAN_IP4) {
                char ipbuf[INET_ADDRSTRLEN];

                if (inet_ntop(AF_INET, c->sans[j].ip, ipbuf, sizeof(ipbuf)) != NULL) {
                    (void)printf("  SAN:     IP:%s\n", ipbuf);
                }
            } else if (c->sans[j].kind == TLS_SAN_IP6) {
                char ipbuf[INET6_ADDRSTRLEN];

                if (inet_ntop(AF_INET6, c->sans[j].ip, ipbuf, sizeof(ipbuf)) != NULL) {
                    (void)printf("  SAN:     IP:%s\n", ipbuf);
                }
            }
        }
        (void)printf("  SHA256:  %s\n", fp);
    }
    tls_cert_bundle_free(&b);
    return 0;
}

static __attribute__((noinline)) int cmd_verify(
    const char *cert_path,
    const char *ca_path,
    const char *host,
    bool check_time
)
{
    if (ca_path == NULL) {
        (void)fprintf(stderr, "certgen: --verify requires --ca-cert\n");
        return 1;
    }
    struct tls_cert_bundle chain, roots;

    if (!tls_pem_load_certs(cert_path, TLS_MAX_CHAIN, &chain)) {
        (void)fprintf(stderr, "certgen: cannot load certificate '%s'\n", cert_path);
        return 1;
    }
    if (!tls_pem_load_certs(ca_path, TLS_MAX_TRUST_ROOTS, &roots)) {
        tls_cert_bundle_free(&chain);
        (void)fprintf(stderr, "certgen: cannot load CA bundle '%s'\n", ca_path);
        return 1;
    }
    uint8_t alert = 0U;
    bool ok = tls_x509_verify_chain(
        chain.certs, chain.count, roots.certs, roots.count,
        host, (int64_t)time(NULL), check_time, &alert
    );

    tls_cert_bundle_free(&chain);
    tls_cert_bundle_free(&roots);
    if (!ok) {
        (void)fprintf(stderr, "certgen: verification failed (alert=%u)\n", (unsigned)alert);
        return 1;
    }
    (void)printf("verify: OK\n");
    return 0;
}

static void print_usage(void)
{
    (void)fprintf(
        stderr,
        "usage:\n"
        "  certgen [--ca] --cn NAME [--san DNS:h|IP:a]... [--ca-cert CA --ca-key KEY]\n"
        "          --out-cert CERT --out-key KEY [--days N] [-q]\n"
        "  certgen --inspect CERT\n"
        "  certgen --verify CERT --ca-cert CA [--host HOST] [--no-time-check]\n"
    );
}

int tls_cmd_certgen(int argc, char **argv)
{
    bool is_ca = false;
    bool quiet = false;
    bool check_time = true;
    uint32_t days = 365U;
    const char *cn = NULL;
    const char *out_cert = NULL;
    const char *out_key = NULL;
    const char *ca_cert_path = NULL;
    const char *ca_key_path = NULL;
    const char *inspect_path = NULL;
    const char *verify_path = NULL;
    const char *verify_host = NULL;
    struct tls_san_entry *sans = (struct tls_san_entry *)calloc(TLS_MAX_SANS, sizeof(*sans));
    size_t san_count = 0U;

    if (sans == NULL) {
        return 1;
    }
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];

        if (strcmp(a, "--ca") == 0) {
            is_ca = true;
        } else if (strcmp(a, "-q") == 0) {
            quiet = true;
        } else if (strcmp(a, "--no-time-check") == 0) {
            check_time = false;
        } else if (strcmp(a, "--cn") == 0 && i + 1 < argc) {
            cn = argv[++i];
        } else if (strcmp(a, "--out-cert") == 0 && i + 1 < argc) {
            out_cert = argv[++i];
        } else if (strcmp(a, "--out-key") == 0 && i + 1 < argc) {
            out_key = argv[++i];
        } else if (strcmp(a, "--ca-cert") == 0 && i + 1 < argc) {
            ca_cert_path = argv[++i];
        } else if (strcmp(a, "--ca-key") == 0 && i + 1 < argc) {
            ca_key_path = argv[++i];
        } else if (strcmp(a, "--inspect") == 0 && i + 1 < argc) {
            inspect_path = argv[++i];
        } else if (strcmp(a, "--verify") == 0 && i + 1 < argc) {
            verify_path = argv[++i];
        } else if (strcmp(a, "--host") == 0 && i + 1 < argc) {
            verify_host = argv[++i];
        } else if (strcmp(a, "--days") == 0 && i + 1 < argc) {
            if (!parse_u32_days(argv[++i], &days)) {
                (void)fprintf(stderr, "certgen: invalid --days\n");
                free(sans);
                return 1;
            }
        } else if (strcmp(a, "--san") == 0 && i + 1 < argc) {
            const char *sp = argv[++i];

            if (san_count >= TLS_MAX_SANS || !tls_parse_san_spec(sp, &sans[san_count])) {
                (void)fprintf(stderr, "certgen: invalid --san '%s'\n", sp);
                free(sans);
                return 1;
            }
            ++san_count;
        } else {
            print_usage();
            free(sans);
            return 1;
        }
    }

    if (inspect_path != NULL) {
        free(sans);
        return cmd_inspect(inspect_path);
    }
    if (verify_path != NULL) {
        free(sans);
        return cmd_verify(verify_path, ca_cert_path, verify_host, check_time);
    }
    if (cn == NULL || out_cert == NULL || out_key == NULL) {
        print_usage();
        free(sans);
        return 1;
    }
    if ((ca_cert_path != NULL) != (ca_key_path != NULL)) {
        (void)fprintf(stderr, "certgen: --ca-cert and --ca-key must be specified together\n");
        free(sans);
        return 1;
    }

    uint8_t seed[32], subj_pk[32], subj_sk[64];
    uint8_t ca_pk[32], ca_sk[64];
    struct tls_cert_bundle ca_bundle = {0};
    uint8_t *der = (uint8_t *)malloc(TLS_MAX_CERT_DER);
    int rc = 1;

    if (der == NULL) {
        goto done;
    }
    if (!ssh_random_bytes(seed, sizeof(seed)) || !ssh_ed25519_keypair(subj_pk, subj_sk, seed)) {
        (void)fprintf(stderr, "certgen: key generation failed\n");
        goto done;
    }
    const struct tls_x509_cert *issuer_cert = NULL;
    const uint8_t *issuer_sk = subj_sk;

    if (ca_cert_path != NULL) {
        if (!tls_pem_load_certs(ca_cert_path, 1U, &ca_bundle)
            || !tls_pem_load_pkcs8_ed25519_key(ca_key_path, ca_pk, ca_sk, true)) {
            (void)fprintf(stderr, "certgen: failed to load CA cert/key\n");
            goto done;
        }
        if (!ssh_ct_eq(ca_pk, ca_bundle.certs[0].pubkey, 32U)) {
            (void)fprintf(stderr, "certgen: CA key does not match CA certificate\n");
            goto done;
        }
        issuer_cert = &ca_bundle.certs[0];
        issuer_sk = ca_sk;
    }

    int64_t now = (int64_t)time(NULL);
    /* Support both real wall clocks (5-minute skew margin) and fresh 1970 epoch clocks across reboot */
    int64_t not_before = (now >= 86400) ? (now - 300) : 0;
    int64_t not_after = now + (int64_t)days * 86400;

    struct tls_certgen_spec spec;

    memset(&spec, 0, sizeof(spec));
    spec.cn = cn;
    spec.is_ca = is_ca;
    spec.sans = sans;
    spec.san_count = san_count;
    spec.issuer_cert = issuer_cert;
    spec.issuer_sk = issuer_sk;
    spec.subject_pk = subj_pk;
    spec.not_before = not_before;
    spec.not_after = not_after;

    size_t der_len = 0U;

    if (!tls_x509_build_ed25519_cert(&spec, der, TLS_MAX_CERT_DER, &der_len)) {
        (void)fprintf(stderr, "certgen: failed to build X.509v3 certificate\n");
        goto done;
    }
    if (!tls_pem_write_pkcs8_ed25519_key(out_key, seed)
        || !tls_pem_write_cert(out_cert, der, der_len)) {
        (void)fprintf(stderr, "certgen: failed to write output PEM files\n");
        goto done;
    }
    if (!quiet) {
        char fp[96];

        tls_x509_fingerprint_sha256(der, der_len, fp);
        (void)printf("generated %s cert CN=%s SHA256:%s\n", is_ca ? "CA" : "leaf", cn, fp);
    }
    rc = 0;

done:
    ssh_zero_mem(seed, sizeof(seed));
    ssh_zero_mem(subj_sk, sizeof(subj_sk));
    ssh_zero_mem(ca_sk, sizeof(ca_sk));
    tls_cert_bundle_free(&ca_bundle);
    free(der);
    free(sans);
    return rc;
}

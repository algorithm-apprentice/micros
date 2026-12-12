#ifndef MICROS_USER_POSIX_NET_UTILS_TLS_H
#define MICROS_USER_POSIX_NET_UTILS_TLS_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Linked pure-POSIX constant-time primitives from user/posix_ssh/ssh_{hash,curve25519}.c */
#ifndef MICROS_USER_POSIX_SSH_CRYPTO_H
struct ssh_sha256_ctx {
    uint32_t state[8];
    uint64_t total_len;
    uint8_t buf[64];
    size_t buf_len;
};
#endif

void ssh_zero_mem(void *p, size_t n);
bool ssh_ct_eq(const uint8_t *a, const uint8_t *b, size_t n);
bool ssh_random_bytes(uint8_t *out, size_t len);
void ssh_sha256_init(struct ssh_sha256_ctx *ctx);
void ssh_sha256_update(struct ssh_sha256_ctx *ctx, const uint8_t *data, size_t len);
void ssh_sha256_final(struct ssh_sha256_ctx *ctx, uint8_t out[32]);
void ssh_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
bool ssh_aead_chacha20_poly1305_seal(
    const uint8_t key[32],
    const uint8_t nonce[12],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *pt,
    size_t pt_len,
    uint8_t *ct,
    uint8_t tag[16]
);
bool ssh_aead_chacha20_poly1305_open(
    const uint8_t key[32],
    const uint8_t nonce[12],
    const uint8_t *aad,
    size_t aad_len,
    const uint8_t *ct,
    size_t ct_len,
    const uint8_t tag[16],
    uint8_t *pt
);
bool ssh_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
bool ssh_x25519_base(uint8_t out[32], const uint8_t scalar[32]);
bool ssh_ed25519_keypair(uint8_t pk[32], uint8_t sk[64], const uint8_t seed[32]);
bool ssh_ed25519_sign(uint8_t sig[64], const uint8_t *msg, size_t msg_len, const uint8_t sk[64]);
bool ssh_ed25519_verify(const uint8_t sig[64], const uint8_t *msg, size_t msg_len, const uint8_t pk[32]);
size_t ssh_b64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap, bool pad);
bool ssh_b64_decode(const char *in, size_t in_len, uint8_t *out, size_t out_cap, size_t *out_len);

enum {
    TLS_VERSION_1_2 = 0x0303,
    TLS_VERSION_1_3 = 0x0304,

    TLS_CIPHER_CHACHA20_POLY1305_SHA256 = 0x1303,
    TLS_GROUP_X25519 = 0x001d,
    TLS_SIG_ED25519 = 0x0807,

    TLS_REC_CHANGE_CIPHER_SPEC = 20,
    TLS_REC_ALERT = 21,
    TLS_REC_HANDSHAKE = 22,
    TLS_REC_APPLICATION_DATA = 23,

    TLS_HS_CLIENT_HELLO = 1,
    TLS_HS_SERVER_HELLO = 2,
    TLS_HS_NEW_SESSION_TICKET = 4,
    TLS_HS_ENCRYPTED_EXTENSIONS = 8,
    TLS_HS_CERTIFICATE = 11,
    TLS_HS_CERTIFICATE_VERIFY = 15,
    TLS_HS_FINISHED = 20,
    TLS_HS_KEY_UPDATE = 24,

    TLS_EXT_SERVER_NAME = 0x0000,
    TLS_EXT_SUPPORTED_GROUPS = 0x000a,
    TLS_EXT_SIGNATURE_ALGORITHMS = 0x000d,
    TLS_EXT_ALPN = 0x0010,
    TLS_EXT_SUPPORTED_VERSIONS = 0x002b,
    TLS_EXT_KEY_SHARE = 0x0033,

    TLS_ALERT_WARNING = 1,
    TLS_ALERT_FATAL = 2,
    TLS_ALERT_CLOSE_NOTIFY = 0,
    TLS_ALERT_UNEXPECTED_MESSAGE = 10,
    TLS_ALERT_BAD_RECORD_MAC = 20,
    TLS_ALERT_RECORD_OVERFLOW = 22,
    TLS_ALERT_HANDSHAKE_FAILURE = 40,
    TLS_ALERT_BAD_CERTIFICATE = 42,
    TLS_ALERT_UNSUPPORTED_CERTIFICATE = 43,
    TLS_ALERT_CERTIFICATE_EXPIRED = 45,
    TLS_ALERT_ILLEGAL_PARAMETER = 47,
    TLS_ALERT_UNKNOWN_CA = 48,
    TLS_ALERT_DECODE_ERROR = 50,
    TLS_ALERT_DECRYPT_ERROR = 51,
    TLS_ALERT_PROTOCOL_VERSION = 70,
    TLS_ALERT_INTERNAL_ERROR = 80,
    TLS_ALERT_MISSING_EXTENSION = 109,
    TLS_ALERT_UNSUPPORTED_EXTENSION = 110,

    TLS_MAX_PLAINTEXT = 16384,
    TLS_MAX_CIPHERTEXT = 16384 + 256,
    TLS_MAX_CERT_DER = 4096,
    TLS_MAX_CHAIN = 4,
    TLS_MAX_TRUST_ROOTS = 16,
    TLS_MAX_SANS = 16,
    TLS_MAX_SAN_STR = 128,

    TLS_KU_DIGITAL_SIGNATURE = 0x0001,
    TLS_KU_KEY_CERT_SIGN = 0x0020,
    TLS_KU_CRL_SIGN = 0x0040,
};

/* ==================== HKDF / TLS 1.3 Key Schedule ==================== */

void tls_hmac_sha256(
    const uint8_t *key,
    size_t key_len,
    const uint8_t *msg,
    size_t msg_len,
    uint8_t out[32]
);

void tls_hkdf_extract(
    const uint8_t *salt,
    size_t salt_len,
    const uint8_t *ikm,
    size_t ikm_len,
    uint8_t prk[32]
);

bool tls_hkdf_expand(
    const uint8_t prk[32],
    const uint8_t *info,
    size_t info_len,
    uint8_t *okm,
    size_t okm_len
);

bool tls_hkdf_expand_label(
    const uint8_t secret[32],
    const char *label,
    const uint8_t *context,
    size_t context_len,
    uint8_t *out,
    size_t out_len
);

bool tls_derive_secret(
    const uint8_t secret[32],
    const char *label,
    const uint8_t transcript_hash[32],
    uint8_t out[32]
);

bool tls_derive_traffic_keys(
    const uint8_t traffic_secret[32],
    uint8_t key_out[32],
    uint8_t iv_out[12]
);

/* ==================== X.509v3 / PKCS#8 Ed25519 PKI ==================== */

enum tls_san_kind {
    TLS_SAN_DNS = 1,
    TLS_SAN_IP4 = 2,
    TLS_SAN_IP6 = 3,
};

struct tls_san_entry {
    enum tls_san_kind kind;
    char dns[TLS_MAX_SAN_STR];
    uint8_t ip[16];
};

struct tls_x509_cert {
    uint8_t der[TLS_MAX_CERT_DER];
    size_t der_len;
    size_t tbs_off;
    size_t tbs_len;
    size_t issuer_off;
    size_t issuer_len;
    size_t subject_off;
    size_t subject_len;
    uint8_t version; /* 0=v1, 1=v2, 2=v3 */
    uint8_t serial[24];
    size_t serial_len;
    char issuer_cn[96];
    char subject_cn[96];
    int64_t not_before;
    int64_t not_after;
    uint8_t pubkey[32];
    uint8_t sig[64];
    bool has_basic_constraints;
    bool is_ca;
    bool has_pathlen;
    uint32_t pathlen;
    bool has_key_usage;
    uint32_t key_usage;
    bool has_eku;
    bool eku_server_auth;
    bool has_san_ext;
    struct tls_san_entry sans[TLS_MAX_SANS];
    size_t san_count;
};

struct tls_cert_bundle {
    struct tls_x509_cert *certs;
    size_t count;
};

bool tls_x509_parse(const uint8_t *der, size_t der_len, struct tls_x509_cert *out);
bool tls_x509_verify_sig(const struct tls_x509_cert *cert, const uint8_t issuer_pk[32]);
bool tls_x509_match_host(const struct tls_x509_cert *cert, const char *host);

bool tls_x509_verify_chain(
    const struct tls_x509_cert *chain,
    size_t chain_len,
    const struct tls_x509_cert *roots,
    size_t nroots,
    const char *hostname,
    int64_t now_unix,
    bool check_time,
    uint8_t *alert_out
);

bool tls_pem_load_certs(
    const char *path,
    size_t max_certs,
    struct tls_cert_bundle *out
);
void tls_cert_bundle_free(struct tls_cert_bundle *b);

bool tls_pem_load_pkcs8_ed25519_key(
    const char *path,
    uint8_t pk_out[32],
    uint8_t sk_out[64],
    bool enforce_mode
);

bool tls_pem_write_cert(const char *path, const uint8_t *der, size_t der_len);
bool tls_pem_write_pkcs8_ed25519_key(const char *path, const uint8_t seed[32]);

struct tls_certgen_spec {
    const char *cn;
    bool is_ca;
    const struct tls_san_entry *sans;
    size_t san_count;
    const struct tls_x509_cert *issuer_cert; /* NULL -> self-signed */
    const uint8_t *issuer_sk;                /* 64-byte Ed25519 sk; NULL -> self-signed */
    const uint8_t *subject_pk;               /* 32-byte Ed25519 pk */
    int64_t not_before;
    int64_t not_after;
};

bool tls_x509_build_ed25519_cert(
    const struct tls_certgen_spec *spec,
    uint8_t *der_out,
    size_t der_cap,
    size_t *der_len_out
);

void tls_x509_fingerprint_sha256(
    const uint8_t *der,
    size_t der_len,
    char out[96]
);

bool tls_parse_san_spec(const char *spec, struct tls_san_entry *out);

/* ==================== TLS 1.3 Connection & Record Layer ==================== */

struct tls_conn {
    int fd;
    bool is_server;
    bool handshake_done;
    bool peer_closed;
    bool local_closed;
    bool fatal_error;
    uint8_t last_alert;
    const volatile sig_atomic_t *stop_flag;

    bool tx_enc;
    bool rx_enc;
    uint8_t tx_key[32];
    uint8_t tx_iv[12];
    uint64_t tx_seq;
    uint8_t rx_key[32];
    uint8_t rx_iv[12];
    uint64_t rx_seq;

    uint8_t c_ap_secret[32];
    uint8_t s_ap_secret[32];

    char negotiated_alpn[32];
    char peer_sni[256];

    /* Heap buffers (allocated in tls_conn_init, wiped+freed in tls_conn_cleanup) */
    uint8_t *tx_buf;    /* TLS_MAX_CIPHERTEXT + 64 */
    uint8_t *rx_buf;    /* TLS_MAX_CIPHERTEXT + 64 */
    uint8_t *plain_buf; /* TLS_MAX_PLAINTEXT + 64 */
    uint8_t *app_buf;   /* TLS_MAX_PLAINTEXT */
    size_t app_off;
    size_t app_len;
    uint8_t *hs_buf;    /* Reassembly buffer for handshake messages (TLS_MAX_PLAINTEXT) */
    size_t hs_off;
    size_t hs_len;
    bool rx_saw_ccs;
};

bool tls_conn_init(struct tls_conn *c, int fd, bool is_server);
void tls_conn_cleanup(struct tls_conn *c);

bool tls_record_send(
    struct tls_conn *c,
    uint8_t content_type,
    const uint8_t *data,
    size_t len,
    int timeout_ms
);

bool tls_record_recv(
    struct tls_conn *c,
    uint8_t *content_type_out,
    size_t *len_out,
    int timeout_ms
);

void tls_send_alert(struct tls_conn *c, uint8_t level, uint8_t desc, int timeout_ms);
bool tls_apply_key_update(struct tls_conn *c, bool update_tx);

/* Handshake API */
struct tls_client_cfg {
    const char *hostname;     /* Used for SNI (if DNS) and cert SAN/CN verification */
    const char *alpn;         /* Optional, e.g. "http/1.1" */
    const struct tls_x509_cert *roots;
    size_t nroots;
    bool insecure_skip_verify;
    bool check_time;
    int64_t now_unix;
};

struct tls_server_cfg {
    const struct tls_x509_cert *chain;
    size_t chain_len;
    const uint8_t *sk; /* 64-byte Ed25519 private key */
    const char *alpn;  /* Optional, e.g. "http/1.1" */
};

bool tls_handshake_client(
    struct tls_conn *c,
    const struct tls_client_cfg *cfg,
    int timeout_ms
);

bool tls_handshake_server(
    struct tls_conn *c,
    const struct tls_server_cfg *cfg,
    int timeout_ms
);

/* Stream I/O after handshake */
ssize_t tls_read(struct tls_conn *c, void *buf, size_t cap, int timeout_ms);
ssize_t tls_write(struct tls_conn *c, const void *buf, size_t len, int timeout_ms);
bool tls_write_all(struct tls_conn *c, const void *buf, size_t len, int timeout_ms);
bool tls_shutdown(struct tls_conn *c, int timeout_ms);
bool tls_has_pending_rx(const struct tls_conn *c);

/* CLI applet: /bin/certgen */
int tls_cmd_certgen(int argc, char **argv);

#endif

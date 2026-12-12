#ifndef MICROS_USER_POSIX_SSH_PROTO_H
#define MICROS_USER_POSIX_SSH_PROTO_H

#include "user/posix_ssh/ssh_crypto.h"

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

enum {
    SSH_MSG_DISCONNECT = 1,
    SSH_MSG_IGNORE = 2,
    SSH_MSG_UNIMPLEMENTED = 3,
    SSH_MSG_DEBUG = 4,
    SSH_MSG_SERVICE_REQUEST = 5,
    SSH_MSG_SERVICE_ACCEPT = 6,
    SSH_MSG_EXT_INFO = 7,
    SSH_MSG_KEXINIT = 20,
    SSH_MSG_NEWKEYS = 21,
    SSH_MSG_KEX_ECDH_INIT = 30,
    SSH_MSG_KEX_ECDH_REPLY = 31,

    SSH_MSG_USERAUTH_REQUEST = 50,
    SSH_MSG_USERAUTH_FAILURE = 51,
    SSH_MSG_USERAUTH_SUCCESS = 52,
    SSH_MSG_USERAUTH_BANNER = 53,
    SSH_MSG_USERAUTH_PK_OK = 60,

    SSH_MSG_GLOBAL_REQUEST = 80,
    SSH_MSG_REQUEST_SUCCESS = 81,
    SSH_MSG_REQUEST_FAILURE = 82,
    SSH_MSG_CHANNEL_OPEN = 90,
    SSH_MSG_CHANNEL_OPEN_CONFIRMATION = 91,
    SSH_MSG_CHANNEL_OPEN_FAILURE = 92,
    SSH_MSG_CHANNEL_WINDOW_ADJUST = 93,
    SSH_MSG_CHANNEL_DATA = 94,
    SSH_MSG_CHANNEL_EXTENDED_DATA = 95,
    SSH_MSG_CHANNEL_EOF = 96,
    SSH_MSG_CHANNEL_CLOSE = 97,
    SSH_MSG_CHANNEL_REQUEST = 98,
    SSH_MSG_CHANNEL_SUCCESS = 99,
    SSH_MSG_CHANNEL_FAILURE = 100,

    SSH_DISCONNECT_PROTOCOL_ERROR = 2,
    SSH_DISCONNECT_KEY_EXCHANGE_FAILED = 3,
    SSH_DISCONNECT_MAC_ERROR = 5,
    SSH_DISCONNECT_BY_APPLICATION = 11,
    SSH_DISCONNECT_NO_MORE_AUTH_METHODS = 14,

    SSH_OPEN_ADMINISTRATIVELY_PROHIBITED = 1,
    SSH_OPEN_UNKNOWN_CHANNEL_TYPE = 3,
    SSH_OPEN_RESOURCE_SHORTAGE = 4,

    SSH_MAX_PACKET_LEN = 35000,
    SSH_CHAN_WINDOW_INIT = 65536,
    SSH_CHAN_MAX_PACKET = 16384,
    SSH_BANNER_MAX = 255,
    SSH_ED25519_PUBBLOB_LEN = 51,
};

#define SSH_LOCAL_BANNER "SSH-2.0-micros_0.1"

/* Cursor-based SSH wire buffer */
struct ssh_buf {
    uint8_t *data;
    size_t len;
    size_t cap;
    size_t pos;
    bool err;
};

void ssh_wbuf_init(struct ssh_buf *b, uint8_t *buf, size_t cap);
void ssh_rbuf_init(struct ssh_buf *b, const uint8_t *buf, size_t len);
void ssh_put_u8(struct ssh_buf *b, uint8_t v);
void ssh_put_bool(struct ssh_buf *b, bool v);
void ssh_put_u32(struct ssh_buf *b, uint32_t v);
void ssh_put_raw(struct ssh_buf *b, const uint8_t *p, size_t n);
void ssh_put_str(struct ssh_buf *b, const uint8_t *p, size_t n);
void ssh_put_cstr(struct ssh_buf *b, const char *s);
void ssh_put_mpint_be(struct ssh_buf *b, const uint8_t *be, size_t n);

bool ssh_get_u8(struct ssh_buf *b, uint8_t *out);
bool ssh_get_bool(struct ssh_buf *b, bool *out);
bool ssh_get_u32(struct ssh_buf *b, uint32_t *out);
bool ssh_get_str(struct ssh_buf *b, const uint8_t **ptr_out, size_t *len_out);
bool ssh_get_cstr_copy(struct ssh_buf *b, char *out, size_t out_cap);
bool ssh_namelist_has(const uint8_t *list, size_t list_len, const char *tok);

/* OpenSSH Ed25519 key serialization & parsing */
void ssh_ed25519_encode_pubblob(const uint8_t pk[32], uint8_t out[SSH_ED25519_PUBBLOB_LEN]);
bool ssh_ed25519_decode_pubblob(const uint8_t *blob, size_t len, uint8_t pk_out[32]);
void ssh_ed25519_fingerprint(const uint8_t pk[32], char out[64]);

bool ssh_write_openssh_keypair(
    const char *priv_path,
    const uint8_t pk[32],
    const uint8_t sk[64],
    const char *comment
);
bool ssh_load_openssh_privkey(
    const char *path,
    uint8_t pk_out[32],
    uint8_t sk_out[64],
    char *comment_out,
    size_t comment_cap,
    bool enforce_mode
);
bool ssh_parse_openssh_pubkey_line(
    const char *line,
    uint8_t pk_out[32],
    char *comment_out,
    size_t comment_cap
);
bool ssh_authorized_keys_match(const char *path, const uint8_t pk[32], uid_t expected_uid);

/* SSH-2 Transport Connection */
struct ssh_conn {
    int fd;
    bool is_server;
    bool encrypted_tx;
    bool encrypted_rx;
    bool strict_kex;
    bool has_session_id;
    uint32_t tx_seqno;
    uint32_t rx_seqno;
    uint64_t tx_enc_count;
    uint64_t rx_enc_count;
    const volatile sig_atomic_t *stop_flag;
    uint8_t session_id[32];
    uint8_t tx_key[64];
    uint8_t rx_key[64];
    char peer_banner[SSH_BANNER_MAX + 1];
    char local_banner[SSH_BANNER_MAX + 1];
    uint8_t *io_buf;  /* Heap-allocated SSH_MAX_PACKET_LEN + 64 wire buffer */
    uint8_t *pkt_buf; /* Heap-allocated SSH_MAX_PACKET_LEN + 64 rx payload buffer */
    uint8_t *tx_buf;  /* Heap-allocated SSH_MAX_PACKET_LEN + 64 tx plaintext buffer */
};

bool ssh_conn_init(struct ssh_conn *c, int fd, bool is_server);
void ssh_conn_cleanup(struct ssh_conn *c);
bool ssh_conn_exchange_banners(struct ssh_conn *c, int timeout_ms);
bool ssh_conn_send_packet(struct ssh_conn *c, const uint8_t *payload, size_t payload_len, int timeout_ms);
bool ssh_conn_recv_packet(struct ssh_conn *c, size_t *payload_len_out, int timeout_ms);
void ssh_conn_send_disconnect(struct ssh_conn *c, uint32_t reason, const char *desc);

/* Full curve25519-sha256 + ssh-ed25519 + chacha20-poly1305@openssh.com KEX */
bool ssh_conn_kex_server(
    struct ssh_conn *c,
    const uint8_t host_pk[32],
    const uint8_t host_sk[64],
    int timeout_ms
);
bool ssh_conn_kex_client(
    struct ssh_conn *c,
    uint8_t server_pk_out[32],
    int timeout_ms
);

/* Userauth publickey signing transcript */
bool ssh_build_pubkey_auth_sigdata(
    const uint8_t session_id[32],
    const char *user,
    const uint8_t pk[32],
    uint8_t *out,
    size_t out_cap,
    size_t *out_len
);

/* Multi-call entry points */
int ssh_cmd_keygen(int argc, char **argv);
int ssh_cmd_sshd(int argc, char **argv);
int ssh_cmd_ssh(int argc, char **argv);

#endif

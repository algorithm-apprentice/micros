#ifndef MICROS_USER_POSIX_NET_UTILS_CORE_H
#define MICROS_USER_POSIX_NET_UTILS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct nu_url {
    char host[256];
    char port[8];
    char path[512];
    bool is_ipv6_lit;
};

struct nu_http_resp_meta {
    int status_code;
    bool has_content_length;
    uint64_t content_length;
    bool is_chunked;
};

enum nu_chunk_state {
    NU_CH_SIZE = 0,
    NU_CH_SIZE_WS,
    NU_CH_SIZE_EXT,
    NU_CH_SIZE_LF,
    NU_CH_DATA,
    NU_CH_DATA_CR,
    NU_CH_DATA_LF,
    NU_CH_TRAILER_START,
    NU_CH_TRAILER_LINE,
    NU_CH_TRAILER_END_LF,
    NU_CH_DONE,
    NU_CH_ERR
};

struct nu_chunk_dec {
    enum nu_chunk_state state;
    uint64_t remaining;
    bool saw_hex;
};

const char *nu_basename_ptr(const char *path);
uint16_t nu_checksum(const uint8_t *data, size_t len);
bool nu_parse_u32_range(const char *s, uint32_t min_v, uint32_t max_v, uint32_t *out);

size_t nu_icmp4_build_echo(uint8_t *buf, size_t cap, uint16_t id, uint16_t seq, const uint8_t *payload, size_t plen);
bool nu_icmp4_parse_reply(
    const uint8_t *pkt,
    size_t len,
    uint16_t expect_id,
    uint16_t expect_seq,
    int *ttl_out,
    size_t *icmp_len_out
);
size_t nu_icmp6_build_echo(uint8_t *buf, size_t cap, uint16_t id, uint16_t seq, const uint8_t *payload, size_t plen);
bool nu_icmp6_parse_reply(
    const uint8_t *pkt,
    size_t len,
    uint16_t expect_id,
    uint16_t expect_seq,
    size_t *icmp_len_out
);

bool nu_parse_url(const char *url, struct nu_url *out);
bool nu_http_parse_headers(const char *hdr_block, size_t hdr_len, struct nu_http_resp_meta *meta_out);

void nu_chunk_dec_init(struct nu_chunk_dec *dec);
/* Decodes chunked bytes into out_buf (caller ensures out_cap >= in_len). Returns false on protocol error. */
bool nu_chunk_dec_feed(
    struct nu_chunk_dec *dec,
    const uint8_t *in_buf,
    size_t in_len,
    uint8_t *out_buf,
    size_t *out_len_out
);

int nu_cmd_ping(int argc, char **argv);
int nu_cmd_host(int argc, char **argv);
int nu_cmd_nc(int argc, char **argv);
int nu_cmd_httpget(int argc, char **argv);

#endif

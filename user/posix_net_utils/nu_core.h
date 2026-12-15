#ifndef MICROS_USER_POSIX_NET_UTILS_CORE_H
#define MICROS_USER_POSIX_NET_UTILS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

struct nu_url {
    char host[256];
    char port[8];
    char path[512];
    bool is_ipv6_lit;
    bool is_https;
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
int nu_cmd_httpd(int argc, char **argv);
int nu_cmd_rlogind(int argc, char **argv);
extern const char *nu_proc_net_root;
char *nu_read_proc_net_file(const char *leaf, size_t *len_out);
bool nu_ctl_arg_is_safe(const char *s);
int nu_write_proc_net_ctl(const char *prog, const char *cmd);
int nu_cmd_ifconfig(int argc, char **argv);
int nu_cmd_netstat(int argc, char **argv);
int nu_cmd_arp(int argc, char **argv);
int nu_cmd_route(int argc, char **argv);
int nu_cmd_fwctl(int argc, char **argv);
int nu_cmd_wg(int argc, char **argv);
extern int (*nu_setns_fn)(int ns_id, int nstype);
extern int (*nu_execvp_fn)(const char *file, char *const argv[]);
int nu_cmd_ip(int argc, char **argv);

/* RFC 1035 DNS (/bin/dig) and RFC 5905 SNTP v4 (/bin/ntpdate) */
enum {
    NU_DNS_TYPE_A = 1,
    NU_DNS_TYPE_NS = 2,
    NU_DNS_TYPE_CNAME = 5,
    NU_DNS_TYPE_PTR = 12,
    NU_DNS_TYPE_MX = 15,
    NU_DNS_TYPE_TXT = 16,
    NU_DNS_TYPE_AAAA = 28,
    NU_DNS_TYPE_ANY = 255,
    NU_DNS_MAX_RECORDS = 16,
};

struct nu_dns_record {
    char name[128];
    uint16_t type;
    uint16_t rclass;
    uint32_t ttl;
    char rdata[256];
};

struct nu_dns_resp {
    uint16_t id;
    uint8_t rcode;
    bool truncated;
    uint16_t qdcount;
    uint16_t ancount;
    uint16_t record_count;
    struct nu_dns_record records[NU_DNS_MAX_RECORDS];
};

struct nu_ntp_reply {
    uint8_t li;
    uint8_t version;
    uint8_t stratum;
    int64_t recv_unix_usec;
    int64_t xmit_unix_usec;
};

extern const char *nu_resolv_conf_path;
extern int (*nu_clock_gettime_fn)(clockid_t clk_id, struct timespec *tp);
extern int (*nu_clock_settime_fn)(clockid_t clk_id, const struct timespec *tp);

uint16_t nu_dns_type_from_str(const char *s);
const char *nu_dns_type_name(uint16_t qtype);
bool nu_dns_reverse_ipv4(const char *ipv4_str, char *out, size_t out_cap);
size_t nu_dns_build_query(
    uint8_t *buf,
    size_t cap,
    uint16_t id,
    const char *qname,
    uint16_t qtype
);
bool nu_dns_decode_name(
    const uint8_t *pkt,
    size_t pkt_len,
    size_t offset,
    size_t *next_off_out,
    char *out,
    size_t out_cap
);
bool nu_dns_parse_response(
    const uint8_t *pkt,
    size_t pkt_len,
    uint16_t expect_id,
    struct nu_dns_resp *out
);
int nu_cmd_dig(int argc, char **argv);

bool nu_ntp_build_request(uint8_t pkt[48], const struct timespec *t1);
bool nu_ntp_parse_reply(
    const uint8_t *pkt,
    size_t len,
    const uint8_t expect_orig[8],
    struct nu_ntp_reply *out
);
void nu_ntp_compute_offset(
    int64_t t1_usec,
    int64_t t2_usec,
    int64_t t3_usec,
    int64_t t4_usec,
    int64_t *offset_usec_out,
    int64_t *delay_usec_out
);
int nu_cmd_ntpdate(int argc, char **argv);

/* Shared constant-time comparison and secure buffer wipe */
bool nu_ct_eq(const char *a, const char *b);
void nu_zero_mem(void *p, size_t n);

/* Pure testable httpd helpers */
struct nu_httpd_req {
    char method[16];
    char raw_target[512];
    char path[512];
    char if_none_match[64];
    int http_minor;
    bool has_host;
    bool keep_alive;
    bool has_range;
    bool has_range_end;
    bool range_suffix;
    bool range_invalid;
    uint64_t range_start;
    uint64_t range_end;
};

int nu_httpd_decode_clean_path(const char *raw_target, char *out, size_t out_cap);
int nu_httpd_parse_request(const char *hdr, size_t len, struct nu_httpd_req *out);
const char *nu_httpd_mime_type(const char *path);
int nu_httpd_resolve_range(
    const struct nu_httpd_req *req,
    uint64_t file_size,
    uint64_t *off_out,
    uint64_t *len_out
);

/* Pure testable Telnet RFC 854 IAC + CRLF filter */
enum nu_telnet_state {
    NU_TEL_DATA = 0,
    NU_TEL_IAC,
    NU_TEL_OPT,
    NU_TEL_SB,
    NU_TEL_SB_IAC
};

struct nu_telnet_filter {
    enum nu_telnet_state state;
    bool saw_cr;
    bool saw_iac;
};

void nu_telnet_filter_init(struct nu_telnet_filter *f);
size_t nu_telnet_filter_feed(
    struct nu_telnet_filter *f,
    const uint8_t *in,
    size_t in_len,
    uint8_t *out,
    size_t out_cap
);

#endif

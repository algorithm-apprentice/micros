#include "user/posix_net_utils/nu_core.h"
#include "user/posix_net_utils/nu_tls.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum {
    NU_HTTPD_MAX_CLIENTS = 8,
    NU_HTTPD_RX_CAP = 4096,
    NU_HTTPD_TX_CAP = 2048,
    NU_HTTPD_IDLE_SECS = 15,
    NU_HTTPD_DIR_MAX = 128
};

static volatile sig_atomic_t httpd_stop_flag = 0;

static void httpd_on_signal(int sig)
{
    (void)sig;
    httpd_stop_flag = 1;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool ci_eq_n(const char *a, const char *b, size_t n)
{
    for (size_t i = 0U; i < n; ++i) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool ci_contains_token(const char *v, size_t vlen, const char *tok)
{
    size_t tlen = strlen(tok);
    size_t i = 0U;

    while (i < vlen) {
        while (i < vlen && (v[i] == ',' || v[i] == ' ' || v[i] == '\t')) ++i;
        size_t start = i;
        while (i < vlen && v[i] != ',') ++i;
        size_t end = i;
        while (end > start && (v[end - 1U] == ' ' || v[end - 1U] == '\t')) --end;
        if (end - start == tlen && ci_eq_n(v + start, tok, tlen)) {
            return true;
        }
    }
    return false;
}

int nu_httpd_decode_clean_path(const char *raw_target, char *out, size_t out_cap)
{
    if (raw_target == NULL || out == NULL || out_cap < 2U || raw_target[0] != '/') {
        return 400;
    }
    char dec[512];
    size_t dlen = 0U;

    for (const char *p = raw_target; *p != '\0' && *p != '?' && *p != '#'; ++p) {
        unsigned char ch = (unsigned char)*p;
        if (ch == '%') {
            int hi = hex_val(p[1]);
            int lo = hi >= 0 ? hex_val(p[2]) : -1;
            if (hi < 0 || lo < 0) {
                return 400;
            }
            ch = (unsigned char)((hi << 4) | lo);
            p += 2;
            if (ch == 0U) {
                return 400;
            }
        }
        if (ch < 0x20U || ch == 0x7fU) {
            return 400;
        }
        if (ch == '\\') {
            return 403;
        }
        if (dlen + 1U >= sizeof(dec)) {
            return 414;
        }
        dec[dlen++] = (char)ch;
    }
    dec[dlen] = '\0';

    size_t olen = 0U;
    out[olen++] = '/';
    size_t i = 0U;
    while (i < dlen) {
        while (i < dlen && dec[i] == '/') ++i;
        if (i >= dlen) break;
        size_t seg_start = i;
        while (i < dlen && dec[i] != '/') ++i;
        size_t seg_len = i - seg_start;

        if (seg_len == 1U && dec[seg_start] == '.') {
            continue;
        }
        if (seg_len == 2U && dec[seg_start] == '.' && dec[seg_start + 1U] == '.') {
            return 403;
        }
        if (olen > 1U) {
            if (olen + 1U >= out_cap) return 414;
            out[olen++] = '/';
        }
        if (olen + seg_len >= out_cap) {
            return 414;
        }
        memcpy(out + olen, dec + seg_start, seg_len);
        olen += seg_len;
    }
    out[olen] = '\0';
    return 0;
}

static bool parse_u64_strict(const char *s, size_t len, uint64_t *out)
{
    if (len == 0U) return false;
    uint64_t acc = 0U;
    for (size_t i = 0U; i < len; ++i) {
        if (!isdigit((unsigned char)s[i])) return false;
        uint64_t d = (uint64_t)(s[i] - '0');
        if (acc > (UINT64_MAX - d) / 10U) return false;
        acc = acc * 10U + d;
    }
    *out = acc;
    return true;
}

static void parse_range_header(const char *v, size_t vlen, struct nu_httpd_req *out)
{
    out->has_range = true;
    out->range_invalid = false;
    out->has_range_end = false;
    out->range_suffix = false;
    out->range_start = 0U;
    out->range_end = 0U;
    if (vlen < 7U || !ci_eq_n(v, "bytes=", 6U)) {
        out->range_invalid = true;
        return;
    }
    const char *spec = v + 6U;
    size_t slen = vlen - 6U;
    if (memchr(spec, ',', slen) != NULL) {
        /* Multi-range not served; fall back to full 200 per RFC 9110. */
        out->has_range = false;
        return;
    }
    const char *dash = (const char *)memchr(spec, '-', slen);
    if (dash == NULL) {
        out->range_invalid = true;
        return;
    }
    size_t llen = (size_t)(dash - spec);
    size_t rlen = slen - llen - 1U;
    if (llen == 0U && rlen == 0U) {
        out->range_invalid = true;
        return;
    }
    if (llen == 0U) {
        uint64_t suffix = 0U;
        if (!parse_u64_strict(dash + 1, rlen, &suffix) || suffix == 0U) {
            out->range_invalid = true;
            return;
        }
        out->range_suffix = true;
        out->range_end = suffix;
        out->has_range_end = true;
        return;
    }
    if (!parse_u64_strict(spec, llen, &out->range_start)) {
        out->range_invalid = true;
        return;
    }
    if (rlen > 0U) {
        if (!parse_u64_strict(dash + 1, rlen, &out->range_end)
            || out->range_end < out->range_start) {
            out->range_invalid = true;
            return;
        }
        out->has_range_end = true;
    }
}

static bool valid_header_name(const char *name, size_t len)
{
    if (len == 0U) return false;
    for (size_t i = 0U; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c <= 0x20U || c >= 0x7fU || c == ':') return false;
    }
    return true;
}

int nu_httpd_parse_request(const char *hdr, size_t len, struct nu_httpd_req *out)
{
    if (hdr == NULL || out == NULL || len == 0U) {
        return 400;
    }
    if (memchr(hdr, '\0', len) != NULL) {
        return 400;
    }
    memset(out, 0, sizeof(*out));
    const char *end = hdr + len;
    const char *nl = (const char *)memchr(hdr, '\n', len);
    const char *le = nl != NULL ? nl : end;
    if (le > hdr && le[-1] == '\r') --le;

    const char *sp1 = (const char *)memchr(hdr, ' ', (size_t)(le - hdr));
    if (sp1 == NULL || sp1 == hdr) return 400;
    size_t mlen = (size_t)(sp1 - hdr);
    if (mlen >= sizeof(out->method)) return 501;
    memcpy(out->method, hdr, mlen);
    out->method[mlen] = '\0';
    for (size_t i = 0U; i < mlen; ++i) {
        if (!isupper((unsigned char)out->method[i])) return 400;
    }

    const char *tstart = sp1 + 1;
    const char *sp2 = (const char *)memchr(tstart, ' ', (size_t)(le - tstart));
    if (sp2 == NULL || sp2 == tstart) return 400;
    size_t tlen = (size_t)(sp2 - tstart);
    if (tlen >= sizeof(out->raw_target)) return 414;
    memcpy(out->raw_target, tstart, tlen);
    out->raw_target[tlen] = '\0';

    const char *vstart = sp2 + 1;
    size_t vlen = (size_t)(le - vstart);
    if (vlen != 8U || memcmp(vstart, "HTTP/1.", 7U) != 0
        || (vstart[7] != '0' && vstart[7] != '1')) {
        return 400;
    }
    out->http_minor = vstart[7] - '0';
    out->keep_alive = (out->http_minor == 1);

    bool conn_close = false;
    bool conn_keep = false;
    const char *p = nl != NULL ? (nl + 1) : end;
    while (p < end) {
        const char *lnl = (const char *)memchr(p, '\n', (size_t)(end - p));
        const char *lle = lnl != NULL ? lnl : end;
        const char *next_p = lnl != NULL ? (lnl + 1) : end;
        if (lle > p && lle[-1] == '\r') --lle;
        size_t ll = (size_t)(lle - p);
        if (ll == 0U) break;

        const char *col = (const char *)memchr(p, ':', ll);
        if (col == NULL || !valid_header_name(p, (size_t)(col - p))) return 400;
        size_t klen = (size_t)(col - p);
        const char *val = col + 1;
        const char *ve = lle;
        while (val < ve && (*val == ' ' || *val == '\t')) ++val;
        while (ve > val && (ve[-1] == ' ' || ve[-1] == '\t')) --ve;
        size_t vl = (size_t)(ve - val);

        if (klen == 4U && ci_eq_n(p, "host", 4U)) {
            if (vl == 0U || out->has_host) return 400;
            out->has_host = true;
        } else if (klen == 10U && ci_eq_n(p, "connection", 10U)) {
            if (ci_contains_token(val, vl, "close")) conn_close = true;
            if (ci_contains_token(val, vl, "keep-alive")) conn_keep = true;
        } else if (klen == 14U && ci_eq_n(p, "content-length", 14U)) {
            uint64_t cl = 0U;
            if (!parse_u64_strict(val, vl, &cl) || cl != 0U) {
                return 400;
            }
        } else if (klen == 17U && ci_eq_n(p, "transfer-encoding", 17U)) {
            return 400;
        } else if (klen == 5U && ci_eq_n(p, "range", 5U)) {
            parse_range_header(val, vl, out);
        } else if (klen == 13U && ci_eq_n(p, "if-none-match", 13U)) {
            if (vl > 0U && vl < sizeof(out->if_none_match)) {
                memcpy(out->if_none_match, val, vl);
                out->if_none_match[vl] = '\0';
            }
        }
        p = next_p;
    }

    if (out->http_minor == 1 && !out->has_host) {
        return 400;
    }
    if (conn_close) {
        out->keep_alive = false;
    } else if (out->http_minor == 0 && conn_keep) {
        out->keep_alive = true;
    }

    if (strcmp(out->method, "GET") != 0 && strcmp(out->method, "HEAD") != 0) {
        if (strcmp(out->method, "POST") == 0 || strcmp(out->method, "PUT") == 0
            || strcmp(out->method, "DELETE") == 0 || strcmp(out->method, "OPTIONS") == 0
            || strcmp(out->method, "PATCH") == 0) {
            return 405;
        }
        return 501;
    }
    return nu_httpd_decode_clean_path(out->raw_target, out->path, sizeof(out->path));
}

const char *nu_httpd_mime_type(const char *path)
{
    if (path == NULL) return "application/octet-stream";
    const char *base = nu_basename_ptr(path);
    const char *dot = strrchr(base, '.');
    if (dot == NULL || dot[1] == '\0') return "application/octet-stream";
    const char *ext = dot + 1;
    if (strcasecmp(ext, "html") == 0 || strcasecmp(ext, "htm") == 0) return "text/html; charset=utf-8";
    if (strcasecmp(ext, "css") == 0) return "text/css; charset=utf-8";
    if (strcasecmp(ext, "js") == 0) return "application/javascript";
    if (strcasecmp(ext, "json") == 0) return "application/json";
    if (strcasecmp(ext, "txt") == 0 || strcasecmp(ext, "c") == 0 || strcasecmp(ext, "h") == 0
        || strcasecmp(ext, "md") == 0 || strcasecmp(ext, "sh") == 0 || strcasecmp(ext, "in") == 0) {
        return "text/plain; charset=utf-8";
    }
    if (strcasecmp(ext, "svg") == 0) return "image/svg+xml";
    if (strcasecmp(ext, "png") == 0) return "image/png";
    if (strcasecmp(ext, "wasm") == 0) return "application/wasm";
    return "application/octet-stream";
}

int nu_httpd_resolve_range(
    const struct nu_httpd_req *req,
    uint64_t file_size,
    uint64_t *off_out,
    uint64_t *len_out
)
{
    *off_out = 0U;
    *len_out = file_size;
    if (req == NULL || !req->has_range) {
        return 200;
    }
    if (req->range_invalid || file_size == 0U) {
        return 416;
    }
    if (req->range_suffix) {
        uint64_t n = req->range_end;
        if (n >= file_size) {
            *off_out = 0U;
            *len_out = file_size;
        } else {
            *off_out = file_size - n;
            *len_out = n;
        }
        return 206;
    }
    if (req->range_start >= file_size) {
        return 416;
    }
    uint64_t end = req->has_range_end ? req->range_end : (file_size - 1U);
    if (end >= file_size) {
        end = file_size - 1U;
    }
    *off_out = req->range_start;
    *len_out = (end - req->range_start) + 1U;
    return 206;
}

static const char *status_reason(int code)
{
    switch (code) {
    case 200: return "OK";
    case 206: return "Partial Content";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 414: return "URI Too Long";
    case 416: return "Range Not Satisfiable";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    default: return "Error";
    }
}

enum httpd_cli_state {
    HTTPD_CLI_FREE = 0,
    HTTPD_CLI_READ_REQ,
    HTTPD_CLI_SEND
};

struct httpd_client {
    enum httpd_cli_state state;
    int fd;
    int file_fd;
    bool keep_alive;
    bool head_only;
    bool count_completed;
    time_t last_active;

    char rx[NU_HTTPD_RX_CAP];
    size_t rx_len;

    char hdr[512];
    size_t hdr_len;
    size_t hdr_sent;

    char *mem_body;
    size_t mem_body_len;
    size_t mem_body_sent;

    uint64_t file_rem;
    uint8_t tx[NU_HTTPD_TX_CAP];
    size_t tx_len;
    size_t tx_sent;
};

struct httpd_server {
    int listen_fd;
    char docroot[PATH_MAX];
    size_t docroot_len;
    bool quiet;
    uint32_t max_requests;
    uint32_t completed_requests;
    struct httpd_client clients[NU_HTTPD_MAX_CLIENTS];
    struct nu_httpd_req scratch_req;
    char scratch_path[PATH_MAX];
    char scratch_real[PATH_MAX];
    char scratch_idx_join[PATH_MAX];
    char scratch_idx_real[PATH_MAX];
};

static void client_reset_response(struct httpd_client *c)
{
    if (c->file_fd >= 0) {
        (void)close(c->file_fd);
        c->file_fd = -1;
    }
    free(c->mem_body);
    c->mem_body = NULL;
    c->mem_body_len = 0U;
    c->mem_body_sent = 0U;
    c->hdr_len = 0U;
    c->hdr_sent = 0U;
    c->file_rem = 0U;
    c->tx_len = 0U;
    c->tx_sent = 0U;
    c->head_only = false;
}

static void client_close(struct httpd_client *c)
{
    client_reset_response(c);
    if (c->fd >= 0) {
        (void)close(c->fd);
        c->fd = -1;
    }
    c->state = HTTPD_CLI_FREE;
    c->rx_len = 0U;
}

static bool path_within_docroot(const struct httpd_server *srv, const char *real)
{
    if (srv->docroot_len == 1U && srv->docroot[0] == '/') {
        return real[0] == '/';
    }
    return strncmp(real, srv->docroot, srv->docroot_len) == 0
        && (real[srv->docroot_len] == '\0' || real[srv->docroot_len] == '/');
}

static void client_set_error(
    struct httpd_client *c,
    int code,
    uint64_t range_total,
    bool head_only,
    bool keep_alive
)
{
    const char *reason = status_reason(code);
    char body_buf[96];
    int blen = 0;

    client_reset_response(c);
    c->head_only = head_only;
    c->keep_alive = keep_alive && (code != 400 && code != 431 && code != 414);
    if (code != 304) {
        blen = snprintf(body_buf, sizeof(body_buf), "%d %s\n", code, reason);
        if (blen < 0) blen = 0;
        if (!head_only) {
            c->mem_body = (char *)malloc((size_t)blen + 1U);
            if (c->mem_body != NULL) {
                memcpy(c->mem_body, body_buf, (size_t)blen);
                c->mem_body[blen] = '\0';
                c->mem_body_len = (size_t)blen;
            }
        }
    }
    char extra[96];
    extra[0] = '\0';
    if (code == 405) {
        (void)snprintf(extra, sizeof(extra), "Allow: GET, HEAD\r\n");
    } else if (code == 416) {
        (void)snprintf(extra, sizeof(extra), "Content-Range: bytes */%llu\r\n",
                       (unsigned long long)range_total);
    }
    int hlen = snprintf(
        c->hdr,
        sizeof(c->hdr),
        "HTTP/1.1 %d %s\r\n"
        "Server: micros-httpd/0.1\r\n"
        "Content-Type: text/plain; charset=utf-8\r\n"
        "%s"
        "Content-Length: %zu\r\n"
        "Connection: %s\r\n"
        "\r\n",
        code,
        reason,
        extra,
        (size_t)blen,
        c->keep_alive ? "keep-alive" : "close"
    );
    c->hdr_len = hlen > 0 && (size_t)hlen < sizeof(c->hdr) ? (size_t)hlen : 0U;
    c->state = HTTPD_CLI_SEND;
}

static int cmp_str_ptr(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static bool buf_append(char **buf, size_t *len, size_t *cap, const char *s, size_t n)
{
    if (*len + n + 1U > *cap) {
        size_t ncap = *cap == 0U ? 512U : *cap * 2U;
        while (ncap < *len + n + 1U) ncap *= 2U;
        if (ncap > 65536U) return false;
        char *nb = (char *)realloc(*buf, ncap);
        if (nb == NULL) return false;
        *buf = nb;
        *cap = ncap;
    }
    memcpy(*buf + *len, s, n);
    *len += n;
    (*buf)[*len] = '\0';
    return true;
}

static bool buf_append_escaped(char **buf, size_t *len, size_t *cap, const char *s)
{
    for (const char *p = s; *p != '\0'; ++p) {
        const char *rep = NULL;
        switch (*p) {
        case '&': rep = "&amp;"; break;
        case '<': rep = "&lt;"; break;
        case '>': rep = "&gt;"; break;
        case '"': rep = "&quot;"; break;
        case '\'': rep = "&#39;"; break;
        default: break;
        }
        if (rep != NULL) {
            if (!buf_append(buf, len, cap, rep, strlen(rep))) return false;
        } else {
            if (!buf_append(buf, len, cap, p, 1U)) return false;
        }
    }
    return true;
}

static void client_serve_dir(
    struct httpd_client *c,
    const char *real_dir,
    const char *url_path,
    bool head_only,
    bool keep_alive
)
{
    DIR *dp = opendir(real_dir);
    if (dp == NULL) {
        client_set_error(c, errno == EACCES ? 403 : 404, 0U, head_only, keep_alive);
        return;
    }
    char **names = (char **)calloc(NU_HTTPD_DIR_MAX, sizeof(char *));
    if (names == NULL) {
        (void)closedir(dp);
        client_set_error(c, 500, 0U, head_only, false);
        return;
    }
    size_t count = 0U;
    struct dirent *de;
    while (count < NU_HTTPD_DIR_MAX && (de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0) continue;
        if (strcmp(de->d_name, "..") == 0 && strcmp(url_path, "/") == 0) continue;
        names[count] = strdup(de->d_name);
        if (names[count] == NULL) break;
        ++count;
    }
    (void)closedir(dp);
    if (count > 1U) {
        qsort(names, count, sizeof(char *), cmp_str_ptr);
    }

    char *html = NULL;
    size_t hlen = 0U;
    size_t hcap = 0U;
    bool ok = buf_append(&html, &hlen, &hcap, "<!doctype html><html><body><h1>Index of ", 40U)
        && buf_append_escaped(&html, &hlen, &hcap, url_path)
        && buf_append(&html, &hlen, &hcap, "</h1><ul>\n", 10U);
    bool slash_end = url_path[strlen(url_path) - 1U] == '/';
    for (size_t i = 0U; ok && i < count; ++i) {
        ok = buf_append(&html, &hlen, &hcap, "<li><a href=\"", 13U)
            && buf_append_escaped(&html, &hlen, &hcap, url_path)
            && (slash_end || buf_append(&html, &hlen, &hcap, "/", 1U))
            && buf_append_escaped(&html, &hlen, &hcap, names[i])
            && buf_append(&html, &hlen, &hcap, "\">", 2U)
            && buf_append_escaped(&html, &hlen, &hcap, names[i])
            && buf_append(&html, &hlen, &hcap, "</a></li>\n", 10U);
    }
    if (ok) {
        ok = buf_append(&html, &hlen, &hcap, "</ul></body></html>\n", 20U);
    }
    for (size_t i = 0U; i < count; ++i) free(names[i]);
    free(names);
    if (!ok) {
        free(html);
        client_set_error(c, 500, 0U, head_only, false);
        return;
    }

    client_reset_response(c);
    c->keep_alive = keep_alive;
    c->head_only = head_only;
    if (!head_only) {
        c->mem_body = html;
        c->mem_body_len = hlen;
    } else {
        free(html);
    }
    int n = snprintf(
        c->hdr,
        sizeof(c->hdr),
        "HTTP/1.1 200 OK\r\n"
        "Server: micros-httpd/0.1\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Content-Length: %zu\r\n"
        "Connection: %s\r\n"
        "\r\n",
        hlen,
        keep_alive ? "keep-alive" : "close"
    );
    c->hdr_len = n > 0 && (size_t)n < sizeof(c->hdr) ? (size_t)n : 0U;
    c->state = HTTPD_CLI_SEND;
}

static void client_dispatch_request(struct httpd_server *srv, struct httpd_client *c, size_t req_bytes)
{
    int perr = nu_httpd_parse_request(c->rx, req_bytes, &srv->scratch_req);
    if (req_bytes < c->rx_len) {
        memmove(c->rx, c->rx + req_bytes, c->rx_len - req_bytes);
        c->rx_len -= req_bytes;
    } else {
        c->rx_len = 0U;
    }

    struct nu_httpd_req *req = &srv->scratch_req;
    bool head_only = strcmp(req->method, "HEAD") == 0;
    bool keep = req->keep_alive
        && (srv->max_requests == 0U || (srv->completed_requests + 1U) < srv->max_requests);
    c->count_completed = true;

    if (perr != 0) {
        client_set_error(c, perr, 0U, head_only, false);
        return;
    }

    int jn;
    if (srv->docroot_len == 1U && srv->docroot[0] == '/') {
        jn = snprintf(srv->scratch_path, sizeof(srv->scratch_path), "%s", req->path);
    } else if (strcmp(req->path, "/") == 0) {
        jn = snprintf(srv->scratch_path, sizeof(srv->scratch_path), "%s", srv->docroot);
    } else {
        jn = snprintf(srv->scratch_path, sizeof(srv->scratch_path), "%s%s", srv->docroot, req->path);
    }
    if (jn < 0 || (size_t)jn >= sizeof(srv->scratch_path)) {
        client_set_error(c, 414, 0U, head_only, false);
        return;
    }
    if (realpath(srv->scratch_path, srv->scratch_real) == NULL) {
        client_set_error(c, errno == EACCES ? 403 : 404, 0U, head_only, keep);
        return;
    }
    if (!path_within_docroot(srv, srv->scratch_real)) {
        client_set_error(c, 403, 0U, head_only, keep);
        return;
    }
    struct stat st;
    if (stat(srv->scratch_real, &st) != 0) {
        client_set_error(c, errno == EACCES ? 403 : 404, 0U, head_only, keep);
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        int in = snprintf(
            srv->scratch_idx_join, sizeof(srv->scratch_idx_join), "%s%sindex.html",
            srv->scratch_real,
            srv->scratch_real[strlen(srv->scratch_real) - 1U] == '/' ? "" : "/"
        );
        struct stat idx_st;
        if (in > 0 && (size_t)in < sizeof(srv->scratch_idx_join)
            && realpath(srv->scratch_idx_join, srv->scratch_idx_real) != NULL
            && path_within_docroot(srv, srv->scratch_idx_real)
            && stat(srv->scratch_idx_real, &idx_st) == 0 && S_ISREG(idx_st.st_mode)) {
            memcpy(srv->scratch_real, srv->scratch_idx_real, strlen(srv->scratch_idx_real) + 1U);
            st = idx_st;
        } else {
            client_serve_dir(c, srv->scratch_real, req->path, head_only, keep);
            return;
        }
    }
    if (!S_ISREG(st.st_mode)) {
        client_set_error(c, 403, 0U, head_only, keep);
        return;
    }

    int fd = -1;
    if (!head_only) {
        fd = open(srv->scratch_real, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) {
            client_set_error(c, (errno == EACCES || errno == ELOOP) ? 403 : 404, 0U, head_only, keep);
            return;
        }
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            (void)close(fd);
            client_set_error(c, 403, 0U, head_only, keep);
            return;
        }
    }

    char etag[64];
    (void)snprintf(
        etag, sizeof(etag), "\"%llx-%llx-%llx\"",
        (unsigned long long)st.st_ino,
        (unsigned long long)st.st_size,
        (unsigned long long)st.st_mtime
    );
    if (req->if_none_match[0] != '\0'
        && (strcmp(req->if_none_match, etag) == 0 || strcmp(req->if_none_match, "*") == 0)) {
        if (fd >= 0) (void)close(fd);
        client_reset_response(c);
        c->keep_alive = keep;
        int n = snprintf(
            c->hdr, sizeof(c->hdr),
            "HTTP/1.1 304 Not Modified\r\n"
            "Server: micros-httpd/0.1\r\n"
            "ETag: %s\r\n"
            "Connection: %s\r\n"
            "\r\n",
            etag, keep ? "keep-alive" : "close"
        );
        c->hdr_len = n > 0 && (size_t)n < sizeof(c->hdr) ? (size_t)n : 0U;
        c->state = HTTPD_CLI_SEND;
        return;
    }

    uint64_t fsize = st.st_size > 0 ? (uint64_t)st.st_size : 0U;
    uint64_t off = 0U;
    uint64_t clen = fsize;
    int status = nu_httpd_resolve_range(req, fsize, &off, &clen);
    if (status == 416) {
        if (fd >= 0) (void)close(fd);
        client_set_error(c, 416, fsize, head_only, keep);
        return;
    }

    if (fd >= 0) {
        if (clen == 0U) {
            (void)close(fd);
            fd = -1;
        } else if (off > 0U && lseek(fd, (off_t)off, SEEK_SET) < 0) {
            (void)close(fd);
            client_set_error(c, 500, 0U, head_only, false);
            return;
        }
    }

    client_reset_response(c);
    c->file_fd = fd;
    c->file_rem = head_only ? 0U : clen;
    c->keep_alive = keep;
    c->head_only = head_only;

    char range_hdr[96];
    range_hdr[0] = '\0';
    if (status == 206) {
        (void)snprintf(
            range_hdr, sizeof(range_hdr),
            "Content-Range: bytes %llu-%llu/%llu\r\n",
            (unsigned long long)off,
            (unsigned long long)(off + clen - 1U),
            (unsigned long long)fsize
        );
    }
    int n = snprintf(
        c->hdr,
        sizeof(c->hdr),
        "HTTP/1.1 %d %s\r\n"
        "Server: micros-httpd/0.1\r\n"
        "Content-Type: %s\r\n"
        "ETag: %s\r\n"
        "Accept-Ranges: bytes\r\n"
        "%s"
        "Content-Length: %llu\r\n"
        "Connection: %s\r\n"
        "\r\n",
        status,
        status_reason(status),
        nu_httpd_mime_type(srv->scratch_real),
        etag,
        range_hdr,
        (unsigned long long)clen,
        keep ? "keep-alive" : "close"
    );
    c->hdr_len = n > 0 && (size_t)n < sizeof(c->hdr) ? (size_t)n : 0U;
    c->state = HTTPD_CLI_SEND;
    if (!srv->quiet) {
        (void)fprintf(stdout, "httpd: %s %s -> %d\n", req->method, req->path, status);
        (void)fflush(stdout);
    }
}

static size_t find_header_end(const char *buf, size_t len)
{
    for (size_t i = 0U; i + 1U < len; ++i) {
        if (buf[i] == '\n' && buf[i + 1U] == '\n') {
            return i + 2U;
        }
        if (i + 3U < len && buf[i] == '\r' && buf[i + 1U] == '\n'
            && buf[i + 2U] == '\r' && buf[i + 3U] == '\n') {
            return i + 4U;
        }
    }
    return 0U;
}

static void client_try_read(struct httpd_server *srv, struct httpd_client *c, time_t now)
{
    if (c->rx_len < sizeof(c->rx)) {
        ssize_t n = recv(c->fd, c->rx + c->rx_len, sizeof(c->rx) - c->rx_len, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                return;
            }
            client_close(c);
            return;
        }
        if (n == 0) {
            client_close(c);
            return;
        }
        c->rx_len += (size_t)n;
        c->last_active = now;
    }
    size_t hend = find_header_end(c->rx, c->rx_len);
    if (hend > 0U) {
        client_dispatch_request(srv, c, hend);
    } else if (c->rx_len >= sizeof(c->rx)) {
        c->count_completed = true;
        client_set_error(c, 431, 0U, false, false);
    }
}

static bool send_nonblock(int fd, const void *buf, size_t len, size_t *sent, bool *progressed)
{
    while (*sent < len) {
        ssize_t w = send(fd, (const uint8_t *)buf + *sent, len - *sent, 0);
        if (w < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                return true;
            }
            return false;
        }
        if (w == 0) {
            return false;
        }
        *sent += (size_t)w;
        *progressed = true;
    }
    return true;
}

static void client_try_send(struct httpd_server *srv, struct httpd_client *c, time_t now)
{
    bool moved = false;

    if (c->hdr_sent < c->hdr_len) {
        if (!send_nonblock(c->fd, c->hdr, c->hdr_len, &c->hdr_sent, &moved)) {
            client_close(c);
            return;
        }
        if (moved) c->last_active = now;
        if (c->hdr_sent < c->hdr_len) return;
    }
    if (c->mem_body != NULL && c->mem_body_sent < c->mem_body_len) {
        moved = false;
        if (!send_nonblock(c->fd, c->mem_body, c->mem_body_len, &c->mem_body_sent, &moved)) {
            client_close(c);
            return;
        }
        if (moved) c->last_active = now;
        if (c->mem_body_sent < c->mem_body_len) return;
    }
    while (c->tx_sent < c->tx_len || c->file_rem > 0U) {
        if (c->tx_sent == c->tx_len) {
            size_t want = c->file_rem < sizeof(c->tx) ? (size_t)c->file_rem : sizeof(c->tx);
            ssize_t r = read(c->file_fd, c->tx, want);
            if (r <= 0) {
                if (r < 0 && errno == EINTR) continue;
                client_close(c);
                return;
            }
            c->tx_len = (size_t)r;
            c->tx_sent = 0U;
            c->file_rem -= (uint64_t)r;
        }
        moved = false;
        if (!send_nonblock(c->fd, c->tx, c->tx_len, &c->tx_sent, &moved)) {
            client_close(c);
            return;
        }
        if (moved) c->last_active = now;
        if (c->tx_sent < c->tx_len) return;
    }

    if (c->count_completed) {
        ++srv->completed_requests;
        c->count_completed = false;
    }
    bool keep = c->keep_alive
        && (srv->max_requests == 0U || srv->completed_requests < srv->max_requests);
    client_reset_response(c);
    if (!keep) {
        (void)shutdown(c->fd, SHUT_WR);
        client_close(c);
        return;
    }
    c->state = HTTPD_CLI_READ_REQ;
    size_t hend = find_header_end(c->rx, c->rx_len);
    if (hend > 0U) {
        client_dispatch_request(srv, c, hend);
    }
}

static bool write_pidfile_atomic(const char *pidfile, char *tmp, size_t tmp_cap)
{
    if (pidfile == NULL || pidfile[0] == '\0') return true;
    int n = snprintf(tmp, tmp_cap, "%s.tmp.%ld", pidfile, (long)getpid());
    if (n < 0 || (size_t)n >= tmp_cap) return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    char line[32];
    int ln = snprintf(line, sizeof(line), "%ld\n", (long)getpid());
    bool ok = ln > 0 && write(fd, line, (size_t)ln) == ln;
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, pidfile) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

static int bind_listen_socket(const char *bind_addr, uint16_t port, bool ipv6, uint16_t *bound_port)
{
    int fam = ipv6 ? AF_INET6 : AF_INET;
    int fd = socket(fam, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (ipv6 && (bind_addr == NULL || strcmp(bind_addr, "::") == 0)) {
        int zero = 0;
        (void)setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof(zero));
    }

    if (!ipv6) {
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port);
        if (bind_addr == NULL || bind_addr[0] == '\0') {
            sa.sin_addr.s_addr = htonl(INADDR_ANY);
        } else if (inet_pton(AF_INET, bind_addr, &sa.sin_addr) != 1) {
            (void)close(fd);
            return -1;
        }
        if (bind(fd, (const struct sockaddr *)&sa, sizeof(sa)) != 0) {
            (void)close(fd);
            return -1;
        }
    } else {
        struct sockaddr_in6 sa6;
        memset(&sa6, 0, sizeof(sa6));
        sa6.sin6_family = AF_INET6;
        sa6.sin6_port = htons(port);
        if (bind_addr == NULL || bind_addr[0] == '\0') {
            sa6.sin6_addr = in6addr_any;
        } else if (inet_pton(AF_INET6, bind_addr, &sa6.sin6_addr) != 1) {
            (void)close(fd);
            return -1;
        }
        if (bind(fd, (const struct sockaddr *)&sa6, sizeof(sa6)) != 0) {
            (void)close(fd);
            return -1;
        }
    }
    if (listen(fd, NU_HTTPD_MAX_CLIENTS) != 0) {
        (void)close(fd);
        return -1;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    }
    if (bound_port != NULL) {
        struct sockaddr_storage ss;
        socklen_t sslen = sizeof(ss);
        if (getsockname(fd, (struct sockaddr *)&ss, &sslen) == 0) {
            if (ss.ss_family == AF_INET) {
                *bound_port = ntohs(((struct sockaddr_in *)&ss)->sin_port);
            } else if (ss.ss_family == AF_INET6) {
                *bound_port = ntohs(((struct sockaddr_in6 *)&ss)->sin6_port);
            }
        }
    }
    return fd;
}

static __attribute__((noinline)) void httpd_tls_serve_worker(
    struct httpd_server *srv,
    int cfd,
    const struct tls_cert_bundle *chain,
    uint8_t srv_sk[64]
)
{
    int fl = fcntl(cfd, F_GETFL, 0);

    if (fl >= 0) {
        (void)fcntl(cfd, F_SETFL, fl & ~O_NONBLOCK);
    }
    struct tls_conn *tc = (struct tls_conn *)calloc(1U, sizeof(*tc));

    if (tc == NULL || !tls_conn_init(tc, cfd, true)) {
        ssh_zero_mem(srv_sk, 64U);
        free(tc);
        (void)close(cfd);
        return;
    }
    tc->stop_flag = &httpd_stop_flag;
    struct tls_server_cfg scfg;

    memset(&scfg, 0, sizeof(scfg));
    scfg.chain = chain->certs;
    scfg.chain_len = chain->count;
    scfg.sk = srv_sk;
    scfg.alpn = "http/1.1";

    bool hs_ok = tls_handshake_server(tc, &scfg, 15000);

    /* Immediately erase server private key from worker address space after handshake. */
    ssh_zero_mem(srv_sk, 64U);
    if (!hs_ok) {
        tls_conn_cleanup(tc);
        free(tc);
        (void)close(cfd);
        return;
    }

    struct httpd_client *c = &srv->clients[0];

    c->state = HTTPD_CLI_READ_REQ;
    c->fd = cfd;
    c->file_fd = -1;
    c->rx_len = 0U;

    while (!httpd_stop_flag) {
        size_t hend = find_header_end(c->rx, c->rx_len);

        while (hend == 0U && !httpd_stop_flag) {
            if (c->rx_len >= sizeof(c->rx)) {
                c->count_completed = true;
                client_set_error(c, 431, 0U, false, false);
                break;
            }
            ssize_t n = tls_read(tc, c->rx + c->rx_len, sizeof(c->rx) - c->rx_len, NU_HTTPD_IDLE_SECS * 1000);

            if (n <= 0) {
                goto done;
            }
            c->rx_len += (size_t)n;
            hend = find_header_end(c->rx, c->rx_len);
        }
        if (hend > 0U) {
            client_dispatch_request(srv, c, hend);
        }
        if (c->state != HTTPD_CLI_SEND) {
            break;
        }
        bool send_ok = true;

        if (c->hdr_len > 0U && !tls_write_all(tc, c->hdr, c->hdr_len, 15000)) {
            send_ok = false;
        }
        if (send_ok && c->mem_body != NULL && c->mem_body_len > 0U
            && !tls_write_all(tc, c->mem_body, c->mem_body_len, 15000)) {
            send_ok = false;
        }
        while (send_ok && c->file_rem > 0U) {
            size_t want = c->file_rem < sizeof(c->tx) ? (size_t)c->file_rem : sizeof(c->tx);
            ssize_t r = read(c->file_fd, c->tx, want);

            if (r < 0 && errno == EINTR) continue;
            if (r <= 0 || !tls_write_all(tc, c->tx, (size_t)r, 15000)) {
                send_ok = false;
                break;
            }
            c->file_rem -= (uint64_t)r;
        }
        if (send_ok && c->count_completed) {
            ++srv->completed_requests;
            c->count_completed = false;
        }
        bool keep = send_ok && c->keep_alive
            && (srv->max_requests == 0U || srv->completed_requests < srv->max_requests);

        client_reset_response(c);
        if (!keep) {
            break;
        }
        c->state = HTTPD_CLI_READ_REQ;
    }

done:
    client_reset_response(c);
    (void)tls_shutdown(tc, 2000);
    tls_conn_cleanup(tc);
    free(tc);
    (void)shutdown(cfd, SHUT_WR);
    (void)close(cfd);
}

static __attribute__((noinline)) void run_httpd_tls_loop(
    struct httpd_server *srv,
    const struct tls_cert_bundle *chain,
    uint8_t srv_sk[64]
)
{
    pid_t workers[NU_HTTPD_MAX_CLIENTS];

    memset(workers, 0, sizeof(workers));
    uint32_t accepted = 0U;

    while (!httpd_stop_flag) {
        size_t active = 0U;

        for (;;) {
            int st = 0;
            pid_t wp = waitpid(-1, &st, WNOHANG);

            if (wp <= 0) break;
            for (size_t i = 0U; i < NU_HTTPD_MAX_CLIENTS; ++i) {
                if (workers[i] == wp) {
                    workers[i] = 0;
                    ++srv->completed_requests;
                    break;
                }
            }
        }
        for (size_t i = 0U; i < NU_HTTPD_MAX_CLIENTS; ++i) {
            if (workers[i] > 0) ++active;
        }
        bool accept_more = (srv->max_requests == 0U || accepted < srv->max_requests);

        if (!accept_more && active == 0U) {
            break;
        }
        struct pollfd pfd = {
            .fd = srv->listen_fd,
            .events = (accept_more && active < NU_HTTPD_MAX_CLIENTS) ? POLLIN : 0,
            .revents = 0
        };
        int pr = poll(&pfd, (pfd.events != 0) ? 1U : 0U, 200);

        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr > 0 && (pfd.revents & POLLIN) != 0) {
            for (;;) {
                int slot = -1;

                for (int s = 0; s < NU_HTTPD_MAX_CLIENTS; ++s) {
                    if (workers[s] <= 0) { slot = s; break; }
                }
                if (slot < 0 || (srv->max_requests > 0U && accepted >= srv->max_requests)) {
                    break;
                }
                int cfd = accept(srv->listen_fd, NULL, NULL);

                if (cfd < 0) break;
                (void)fcntl(cfd, F_SETFD, FD_CLOEXEC);
                pid_t pid = fork();

                if (pid < 0) {
                    (void)close(cfd);
                    break;
                }
                if (pid == 0) {
                    (void)close(srv->listen_fd);
                    srv->listen_fd = -1;
                    httpd_tls_serve_worker(srv, cfd, chain, srv_sk);
                    _exit(0);
                }
                (void)close(cfd);
                workers[slot] = pid;
                ++accepted;
            }
        }
    }
    for (size_t i = 0U; i < NU_HTTPD_MAX_CLIENTS; ++i) {
        if (workers[i] > 0) {
            (void)kill(workers[i], SIGTERM);
            int st = 0;

            while (waitpid(workers[i], &st, 0) < 0 && errno == EINTR) {}
        }
    }
}

int nu_cmd_httpd(int argc, char **argv)
{
    uint32_t port_u32 = 8080U;
    uint32_t max_req = 0U;
    const char *bind_addr = NULL;
    const char *docroot = ".";
    const char *pidfile = NULL;
    const char *tls_cert_path = "/etc/ssl/server.pem";
    const char *tls_key_path = "/etc/ssl/server.key";
    bool ipv6 = false;
    bool quiet = false;
    bool use_tls = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-6") == 0) {
            ipv6 = true;
        } else if (strcmp(argv[i], "-q") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "--tls") == 0) {
            use_tls = true;
        } else if (strcmp(argv[i], "--cert") == 0 && i + 1 < argc) {
            tls_cert_path = argv[++i];
            use_tls = true;
        } else if (strcmp(argv[i], "--key") == 0 && i + 1 < argc) {
            tls_key_path = argv[++i];
            use_tls = true;
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            if (!nu_parse_u32_range(argv[++i], 0U, 65535U, &port_u32)) {
                (void)fprintf(stderr, "httpd: invalid port\n");
                return 2;
            }
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            bind_addr = argv[++i];
        } else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            docroot = argv[++i];
        } else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            if (!nu_parse_u32_range(argv[++i], 0U, 1000000U, &max_req)) {
                (void)fprintf(stderr, "httpd: invalid max requests\n");
                return 2;
            }
        } else if (strcmp(argv[i], "-P") == 0 && i + 1 < argc) {
            pidfile = argv[++i];
        } else {
            (void)fprintf(
                stderr,
                "usage: httpd [-p port] [-b addr] [-d docroot] [-6] [-n max] [-P pidfile] [--tls --cert pem --key pem] [-q]\n"
            );
            return 2;
        }
    }

    struct tls_cert_bundle tls_chain = {0};
    uint8_t tls_pk[32];
    uint8_t tls_sk[64];

    memset(tls_pk, 0, sizeof(tls_pk));
    memset(tls_sk, 0, sizeof(tls_sk));
    if (use_tls) {
        if (!tls_pem_load_certs(tls_cert_path, TLS_MAX_CHAIN, &tls_chain)
            || !tls_pem_load_pkcs8_ed25519_key(tls_key_path, tls_pk, tls_sk, true)) {
            (void)fprintf(stderr, "httpd: failed to load TLS cert/key ('%s', '%s')\n", tls_cert_path, tls_key_path);
            tls_cert_bundle_free(&tls_chain);
            ssh_zero_mem(tls_sk, sizeof(tls_sk));
            return 1;
        }
        if (!ssh_ct_eq(tls_pk, tls_chain.certs[0].pubkey, 32U)) {
            (void)fprintf(stderr, "httpd: TLS private key does not match certificate\n");
            tls_cert_bundle_free(&tls_chain);
            ssh_zero_mem(tls_sk, sizeof(tls_sk));
            return 1;
        }
    }

    struct httpd_server *srv = (struct httpd_server *)calloc(1U, sizeof(*srv));
    if (srv == NULL) {
        (void)fprintf(stderr, "httpd: out of memory\n");
        tls_cert_bundle_free(&tls_chain);
        ssh_zero_mem(tls_sk, sizeof(tls_sk));
        return 1;
    }
    srv->listen_fd = -1;
    srv->quiet = quiet;
    srv->max_requests = max_req;
    for (size_t i = 0U; i < NU_HTTPD_MAX_CLIENTS; ++i) {
        srv->clients[i].fd = -1;
        srv->clients[i].file_fd = -1;
    }
    if (realpath(docroot, srv->docroot) == NULL) {
        (void)fprintf(stderr, "httpd: invalid docroot '%s'\n", docroot);
        tls_cert_bundle_free(&tls_chain);
        ssh_zero_mem(tls_sk, sizeof(tls_sk));
        free(srv);
        return 1;
    }
    struct stat dst;
    if (stat(srv->docroot, &dst) != 0 || !S_ISDIR(dst.st_mode)) {
        (void)fprintf(stderr, "httpd: docroot '%s' is not a directory\n", docroot);
        tls_cert_bundle_free(&tls_chain);
        ssh_zero_mem(tls_sk, sizeof(tls_sk));
        free(srv);
        return 1;
    }
    srv->docroot_len = strlen(srv->docroot);

    uint16_t bound_port = (uint16_t)port_u32;
    srv->listen_fd = bind_listen_socket(bind_addr, (uint16_t)port_u32, ipv6, &bound_port);
    if (srv->listen_fd < 0) {
        (void)fprintf(stderr, "httpd: bind/listen failed\n");
        tls_cert_bundle_free(&tls_chain);
        ssh_zero_mem(tls_sk, sizeof(tls_sk));
        free(srv);
        return 1;
    }

    httpd_stop_flag = 0;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    (void)sigaction(SIGPIPE, &sa, NULL);
    sa.sa_handler = httpd_on_signal;
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGINT, &sa, NULL);

    if (!write_pidfile_atomic(pidfile, srv->scratch_path, sizeof(srv->scratch_path))) {
        (void)fprintf(stderr, "httpd: failed writing pidfile\n");
        (void)close(srv->listen_fd);
        tls_cert_bundle_free(&tls_chain);
        ssh_zero_mem(tls_sk, sizeof(tls_sk));
        free(srv);
        return 1;
    }
    if (!quiet) {
        (void)fprintf(
            stdout, "httpd: listening %s:%u root=%s%s\n",
            bind_addr != NULL ? bind_addr : (ipv6 ? "::" : "0.0.0.0"),
            (unsigned)bound_port,
            srv->docroot,
            use_tls ? " tls=1.3" : ""
        );
        (void)fflush(stdout);
    }

    if (use_tls) {
        run_httpd_tls_loop(srv, &tls_chain, tls_sk);
        tls_cert_bundle_free(&tls_chain);
        ssh_zero_mem(tls_sk, sizeof(tls_sk));
        if (srv->listen_fd >= 0) {
            (void)close(srv->listen_fd);
        }
        if (pidfile != NULL && pidfile[0] != '\0') {
            (void)unlink(pidfile);
        }
        free(srv);
        return 0;
    }

    while (!httpd_stop_flag) {
        struct pollfd pfds[1 + NU_HTTPD_MAX_CLIENTS];
        int slot_map[1 + NU_HTTPD_MAX_CLIENTS];
        nfds_t nfds = 0U;
        size_t active = 0U;
        bool accept_more = (srv->max_requests == 0U || srv->completed_requests < srv->max_requests);

        for (size_t i = 0U; i < NU_HTTPD_MAX_CLIENTS; ++i) {
            if (srv->clients[i].state != HTTPD_CLI_FREE) ++active;
        }
        if (!accept_more && active == 0U) {
            break;
        }
        if (accept_more && active < NU_HTTPD_MAX_CLIENTS) {
            pfds[nfds].fd = srv->listen_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            slot_map[nfds] = -1;
            ++nfds;
        }
        for (size_t i = 0U; i < NU_HTTPD_MAX_CLIENTS; ++i) {
            struct httpd_client *c = &srv->clients[i];
            if (c->state == HTTPD_CLI_FREE) continue;
            pfds[nfds].fd = c->fd;
            pfds[nfds].events = (c->state == HTTPD_CLI_READ_REQ) ? POLLIN : POLLOUT;
            pfds[nfds].revents = 0;
            slot_map[nfds] = (int)i;
            ++nfds;
        }

        int pr = poll(pfds, nfds, 250);
        time_t now = time(NULL);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (nfds_t k = 0U; k < nfds; ++k) {
            short ev = pfds[k].revents;
            if (ev == 0) continue;
            if (slot_map[k] < 0) {
                for (;;) {
                    int free_idx = -1;
                    for (int s = 0; s < NU_HTTPD_MAX_CLIENTS; ++s) {
                        if (srv->clients[s].state == HTTPD_CLI_FREE) {
                            free_idx = s;
                            break;
                        }
                    }
                    if (free_idx < 0) break;
                    int cfd = accept(srv->listen_fd, NULL, NULL);
                    if (cfd < 0) break;
                    (void)fcntl(cfd, F_SETFD, FD_CLOEXEC);
                    int fl = fcntl(cfd, F_GETFL, 0);
                    if (fl >= 0) (void)fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
                    struct httpd_client *nc = &srv->clients[free_idx];
                    nc->state = HTTPD_CLI_READ_REQ;
                    nc->fd = cfd;
                    nc->file_fd = -1;
                    nc->rx_len = 0U;
                    nc->last_active = now;
                }
            } else {
                struct httpd_client *c = &srv->clients[slot_map[k]];
                if ((ev & POLLERR) != 0) {
                    client_close(c);
                } else if (c->state == HTTPD_CLI_READ_REQ && (ev & (POLLIN | POLLHUP)) != 0) {
                    client_try_read(srv, c, now);
                    if (c->state == HTTPD_CLI_SEND) {
                        client_try_send(srv, c, now);
                    }
                } else if (c->state == HTTPD_CLI_SEND && (ev & (POLLOUT | POLLHUP)) != 0) {
                    client_try_send(srv, c, now);
                }
            }
        }
        for (size_t i = 0U; i < NU_HTTPD_MAX_CLIENTS; ++i) {
            struct httpd_client *c = &srv->clients[i];
            if (c->state != HTTPD_CLI_FREE && now >= c->last_active
                && (now - c->last_active) >= NU_HTTPD_IDLE_SECS) {
                client_close(c);
            }
        }
    }

    for (size_t i = 0U; i < NU_HTTPD_MAX_CLIENTS; ++i) {
        if (srv->clients[i].state != HTTPD_CLI_FREE) {
            client_close(&srv->clients[i]);
        }
    }
    if (srv->listen_fd >= 0) {
        (void)close(srv->listen_fd);
    }
    if (pidfile != NULL && pidfile[0] != '\0') {
        (void)unlink(pidfile);
    }
    free(srv);
    return 0;
}

#include "servers/vfs/vfs_internal.h"

static bool perf_is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool perf_tok_next(
    const char *buf,
    size_t len,
    size_t *pos,
    const char **tok_out,
    size_t *tok_len_out
)
{
    size_t i = *pos;

    while (i < len && perf_is_ws(buf[i])) {
        ++i;
    }
    if (i >= len) {
        *pos = i;
        return false;
    }
    size_t start = i;

    while (i < len && !perf_is_ws(buf[i])) {
        unsigned char uc = (unsigned char)buf[i];

        if (uc < 0x20U || uc >= 0x7fU) {
            return false;
        }
        ++i;
    }
    *tok_out = buf + start;
    *tok_len_out = i - start;
    *pos = i;
    return true;
}

static bool perf_tok_eq(const char *tok, size_t len, const char *lit)
{
    size_t i = 0U;

    while (lit[i] != '\0') {
        if (i >= len || tok[i] != lit[i]) {
            return false;
        }
        ++i;
    }
    return i == len;
}

static bool perf_tok_prefix(
    const char *tok,
    size_t len,
    const char *prefix,
    const char **val_out,
    size_t *val_len_out
)
{
    size_t i = 0U;

    while (prefix[i] != '\0') {
        if (i >= len || tok[i] != prefix[i]) {
            return false;
        }
        ++i;
    }
    if (i >= len) {
        return false;
    }
    *val_out = tok + i;
    *val_len_out = len - i;
    return true;
}

static bool perf_parse_u64(const char *s, size_t len, uint64_t *out)
{
    uint64_t v = 0U;

    if (len == 0U || len > 20U) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        uint64_t d = (uint64_t)(s[i] - '0');

        if (v > (UINT64_MAX - d) / 10U) {
            return false;
        }
        v = v * 10U + d;
    }
    *out = v;
    return true;
}

static bool perf_parse_mode(const char *s, size_t len, uint32_t *flags_out)
{
    uint32_t mask = 0U;
    size_t i = 0U;

    if (len == 0U) {
        return false;
    }
    while (i < len) {
        size_t start = i;

        while (i < len && s[i] != ',') {
            ++i;
        }
        size_t plen = i - start;

        if (plen == 0U) {
            return false;
        }
        if (perf_tok_eq(s + start, plen, "all")) {
            mask |= MICROS_PERF_SAMPLE_ALL_MASK;
        } else if (perf_tok_eq(s + start, plen, "user")) {
            mask |= MICROS_PERF_SAMPLE_USER;
        } else if (perf_tok_eq(s + start, plen, "kernel")) {
            mask |= MICROS_PERF_SAMPLE_KERNEL;
        } else if (perf_tok_eq(s + start, plen, "idle")) {
            mask |= MICROS_PERF_SAMPLE_IDLE;
        } else {
            return false;
        }
        if (i < len) {
            if (i + 1U == len) {
                return false; /* trailing comma */
            }
            ++i;
        }
    }
    if (mask == 0U) {
        return false;
    }
    *flags_out = mask;
    return true;
}

bool vfs_perf_ctl_parse(
    const char *buf,
    size_t len,
    struct micros_perf_control_req *req_out,
    uint64_t *target_pid_out
)
{
    size_t pos = 0U;
    const char *tok = NULL;
    size_t tlen = 0U;

    if (buf == NULL || len == 0U || req_out == NULL || target_pid_out == NULL) {
        return false;
    }
    for (size_t i = 0U; i < len; ++i) {
        unsigned char uc = (unsigned char)buf[i];

        if (uc == 0U || (!perf_is_ws(buf[i]) && (uc < 0x20U || uc >= 0x7fU))) {
            return false;
        }
    }
    vfs_zero_bytes(req_out, sizeof(*req_out));
    req_out->version = MICROS_PERF_VERSION;
    *target_pid_out = 0U;

    if (!perf_tok_next(buf, len, &pos, &tok, &tlen)) {
        return false;
    }
    if (perf_tok_eq(tok, tlen, "stop")) {
        if (perf_tok_next(buf, len, &pos, &tok, &tlen)) {
            return false;
        }
        req_out->op = MICROS_PERF_CTL_STOP;
        return true;
    }
    if (perf_tok_eq(tok, tlen, "reset")) {
        if (perf_tok_next(buf, len, &pos, &tok, &tlen)) {
            return false;
        }
        req_out->op = MICROS_PERF_CTL_RESET;
        return true;
    }
    if (perf_tok_eq(tok, tlen, "crash")) {
        if (perf_tok_next(buf, len, &pos, &tok, &tlen)) {
            return false;
        }
        req_out->op = MICROS_PERF_CTL_INJECT_FAULT;
        return true;
    }
    if (!perf_tok_eq(tok, tlen, "start")) {
        return false;
    }

    bool seen_period = false;
    bool seen_pid = false;
    bool seen_mode = false;

    req_out->op = MICROS_PERF_CTL_START;
    req_out->period_ticks = 1U;
    req_out->flags = MICROS_PERF_SAMPLE_USER | MICROS_PERF_SAMPLE_KERNEL;
    req_out->target_endpoint = MICROS_ENDPOINT_ANY;

    while (perf_tok_next(buf, len, &pos, &tok, &tlen)) {
        const char *val = NULL;
        size_t vlen = 0U;

        if (perf_tok_prefix(tok, tlen, "period=", &val, &vlen)) {
            uint64_t p = 0U;

            if (
                seen_period
                || !perf_parse_u64(val, vlen, &p)
                || p < MICROS_PERF_PERIOD_MIN
                || p > MICROS_PERF_PERIOD_MAX
            ) {
                return false;
            }
            seen_period = true;
            req_out->period_ticks = (uint32_t)p;
        } else if (perf_tok_prefix(tok, tlen, "pid=", &val, &vlen)) {
            uint64_t pid = 0U;

            if (seen_pid || !perf_parse_u64(val, vlen, &pid)) {
                return false;
            }
            seen_pid = true;
            *target_pid_out = pid;
        } else if (perf_tok_prefix(tok, tlen, "mode=", &val, &vlen)) {
            uint32_t flags = 0U;

            if (seen_mode || !perf_parse_mode(val, vlen, &flags)) {
                return false;
            }
            seen_mode = true;
            req_out->flags = flags;
        } else {
            return false;
        }
    }
    return true;
}

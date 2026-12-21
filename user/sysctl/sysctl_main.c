#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "micros/mib.h"

static bool io_read_full(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0U;

    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        got += (size_t)n;
    }
    return true;
}

static bool io_write_full(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0U;

    while (sent < len) {
        ssize_t n = write(fd, p + sent, len - sent);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

static int mib_connect(void)
{
    struct sockaddr_un sun;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    if (fd < 0) {
        return -1;
    }
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    strncpy(sun.sun_path, MIB_SOCKET_PATH, sizeof(sun.sun_path) - 1U);
    if (connect(fd, (const struct sockaddr *)&sun, (socklen_t)sizeof(sun)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static bool mib_rpc(int fd, const struct mib_req *req, struct mib_resp *resp)
{
    return io_write_full(fd, req, sizeof(*req))
        && io_read_full(fd, resp, sizeof(*resp))
        && resp->magic == MIB_PROTO_MAGIC
        && resp->version == MIB_PROTO_VERSION;
}

static const char *mib_err_str(int32_t st)
{
    switch (st) {
    case MIB_ERR_PERM: return "Operation not permitted";
    case MIB_ERR_NOENT: return "No such MIB entry";
    case MIB_ERR_ACCES: return "Permission denied";
    case MIB_ERR_RANGE: return "Value out of range";
    case MIB_ERR_NOMEM: return "Buffer too small";
    default: return "Invalid argument";
    }
}

static void print_entry(const struct mib_resp *resp, bool values_only)
{
    if (!values_only) {
        (void)printf("%s = ", resp->name);
    }
    if (resp->val_type == MIB_TYPE_INT && resp->val_len == sizeof(int32_t)) {
        int32_t v = 0;

        memcpy(&v, resp->val, sizeof(v));
        (void)printf("%d\n", (int)v);
    } else if (resp->val_type == MIB_TYPE_QUAD && resp->val_len == sizeof(uint64_t)) {
        uint64_t v = 0U;

        memcpy(&v, resp->val, sizeof(v));
        (void)printf("%llu\n", (unsigned long long)v);
    } else if (resp->val_type == MIB_TYPE_STRING && resp->val_len > 0U) {
        char s[MIB_VAL_MAX];
        size_t n = resp->val_len < sizeof(s) ? resp->val_len : sizeof(s) - 1U;

        memcpy(s, resp->val, n);
        s[n] = '\0';
        (void)printf("%s\n", s);
    } else {
        (void)printf("<unknown>\n");
    }
}

static struct mib_req g_req;
static struct mib_resp g_resp;

static int do_list(int fd, const char *prefix, bool values_only)
{
    uint32_t count = 0U;

    for (uint32_t idx = 0U; idx < MIB_MAX_NODES; ++idx) {
        memset(&g_req, 0, sizeof(g_req));
        g_req.magic = MIB_PROTO_MAGIC;
        g_req.version = MIB_PROTO_VERSION;
        g_req.op = MIB_OP_LIST_AT;
        g_req.oid_len = 1U;
        g_req.oid[0] = (int32_t)idx;
        if (prefix != NULL && prefix[0] != '\0') {
            strncpy(g_req.name, prefix, sizeof(g_req.name) - 1U);
        }
        if (!mib_rpc(fd, &g_req, &g_resp)) {
            (void)fprintf(stderr, "sysctl: IPC error\n");
            return 1;
        }
        if (g_resp.status == MIB_ERR_NOENT) {
            break;
        }
        if (g_resp.status != MIB_OK) {
            (void)fprintf(stderr, "sysctl: %s: %s\n",
                          prefix != NULL ? prefix : "*", mib_err_str(g_resp.status));
            return 1;
        }
        print_entry(&g_resp, values_only);
        ++count;
    }
    if (count == 0U && prefix != NULL && prefix[0] != '\0') {
        (void)fprintf(stderr, "sysctl: top level or node '%s' is invalid\n", prefix);
        return 1;
    }
    return 0;
}

static int do_write(int fd, const char *spec, bool values_only)
{
    const char *eq = strchr(spec, '=');
    char name[MIB_NAME_MAX];
    size_t nlen;
    const char *val_str;

    if (eq == NULL || eq == spec) {
        (void)fprintf(stderr, "sysctl: invalid assignment '%s'\n", spec);
        return 2;
    }
    nlen = (size_t)(eq - spec);
    if (nlen >= sizeof(name)) {
        (void)fprintf(stderr, "sysctl: MIB name too long\n");
        return 2;
    }
    memcpy(name, spec, nlen);
    name[nlen] = '\0';
    val_str = eq + 1;

    /* Probe node type first via NAME2OID. */
    memset(&g_req, 0, sizeof(g_req));
    g_req.magic = MIB_PROTO_MAGIC;
    g_req.version = MIB_PROTO_VERSION;
    g_req.op = MIB_OP_NAME2OID;
    strncpy(g_req.name, name, sizeof(g_req.name) - 1U);
    if (!mib_rpc(fd, &g_req, &g_resp)) {
        (void)fprintf(stderr, "sysctl: IPC error\n");
        return 1;
    }
    if (g_resp.status != MIB_OK) {
        (void)fprintf(stderr, "sysctl: %s: %s\n", name, mib_err_str(g_resp.status));
        return 1;
    }

    memset(&g_req, 0, sizeof(g_req));
    g_req.magic = MIB_PROTO_MAGIC;
    g_req.version = MIB_PROTO_VERSION;
    g_req.op = MIB_OP_SET_NAME;
    strncpy(g_req.name, name, sizeof(g_req.name) - 1U);
    g_req.val_type = g_resp.val_type;
    if (g_resp.val_type == MIB_TYPE_INT) {
        char *end = NULL;
        long v;
        int32_t iv;

        errno = 0;
        v = strtol(val_str, &end, 10);
        if (
            errno != 0
            || end == val_str
            || *end != '\0'
            || v < (long)INT32_MIN
            || v > (long)INT32_MAX
        ) {
            (void)fprintf(stderr, "sysctl: %s: invalid 32-bit integer '%s'\n", name, val_str);
            return 2;
        }
        iv = (int32_t)v;
        memcpy(g_req.val, &iv, sizeof(iv));
        g_req.val_len = (uint32_t)sizeof(iv);
    } else if (g_resp.val_type == MIB_TYPE_QUAD) {
        char *end = NULL;
        unsigned long long v;
        uint64_t qv;

        if (val_str[0] < '0' || val_str[0] > '9') {
            (void)fprintf(stderr, "sysctl: %s: invalid unsigned integer '%s'\n", name, val_str);
            return 2;
        }
        errno = 0;
        v = strtoull(val_str, &end, 10);
        if (errno != 0 || end == val_str || *end != '\0') {
            (void)fprintf(stderr, "sysctl: %s: invalid unsigned integer '%s'\n", name, val_str);
            return 2;
        }
        qv = (uint64_t)v;
        memcpy(g_req.val, &qv, sizeof(qv));
        g_req.val_len = (uint32_t)sizeof(qv);
    } else if (g_resp.val_type == MIB_TYPE_STRING) {
        size_t slen = strlen(val_str);

        if (slen == 0U || slen >= MIB_VAL_MAX) {
            (void)fprintf(stderr, "sysctl: %s: invalid string value\n", name);
            return 2;
        }
        memcpy(g_req.val, val_str, slen + 1U);
        g_req.val_len = (uint32_t)(slen + 1U);
    } else {
        (void)fprintf(stderr, "sysctl: %s: unsupported type\n", name);
        return 1;
    }

    if (!mib_rpc(fd, &g_req, &g_resp)) {
        (void)fprintf(stderr, "sysctl: IPC error\n");
        return 1;
    }
    if (g_resp.status != MIB_OK) {
        (void)fprintf(stderr, "sysctl: %s: %s\n", name, mib_err_str(g_resp.status));
        return 1;
    }
    print_entry(&g_resp, values_only);
    return 0;
}

int main(int argc, char **argv)
{
    bool all = false;
    bool values_only = false;
    bool write_mode = false;
    int i = 1;
    int fd;
    int rc = 0;

    while (i < argc && argv[i][0] == '-') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        for (size_t j = 1U; argv[i][j] != '\0'; ++j) {
            if (argv[i][j] == 'a') {
                all = true;
            } else if (argv[i][j] == 'n') {
                values_only = true;
            } else if (argv[i][j] == 'w') {
                write_mode = true;
            } else {
                (void)fprintf(stderr, "usage: sysctl [-n] -a | sysctl [-n] [-w] name[=value] ...\n");
                return 2;
            }
        }
        ++i;
    }

    if (!all && i >= argc) {
        (void)fprintf(stderr, "usage: sysctl [-n] -a | sysctl [-n] [-w] name[=value] ...\n");
        return 2;
    }

    fd = mib_connect();
    if (fd < 0) {
        (void)fprintf(stderr, "sysctl: cannot connect to %s (is mibd running?)\n", MIB_SOCKET_PATH);
        return 1;
    }

    if (all) {
        rc = do_list(fd, "", values_only);
        (void)close(fd);
        return rc;
    }

    for (; i < argc; ++i) {
        int cur;

        if (write_mode || strchr(argv[i], '=') != NULL) {
            cur = do_write(fd, argv[i], values_only);
        } else {
            memset(&g_req, 0, sizeof(g_req));
            g_req.magic = MIB_PROTO_MAGIC;
            g_req.version = MIB_PROTO_VERSION;
            g_req.op = MIB_OP_GET_NAME;
            strncpy(g_req.name, argv[i], sizeof(g_req.name) - 1U);
            if (!mib_rpc(fd, &g_req, &g_resp)) {
                (void)fprintf(stderr, "sysctl: IPC error\n");
                cur = 1;
            } else if (g_resp.status == MIB_OK) {
                print_entry(&g_resp, values_only);
                cur = 0;
            } else if (g_resp.status == MIB_ERR_NOENT) {
                cur = do_list(fd, argv[i], values_only);
            } else {
                (void)fprintf(stderr, "sysctl: %s: %s\n", argv[i], mib_err_str(g_resp.status));
                cur = 1;
            }
        }
        if (cur != 0) {
            rc = cur;
        }
    }
    (void)close(fd);
    return rc;
}

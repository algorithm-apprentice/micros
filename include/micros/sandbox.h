#ifndef SANDBOX_H
#define SANDBOX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Stage N8 (ADR-0245) process sandboxing ABI:
 *   - NO_NEW_PRIVS (irreversible across fork and exec)
 *   - pledge(promises, execpromises) operation-class masks
 *   - unveil(path, permissions) monotonic filesystem path allowlists
 */

#define SANDBOX_PLEDGE_STDIO      UINT32_C(0x00000001)
#define SANDBOX_PLEDGE_RPATH      UINT32_C(0x00000002)
#define SANDBOX_PLEDGE_WPATH      UINT32_C(0x00000004)
#define SANDBOX_PLEDGE_CPATH      UINT32_C(0x00000008)
#define SANDBOX_PLEDGE_DPATH      UINT32_C(0x00000010)
#define SANDBOX_PLEDGE_TMPPATH    UINT32_C(0x00000020)
#define SANDBOX_PLEDGE_INET       UINT32_C(0x00000040)
#define SANDBOX_PLEDGE_UNIX       UINT32_C(0x00000080)
#define SANDBOX_PLEDGE_PROC       UINT32_C(0x00000100)
#define SANDBOX_PLEDGE_EXEC       UINT32_C(0x00000200)
#define SANDBOX_PLEDGE_PROT_EXEC  UINT32_C(0x00000400)
#define SANDBOX_PLEDGE_ID         UINT32_C(0x00000800)
#define SANDBOX_PLEDGE_TTY        UINT32_C(0x00001000)
#define SANDBOX_PLEDGE_FLOCK      UINT32_C(0x00002000)
#define SANDBOX_PLEDGE_FATTR      UINT32_C(0x00004000)
#define SANDBOX_PLEDGE_VMINFO     UINT32_C(0x00008000)
#define SANDBOX_PLEDGE_ADMIN      UINT32_C(0x00010000)
#define SANDBOX_PLEDGE_ERROR      UINT32_C(0x00020000)
#define SANDBOX_PLEDGE_DEFINED_MASK UINT32_C(0x0003ffff)

#define SANDBOX_FLAG_NO_NEW_PRIVS       UINT32_C(0x00000001)
#define SANDBOX_FLAG_PLEDGE_ACTIVE      UINT32_C(0x00000002)
#define SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE UINT32_C(0x00000004)
#define SANDBOX_FLAG_UNVEIL_ACTIVE      UINT32_C(0x00000008)
#define SANDBOX_FLAG_UNVEIL_LOCKED      UINT32_C(0x00000010)
#define SANDBOX_FLAG_UNVEIL_PERSIST_EXEC UINT32_C(0x00000020)
#define SANDBOX_FLAG_LDSO_BOOTSTRAP     UINT32_C(0x00000040)
#define SANDBOX_FLAG_PM_MASK \
    (SANDBOX_FLAG_NO_NEW_PRIVS \
     | SANDBOX_FLAG_PLEDGE_ACTIVE \
     | SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE \
     | SANDBOX_FLAG_LDSO_BOOTSTRAP)
#define SANDBOX_FLAG_DEFINED_MASK UINT32_C(0x0000007f)

#define SANDBOX_UNVEIL_READ   UINT8_C(0x01)
#define SANDBOX_UNVEIL_WRITE  UINT8_C(0x02)
#define SANDBOX_UNVEIL_EXEC   UINT8_C(0x04)
#define SANDBOX_UNVEIL_CREATE UINT8_C(0x08)
#define SANDBOX_UNVEIL_MASK   UINT8_C(0x0f)

#define SANDBOX_UNVEIL_FLAG_LOCK         UINT32_C(0x00000001)
#define SANDBOX_UNVEIL_FLAG_PERSIST_EXEC UINT32_C(0x00000002)
#define SANDBOX_UNVEIL_FLAG_SEAL_LDSO    UINT32_C(0x00000004)
#define SANDBOX_UNVEIL_FLAG_DEFINED_MASK \
    (SANDBOX_UNVEIL_FLAG_LOCK \
     | SANDBOX_UNVEIL_FLAG_PERSIST_EXEC \
     | SANDBOX_UNVEIL_FLAG_SEAL_LDSO)

/* Sub-operations for PM_MESSAGE_SANDBOX */
#define PM_SANDBOX_OP_GET              UINT32_C(0)
#define PM_SANDBOX_OP_SET_NO_NEW_PRIVS UINT32_C(1)
#define PM_SANDBOX_OP_PLEDGE           UINT32_C(2)
#define PM_SANDBOX_OP_KILL_SELF        UINT32_C(3)
#define PM_SANDBOX_OP_SEAL_LDSO        UINT32_C(4)

/* Modifier flags in arg1 for PM_SANDBOX_OP_SET_NO_NEW_PRIVS */
#define PM_SANDBOX_NNP_IF_NONROOT UINT32_C(0x00000001)

/* Modifier flags in arg1 for PM_SANDBOX_OP_PLEDGE */
#define PM_SANDBOX_PLEDGE_SET_CUR  UINT32_C(0x00000001)
#define PM_SANDBOX_PLEDGE_SET_EXEC UINT32_C(0x00000002)
#define PM_SANDBOX_PLEDGE_OP_MASK \
    (PM_SANDBOX_PLEDGE_SET_CUR | PM_SANDBOX_PLEDGE_SET_EXEC)

/* Sub-operations for VFS_CONTROL_SYNC_SANDBOX */
#define VFS_SYNC_SANDBOX_SET      UINT64_C(0)
#define VFS_SYNC_SANDBOX_POP_KILL UINT64_C(1)

static inline bool sandbox_tok_eq(const char *s, size_t len, const char *lit)
{
    size_t i = 0;

    while (i < len && lit[i] != '\0') {
        if (s[i] != lit[i]) {
            return false;
        }
        ++i;
    }
    return i == len && lit[i] == '\0';
}

/* Parse space- or comma-separated pledge promise list into SANDBOX_PLEDGE_* mask. */
static inline bool sandbox_parse_promises(const char *str, uint32_t *mask_out)
{
    uint32_t mask = 0U;
    const char *p = str;

    if (str == NULL || mask_out == NULL) {
        return false;
    }
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == ',' || *p == '\n' || *p == '\r') {
            ++p;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != ',' && *p != '\n' && *p != '\r') {
            ++p;
        }
        size_t len = (size_t)(p - start);
        if (sandbox_tok_eq(start, len, "stdio")) {
            mask |= SANDBOX_PLEDGE_STDIO;
        } else if (sandbox_tok_eq(start, len, "rpath")) {
            mask |= SANDBOX_PLEDGE_RPATH;
        } else if (sandbox_tok_eq(start, len, "wpath")) {
            mask |= SANDBOX_PLEDGE_WPATH;
        } else if (sandbox_tok_eq(start, len, "cpath")) {
            mask |= SANDBOX_PLEDGE_CPATH;
        } else if (sandbox_tok_eq(start, len, "dpath")) {
            mask |= SANDBOX_PLEDGE_DPATH;
        } else if (sandbox_tok_eq(start, len, "tmppath")) {
            mask |= SANDBOX_PLEDGE_TMPPATH;
        } else if (sandbox_tok_eq(start, len, "inet")) {
            mask |= SANDBOX_PLEDGE_INET;
        } else if (sandbox_tok_eq(start, len, "dns")) {
            mask |= SANDBOX_PLEDGE_INET | SANDBOX_PLEDGE_RPATH;
        } else if (sandbox_tok_eq(start, len, "unix")) {
            mask |= SANDBOX_PLEDGE_UNIX;
        } else if (sandbox_tok_eq(start, len, "proc")) {
            mask |= SANDBOX_PLEDGE_PROC;
        } else if (sandbox_tok_eq(start, len, "exec")) {
            mask |= SANDBOX_PLEDGE_EXEC;
        } else if (sandbox_tok_eq(start, len, "prot_exec")) {
            mask |= SANDBOX_PLEDGE_PROT_EXEC;
        } else if (sandbox_tok_eq(start, len, "id")) {
            mask |= SANDBOX_PLEDGE_ID;
        } else if (sandbox_tok_eq(start, len, "tty")) {
            mask |= SANDBOX_PLEDGE_TTY;
        } else if (sandbox_tok_eq(start, len, "flock")) {
            mask |= SANDBOX_PLEDGE_FLOCK;
        } else if (sandbox_tok_eq(start, len, "fattr")) {
            mask |= SANDBOX_PLEDGE_FATTR;
        } else if (sandbox_tok_eq(start, len, "vminfo")
                   || sandbox_tok_eq(start, len, "ps")) {
            mask |= SANDBOX_PLEDGE_VMINFO;
        } else if (sandbox_tok_eq(start, len, "admin")) {
            mask |= SANDBOX_PLEDGE_ADMIN;
        } else if (sandbox_tok_eq(start, len, "error")) {
            mask |= SANDBOX_PLEDGE_ERROR;
        } else {
            return false;
        }
    }
    *mask_out = mask;
    return true;
}

static inline bool sandbox_parse_unveil_perms(const char *str, uint8_t *perms_out)
{
    uint8_t perms = 0U;

    if (str == NULL || perms_out == NULL) {
        return false;
    }
    for (const char *p = str; *p != '\0'; ++p) {
        switch (*p) {
        case 'r': perms |= SANDBOX_UNVEIL_READ; break;
        case 'w': perms |= SANDBOX_UNVEIL_WRITE; break;
        case 'x': perms |= SANDBOX_UNVEIL_EXEC; break;
        case 'c': perms |= SANDBOX_UNVEIL_CREATE; break;
        default: return false;
        }
    }
    *perms_out = perms;
    return true;
}

#endif

#ifndef MICROS_SANDBOX_H
#define MICROS_SANDBOX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Stage N8 (ADR-0245) process sandboxing ABI:
 *   - NO_NEW_PRIVS (irreversible across fork and exec)
 *   - pledge(promises, execpromises) operation-class masks
 *   - unveil(path, permissions) monotonic filesystem path allowlists
 */

#define MICROS_PLEDGE_STDIO      UINT32_C(0x00000001)
#define MICROS_PLEDGE_RPATH      UINT32_C(0x00000002)
#define MICROS_PLEDGE_WPATH      UINT32_C(0x00000004)
#define MICROS_PLEDGE_CPATH      UINT32_C(0x00000008)
#define MICROS_PLEDGE_DPATH      UINT32_C(0x00000010)
#define MICROS_PLEDGE_TMPPATH    UINT32_C(0x00000020)
#define MICROS_PLEDGE_INET       UINT32_C(0x00000040)
#define MICROS_PLEDGE_UNIX       UINT32_C(0x00000080)
#define MICROS_PLEDGE_PROC       UINT32_C(0x00000100)
#define MICROS_PLEDGE_EXEC       UINT32_C(0x00000200)
#define MICROS_PLEDGE_PROT_EXEC  UINT32_C(0x00000400)
#define MICROS_PLEDGE_ID         UINT32_C(0x00000800)
#define MICROS_PLEDGE_TTY        UINT32_C(0x00001000)
#define MICROS_PLEDGE_FLOCK      UINT32_C(0x00002000)
#define MICROS_PLEDGE_FATTR      UINT32_C(0x00004000)
#define MICROS_PLEDGE_VMINFO     UINT32_C(0x00008000)
#define MICROS_PLEDGE_ADMIN      UINT32_C(0x00010000)
#define MICROS_PLEDGE_ERROR      UINT32_C(0x00020000)
#define MICROS_PLEDGE_DEFINED_MASK UINT32_C(0x0003ffff)

#define MICROS_SANDBOX_FLAG_NO_NEW_PRIVS       UINT32_C(0x00000001)
#define MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE      UINT32_C(0x00000002)
#define MICROS_SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE UINT32_C(0x00000004)
#define MICROS_SANDBOX_FLAG_UNVEIL_ACTIVE      UINT32_C(0x00000008)
#define MICROS_SANDBOX_FLAG_UNVEIL_LOCKED      UINT32_C(0x00000010)
#define MICROS_SANDBOX_FLAG_UNVEIL_PERSIST_EXEC UINT32_C(0x00000020)
#define MICROS_SANDBOX_FLAG_PM_MASK \
    (MICROS_SANDBOX_FLAG_NO_NEW_PRIVS \
     | MICROS_SANDBOX_FLAG_PLEDGE_ACTIVE \
     | MICROS_SANDBOX_FLAG_EXEC_PLEDGE_ACTIVE)
#define MICROS_SANDBOX_FLAG_DEFINED_MASK UINT32_C(0x0000003f)

#define MICROS_UNVEIL_READ   UINT8_C(0x01)
#define MICROS_UNVEIL_WRITE  UINT8_C(0x02)
#define MICROS_UNVEIL_EXEC   UINT8_C(0x04)
#define MICROS_UNVEIL_CREATE UINT8_C(0x08)
#define MICROS_UNVEIL_MASK   UINT8_C(0x0f)

#define MICROS_UNVEIL_FLAG_LOCK         UINT32_C(0x00000001)
#define MICROS_UNVEIL_FLAG_PERSIST_EXEC UINT32_C(0x00000002)
#define MICROS_UNVEIL_FLAG_DEFINED_MASK \
    (MICROS_UNVEIL_FLAG_LOCK | MICROS_UNVEIL_FLAG_PERSIST_EXEC)

/* Sub-operations for MICROS_PM_MESSAGE_SANDBOX */
#define MICROS_PM_SANDBOX_OP_GET              UINT32_C(0)
#define MICROS_PM_SANDBOX_OP_SET_NO_NEW_PRIVS UINT32_C(1)
#define MICROS_PM_SANDBOX_OP_PLEDGE           UINT32_C(2)
#define MICROS_PM_SANDBOX_OP_KILL_SELF        UINT32_C(3)

/* Modifier flags in arg1 for MICROS_PM_SANDBOX_OP_SET_NO_NEW_PRIVS */
#define MICROS_PM_SANDBOX_NNP_IF_NONROOT UINT32_C(0x00000001)

/* Modifier flags in arg1 for MICROS_PM_SANDBOX_OP_PLEDGE */
#define MICROS_PM_SANDBOX_PLEDGE_SET_CUR  UINT32_C(0x00000001)
#define MICROS_PM_SANDBOX_PLEDGE_SET_EXEC UINT32_C(0x00000002)
#define MICROS_PM_SANDBOX_PLEDGE_OP_MASK \
    (MICROS_PM_SANDBOX_PLEDGE_SET_CUR | MICROS_PM_SANDBOX_PLEDGE_SET_EXEC)

/* Sub-operations for MICROS_VFS_CONTROL_SYNC_SANDBOX */
#define MICROS_VFS_SYNC_SANDBOX_SET      UINT64_C(0)
#define MICROS_VFS_SYNC_SANDBOX_POP_KILL UINT64_C(1)

static inline bool micros_sandbox_tok_eq(const char *s, size_t len, const char *lit)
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

/* Parse space- or comma-separated pledge promise list into MICROS_PLEDGE_* mask. */
static inline bool micros_sandbox_parse_promises(const char *str, uint32_t *mask_out)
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
        if (micros_sandbox_tok_eq(start, len, "stdio")) {
            mask |= MICROS_PLEDGE_STDIO;
        } else if (micros_sandbox_tok_eq(start, len, "rpath")) {
            mask |= MICROS_PLEDGE_RPATH;
        } else if (micros_sandbox_tok_eq(start, len, "wpath")) {
            mask |= MICROS_PLEDGE_WPATH;
        } else if (micros_sandbox_tok_eq(start, len, "cpath")) {
            mask |= MICROS_PLEDGE_CPATH;
        } else if (micros_sandbox_tok_eq(start, len, "dpath")) {
            mask |= MICROS_PLEDGE_DPATH;
        } else if (micros_sandbox_tok_eq(start, len, "tmppath")) {
            mask |= MICROS_PLEDGE_TMPPATH;
        } else if (micros_sandbox_tok_eq(start, len, "inet")) {
            mask |= MICROS_PLEDGE_INET;
        } else if (micros_sandbox_tok_eq(start, len, "dns")) {
            mask |= MICROS_PLEDGE_INET | MICROS_PLEDGE_RPATH;
        } else if (micros_sandbox_tok_eq(start, len, "unix")) {
            mask |= MICROS_PLEDGE_UNIX;
        } else if (micros_sandbox_tok_eq(start, len, "proc")) {
            mask |= MICROS_PLEDGE_PROC;
        } else if (micros_sandbox_tok_eq(start, len, "exec")) {
            mask |= MICROS_PLEDGE_EXEC;
        } else if (micros_sandbox_tok_eq(start, len, "prot_exec")) {
            mask |= MICROS_PLEDGE_PROT_EXEC;
        } else if (micros_sandbox_tok_eq(start, len, "id")) {
            mask |= MICROS_PLEDGE_ID;
        } else if (micros_sandbox_tok_eq(start, len, "tty")) {
            mask |= MICROS_PLEDGE_TTY;
        } else if (micros_sandbox_tok_eq(start, len, "flock")) {
            mask |= MICROS_PLEDGE_FLOCK;
        } else if (micros_sandbox_tok_eq(start, len, "fattr")) {
            mask |= MICROS_PLEDGE_FATTR;
        } else if (micros_sandbox_tok_eq(start, len, "vminfo")
                   || micros_sandbox_tok_eq(start, len, "ps")) {
            mask |= MICROS_PLEDGE_VMINFO;
        } else if (micros_sandbox_tok_eq(start, len, "admin")) {
            mask |= MICROS_PLEDGE_ADMIN;
        } else if (micros_sandbox_tok_eq(start, len, "error")) {
            mask |= MICROS_PLEDGE_ERROR;
        } else {
            return false;
        }
    }
    *mask_out = mask;
    return true;
}

static inline bool micros_sandbox_parse_unveil_perms(const char *str, uint8_t *perms_out)
{
    uint8_t perms = 0U;

    if (str == NULL || perms_out == NULL) {
        return false;
    }
    for (const char *p = str; *p != '\0'; ++p) {
        switch (*p) {
        case 'r': perms |= MICROS_UNVEIL_READ; break;
        case 'w': perms |= MICROS_UNVEIL_WRITE; break;
        case 'x': perms |= MICROS_UNVEIL_EXEC; break;
        case 'c': perms |= MICROS_UNVEIL_CREATE; break;
        default: return false;
        }
    }
    *perms_out = perms;
    return true;
}

#endif

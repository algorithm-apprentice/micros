#include "lib/fs/memfs.h"
#include "micros/ramfs.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "memfs_test FAIL at %s:%d: %s\n",                  \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

static bool test_memfs_crud_and_sef_serialization(void)
{
    static struct memfs_state fs;
    static struct memfs_state fs2;
    static struct userfs_req req;
    static struct userfs_resp resp;
    static uint8_t ser[4096];
    size_t ser_len = 0U;
    uint64_t f_nid;

    memfs_init(&fs);

    /* MKDIR /work */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR;
    req.mode = 0755U;
    strcpy(req.path, "/work");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    /* CREATE /work/note.txt, WRITE, READ, TRUNCATE */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN;
    req.open_flags = 0x04U | 0x02U; /* CREAT | WRONLY */
    req.mode = 0644U;
    strcpy(req.path, "/work/note.txt");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    f_nid = resp.node_id;

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE;
    req.node_id = f_nid;
    req.offset = 0U;
    req.length = 12U;
    memcpy(req.data, "MEMFS_LIVE!\n", 12U);
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 12U && resp.size == 12U);

    /* Hardlink + Symlink + Rename + Setattr */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_LINK;
    strcpy(req.path, "/work/note.txt");
    strcpy(req.path2, "/work/hard.txt");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SYMLINK;
    strcpy(req.path, "/work/sym");
    strcpy(req.path2, "hard.txt");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SETATTR;
    req.node_id = f_nid;
    req.flags = USERFS_SETATTR_MODE;
    req.mode = 0600U;
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK && (resp.mode & 0777U) == 0600U);

    /* SEF Live Update serialization -> deserialize into fresh fs2! */
    CHECK(memfs_serialize(&fs, ser, sizeof(ser), &ser_len));
    CHECK(ser_len > 0U && ser_len <= 4096U);
    CHECK(memfs_deserialize(&fs2, ser, ser_len));

    /* Verify persisted file, hardlink, mode, and symlink in fs2 */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT;
    strcpy(req.path, "/work/hard.txt");
    memfs_handle_request(&fs2, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.node_id == f_nid
          && resp.nlink == 2U && (resp.mode & 0777U) == 0600U);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READ;
    req.node_id = f_nid;
    req.length = 32U;
    memfs_handle_request(&fs2, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 12U
          && memcmp(resp.data, "MEMFS_LIVE!\n", 12U) == 0);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_READLINK;
    strcpy(req.path, "/work/sym");
    memfs_handle_request(&fs2, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.length == 8U
          && memcmp(resp.data, "hard.txt", 8U) == 0);

    /* RENAME + UNLINK + RMDIR */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RENAME;
    strcpy(req.path, "/work/note.txt");
    strcpy(req.path2, "/renamed.txt");
    memfs_handle_request(&fs2, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RMDIR;
    strcpy(req.path, "/work");
    memfs_handle_request(&fs2, &req, &resp);
    CHECK(resp.status == USERFS_ERR_NOTEMPTY);

    /* Corrupt serialization rejected */
    ser[0] ^= 0xffU;
    CHECK(!memfs_deserialize(&fs2, ser, ser_len));

    /* Non-root DAC enforcement: unprivileged uid=1000 cannot create/truncate/chmod/unlink root files */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN; req.uid = 1000U; req.gid = 1000U;
    req.open_flags = USERFS_OPEN_WRITE | USERFS_OPEN_CREATE; req.mode = 0644U;
    strcpy(req.path, "/evil.txt");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN; req.uid = 1000U; req.gid = 1000U;
    req.open_flags = USERFS_OPEN_WRITE | USERFS_OPEN_TRUNC;
    strcpy(req.path, "/work/note.txt");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);
    /* Verify file was NOT truncated */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT; strcpy(req.path, "/work/note.txt");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size > 0U);

    /* SETATTR with USERFS_FLAG_NOFOLLOW + ATIME must NOT wipe mode bits */
    {
        uint32_t saved_mode = resp.mode;

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_SETATTR;
        req.flags = USERFS_FLAG_NOFOLLOW | USERFS_SETATTR_ATIME;
        req.atime_sec = 1700001234;
        strcpy(req.path, "/work/note.txt");
        memfs_handle_request(&fs, &req, &resp);
        CHECK(resp.status == USERFS_OK && resp.mode == saved_mode);
    }

    /* RENAME cycle rejected & empty-dir replacement decrements parent nlink */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR; req.mode = 0755U; strcpy(req.path, "/work/nested");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_RENAME; strcpy(req.path, "/work"); strcpy(req.path2, "/work/nested/work");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_ERR_INVAL);

    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR; req.mode = 0755U; strcpy(req.path, "/work/d1");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR; req.mode = 0755U; strcpy(req.path, "/work/d2");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    {
        uint32_t before_nlink;

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_STAT; strcpy(req.path, "/work");
        memfs_handle_request(&fs, &req, &resp);
        before_nlink = resp.nlink;

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_RENAME; strcpy(req.path, "/work/d1"); strcpy(req.path2, "/work/d2");
        memfs_handle_request(&fs, &req, &resp);
        CHECK(resp.status == USERFS_OK);

        memset(&req, 0, sizeof(req));
        req.op = USERFS_OP_STAT; strcpy(req.path, "/work");
        memfs_handle_request(&fs, &req, &resp);
        CHECK(resp.status == USERFS_OK && resp.nlink == before_nlink - 1U);
    }

    /* Zero-length WRITE at high offset does not corrupt size */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_WRITE; req.node_id = f_nid; req.offset = 999999U; req.length = 0U;
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.size < 16384U);

    /* Symlink traversal enforces X_OK on 0700 dir, while root chown inside 0700 dir succeeds */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_MKDIR; req.mode = 0700U; strcpy(req.path, "/priv");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN; req.open_flags = USERFS_OPEN_WRITE | USERFS_OPEN_CREATE;
    req.mode = 0644U; strcpy(req.path, "/priv/secret.txt");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SYMLINK; strcpy(req.path, "/pub_link"); strcpy(req.path2, "/priv/secret.txt");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK);
    /* Non-root following /pub_link into 0700 /priv must get EACCES */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_STAT; req.uid = 1000U; req.gid = 1000U; strcpy(req.path, "/pub_link");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_OPEN; req.uid = 1000U; req.gid = 1000U;
    req.open_flags = USERFS_OPEN_READ; strcpy(req.path, "/pub_link");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_ERR_ACCESS);
    /* Root chown("/priv/secret.txt", 1000, 1000) succeeds despite /priv being 0700 */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_SETATTR; req.flags = USERFS_SETATTR_UID | USERFS_SETATTR_GID;
    req.uid = 1000U; req.gid = 1000U; strcpy(req.path, "/priv/secret.txt");
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.uid == 1000U && resp.gid == 1000U);

    /* Path-based USERFS_OP_TRUNCATE returns canonical resp.node_id + new size */
    memset(&req, 0, sizeof(req));
    req.op = USERFS_OP_TRUNCATE;
    strcpy(req.path, "/priv/secret.txt");
    req.offset = 3U;
    memfs_handle_request(&fs, &req, &resp);
    CHECK(resp.status == USERFS_OK && resp.node_id != 0U && resp.size == 3U);

    return true;
}

int main(void)
{
    if (!test_memfs_crud_and_sef_serialization()) {
        return 1;
    }
    printf("memfs_test: PASS\n");
    return 0;
}

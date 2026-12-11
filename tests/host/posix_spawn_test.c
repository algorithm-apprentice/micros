#include "lib/posix/posix_core.h"
#include "lib/posix/posix_spawn_core.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return 1; \
        } \
    } while (0)

static int test_spawnattr_core(void)
{
    struct micros_spawn_attr_core attr;
    short flags = -1;
    int64_t pg = -1;
    uint64_t sd = 1;
    uint64_t sm = 1;

    CHECK(micros_spawn_attr_init(NULL) == MICROS_POSIX_EINVAL);
    CHECK(micros_spawn_attr_destroy(NULL) == MICROS_POSIX_EINVAL);
    CHECK(micros_spawn_attr_init(&attr) == 0);

    CHECK(micros_spawn_attr_getflags(&attr, &flags) == 0 && flags == 0);
    CHECK(micros_spawn_attr_getpgroup(&attr, &pg) == 0 && pg == 0);
    CHECK(micros_spawn_attr_getsigdefault(&attr, &sd) == 0 && sd == 0);
    CHECK(micros_spawn_attr_getsigmask(&attr, &sm) == 0 && sm == 0);

    CHECK(micros_spawn_attr_getflags(&attr, NULL) == MICROS_POSIX_EINVAL);
    CHECK(micros_spawn_attr_getpgroup(&attr, NULL) == MICROS_POSIX_EINVAL);
    CHECK(micros_spawn_attr_getsigdefault(&attr, NULL) == MICROS_POSIX_EINVAL);
    CHECK(micros_spawn_attr_getsigmask(&attr, NULL) == MICROS_POSIX_EINVAL);

    /* Valid flag combinations including Issue 8 POSIX_SPAWN_SETSID. */
    CHECK(micros_spawn_attr_setflags(
        &attr,
        (short)(MICROS_SPAWN_FLAG_RESETIDS | MICROS_SPAWN_FLAG_SETPGROUP
            | MICROS_SPAWN_FLAG_SETSIGDEF | MICROS_SPAWN_FLAG_SETSIGMASK
            | MICROS_SPAWN_FLAG_SETSID)
    ) == 0);
    CHECK(micros_spawn_attr_getflags(&attr, &flags) == 0
        && flags == (short)MICROS_SPAWN_FLAG_DEFINED_MASK);

    /* Unknown / negative flag bits rejected. */
    CHECK(micros_spawn_attr_setflags(&attr, 0x20) == MICROS_POSIX_EINVAL);
    CHECK(micros_spawn_attr_setflags(&attr, -1) == MICROS_POSIX_EINVAL);

    /* Process group & signal sets. */
    CHECK(micros_spawn_attr_setpgroup(&attr, -1) == MICROS_POSIX_EINVAL);
    CHECK(micros_spawn_attr_setpgroup(&attr, 42) == 0);
    CHECK(micros_spawn_attr_getpgroup(&attr, &pg) == 0 && pg == 42);

    CHECK(micros_spawn_attr_setsigdefault(&attr, UINT64_C(0x102)) == 0);
    CHECK(micros_spawn_attr_getsigdefault(&attr, &sd) == 0 && sd == UINT64_C(0x102));

    CHECK(micros_spawn_attr_setsigmask(&attr, UINT64_C(0x408)) == 0);
    CHECK(micros_spawn_attr_getsigmask(&attr, &sm) == 0 && sm == UINT64_C(0x408));

    CHECK(micros_spawn_attr_destroy(&attr) == 0);
    return 0;
}

static int test_file_actions_core(void)
{
    struct micros_spawn_actions_core fa;
    char path_buf[32] = "/tmp/initial.txt";
    char dir_buf[32] = "/tmp/subdir";

    CHECK(micros_spawn_actions_init(NULL) == MICROS_POSIX_EINVAL);
    CHECK(micros_spawn_actions_destroy(NULL) == MICROS_POSIX_EINVAL);
    CHECK(micros_spawn_actions_init(&fa) == 0);
    CHECK(fa.count == 0U && fa.actions == NULL);

    /* Boundary and NULL checks. */
    CHECK(micros_spawn_actions_addclose(&fa, -1, 64) == MICROS_POSIX_EBADF);
    CHECK(micros_spawn_actions_addclose(&fa, 64, 64) == MICROS_POSIX_EBADF);
    CHECK(micros_spawn_actions_adddup2(&fa, -1, 1, 64) == MICROS_POSIX_EBADF);
    CHECK(micros_spawn_actions_adddup2(&fa, 1, 64, 64) == MICROS_POSIX_EBADF);
    CHECK(micros_spawn_actions_addopen(&fa, 3, NULL, 0, 0644, 64) == MICROS_POSIX_EINVAL);
    CHECK(micros_spawn_actions_addopen(&fa, 64, "/x", 0, 0644, 64) == MICROS_POSIX_EBADF);
    CHECK(micros_spawn_actions_addchdir(&fa, NULL) == MICROS_POSIX_EINVAL);
    CHECK(micros_spawn_actions_addfchdir(&fa, -1, 64) == MICROS_POSIX_EBADF);
    CHECK(micros_spawn_actions_addfchdir(&fa, 64, 64) == MICROS_POSIX_EBADF);

    /* Append all 5 action kinds + verify deep-copy of paths and growth past initial capacity (8). */
    CHECK(micros_spawn_actions_addopen(&fa, 3, path_buf, 0x42, 0640, 64) == 0);
    CHECK(micros_spawn_actions_adddup2(&fa, 3, 1, 64) == 0);
    CHECK(micros_spawn_actions_addclose(&fa, 3, 64) == 0);
    CHECK(micros_spawn_actions_addchdir(&fa, dir_buf) == 0);
    CHECK(micros_spawn_actions_addfchdir(&fa, 7, 64) == 0);

    /* Mutate caller strings after addopen/addchdir -> retained copies stay intact! */
    strcpy(path_buf, "MUTATED");
    strcpy(dir_buf, "MUTATED");

    for (int i = 0; i < 10; ++i) {
        CHECK(micros_spawn_actions_addclose(&fa, 10 + i, 64) == 0);
    }
    CHECK(fa.count == 15U && fa.capacity >= 15U);
    CHECK(fa.actions[0].kind == MICROS_SPAWN_ACT_OPEN
        && fa.actions[0].fd == 3 && fa.actions[0].oflag == 0x42 && fa.actions[0].mode == 0640
        && strcmp(fa.actions[0].path, "/tmp/initial.txt") == 0);
    CHECK(fa.actions[1].kind == MICROS_SPAWN_ACT_DUP2
        && fa.actions[1].fd == 3 && fa.actions[1].newfd == 1);
    CHECK(fa.actions[2].kind == MICROS_SPAWN_ACT_CLOSE && fa.actions[2].fd == 3);
    CHECK(fa.actions[3].kind == MICROS_SPAWN_ACT_CHDIR
        && strcmp(fa.actions[3].path, "/tmp/subdir") == 0);
    CHECK(fa.actions[4].kind == MICROS_SPAWN_ACT_FCHDIR && fa.actions[4].fd == 7);

    /* Reference tracking for safe error-pipe relocation. */
    CHECK(micros_spawn_actions_references_fd(&fa, 1));
    CHECK(micros_spawn_actions_references_fd(&fa, 3));
    CHECK(micros_spawn_actions_references_fd(&fa, 7));
    CHECK(micros_spawn_actions_references_fd(&fa, 19));
    CHECK(!micros_spawn_actions_references_fd(&fa, 0));
    CHECK(!micros_spawn_actions_references_fd(&fa, 63));
    CHECK(!micros_spawn_actions_references_fd(&fa, -1));

    CHECK(micros_spawn_actions_destroy(&fa) == 0);
    CHECK(fa.count == 0U && fa.capacity == 0U && fa.actions == NULL);
    return 0;
}

static int test_path_candidate_formatter(void)
{
    char buf[32];

    CHECK(micros_spawn_format_path_candidate("/bin", 4, "sh", buf, sizeof(buf)));
    CHECK(strcmp(buf, "/bin/sh") == 0);

    CHECK(micros_spawn_format_path_candidate("/bin/", 5, "sh", buf, sizeof(buf)));
    CHECK(strcmp(buf, "/bin/sh") == 0);

    CHECK(micros_spawn_format_path_candidate("", 0, "tool", buf, sizeof(buf)));
    CHECK(strcmp(buf, "./tool") == 0);

    CHECK(!micros_spawn_format_path_candidate("/bin", 4, "", buf, sizeof(buf)));
    CHECK(!micros_spawn_format_path_candidate("/very/long/directory/prefix", 27, "progname", buf, sizeof(buf)));
    return 0;
}

int main(void)
{
    if (test_spawnattr_core() != 0) {
        return 1;
    }
    if (test_file_actions_core() != 0) {
        return 1;
    }
    if (test_path_candidate_formatter() != 0) {
        return 1;
    }
    printf("posix_spawn_test: PASS\n");
    return 0;
}

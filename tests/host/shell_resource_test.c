#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "tests/qemu/elf_spawn_resources.h"

#define EXPECT_TRUE(expression) \
    do { \
        if (!(expression)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected %s\n", \
                __FILE__, \
                __LINE__, \
                #expression \
            ); \
            return false; \
        } \
    } while (false)

static struct elf_spawn_service_resources baseline;
static struct elf_spawn_service_resources current;

static void reset_resources(void)
{
    memset(&baseline, 0, sizeof(baseline));
    memset(&current, 0, sizeof(current));
    baseline.vm.boot_summary.managed_frame_count = 1;
    baseline.boot_info.header.managed_frame_count = 1;
    current.vm.boot_summary.managed_frame_count = 1;
    current.boot_info.header.managed_frame_count = 1;
}

static bool test_empty_head_normalization(void)
{
    reset_resources();
    current.tty.terminal.ldisc.input_head = 9;
    current.uart.raw_head = 17;
    current.uart.raw_tail = 17;
    current.uart.raw_input[0] = 'x';
    current.uart.output_head = 23;
    current.uart.output_tail = 23;
    EXPECT_TRUE(
        !elf_spawn_same_service_resources(
            &baseline,
            &current
        )
        && shell_same_service_resources(
            &baseline,
            &current
        )
    );
    return true;
}

static bool test_live_tty_state_is_not_hidden(void)
{
    reset_resources();
    current.tty.terminal.ldisc.input_head = 1;
    current.tty.terminal.ldisc.input[0].byte = 'x';
    EXPECT_TRUE(
        !shell_same_service_resources(
            &baseline,
            &current
        )
    );

    reset_resources();
    current.uart.raw_count = 1;
    EXPECT_TRUE(
        !shell_same_service_resources(
            &baseline,
            &current
        )
    );

    reset_resources();
    current.uart.output_count = 1;
    EXPECT_TRUE(
        !shell_same_service_resources(
            &baseline,
            &current
        )
    );

    reset_resources();
    current.tty.terminal.ldisc.input_head = TTY_INPUT_CAPACITY;
    EXPECT_TRUE(
        !shell_same_service_resources(
            &baseline,
            &current
        )
    );

    reset_resources();
    current.tty.pending_read.active = true;
    current.tty.pending_read.request_id = 1;
    EXPECT_TRUE(
        !shell_same_service_resources(
            &baseline,
            &current
        )
    );

    reset_resources();
    current.tty.pending_write.active = true;
    current.tty.pending_write.request_id = 1;
    EXPECT_TRUE(
        !shell_same_service_resources(
            &baseline,
            &current
        )
    );
    return true;
}

static bool test_vfs_async_monotonic_counters(void)
{
    reset_resources();
    baseline.vfs.next_tty_request_id = 1;
    baseline.vfs.next_pending_seq = 1;
    baseline.vfs.next_mfs_async_id = 1;
    current.vfs.next_tty_request_id = 5;
    current.vfs.next_pending_seq = 12;
    current.vfs.next_mfs_async_id = 1024;
    EXPECT_TRUE(shell_same_service_resources(&baseline, &current));
    EXPECT_TRUE(elf_spawn_same_service_resources(&baseline, &current));

    current.vfs.next_mfs_async_id = 0;
    EXPECT_TRUE(!shell_same_service_resources(&baseline, &current));
    current.vfs.next_mfs_async_id = 1024;

    current.vfs.next_pending_seq = 0;
    EXPECT_TRUE(!shell_same_service_resources(&baseline, &current));
    current.vfs.next_pending_seq = 12;

    current.vfs.async_mfs_inflight = 1;
    EXPECT_TRUE(!shell_same_service_resources(&baseline, &current));
    current.vfs.async_mfs_inflight = 0;

    current.vfs.async_buf_in_use_mask = 1;
    EXPECT_TRUE(!shell_same_service_resources(&baseline, &current));
    current.vfs.async_buf_in_use_mask = 0;

    current.vfs.pending_ops[0].state = VFS_PENDING_MFS_READ_ASYNC;
    EXPECT_TRUE(!shell_same_service_resources(&baseline, &current));
    return true;
}

int main(void)
{
    if (
        !test_empty_head_normalization()
        || !test_live_tty_state_is_not_hidden()
        || !test_vfs_async_monotonic_counters()
    ) {
        return 1;
    }
    printf("shell resource comparison tests passed\n");
    return 0;
}

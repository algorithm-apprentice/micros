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

static struct micros_elf_spawn_service_resources baseline;
static struct micros_elf_spawn_service_resources current;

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
        !micros_elf_spawn_same_service_resources(
            &baseline,
            &current
        )
        && micros_shell_same_service_resources(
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
        !micros_shell_same_service_resources(
            &baseline,
            &current
        )
    );

    reset_resources();
    current.uart.raw_count = 1;
    EXPECT_TRUE(
        !micros_shell_same_service_resources(
            &baseline,
            &current
        )
    );

    reset_resources();
    current.uart.output_count = 1;
    EXPECT_TRUE(
        !micros_shell_same_service_resources(
            &baseline,
            &current
        )
    );

    reset_resources();
    current.tty.terminal.ldisc.input_head = MICROS_TTY_INPUT_CAPACITY;
    EXPECT_TRUE(
        !micros_shell_same_service_resources(
            &baseline,
            &current
        )
    );

    reset_resources();
    current.tty.pending_read.active = true;
    current.tty.pending_read.request_id = 1;
    EXPECT_TRUE(
        !micros_shell_same_service_resources(
            &baseline,
            &current
        )
    );

    reset_resources();
    current.tty.pending_write.active = true;
    current.tty.pending_write.request_id = 1;
    EXPECT_TRUE(
        !micros_shell_same_service_resources(
            &baseline,
            &current
        )
    );
    return true;
}

int main(void)
{
    if (
        !test_empty_head_normalization()
        || !test_live_tty_state_is_not_hidden()
    ) {
        return 1;
    }
    printf("shell resource comparison tests passed\n");
    return 0;
}

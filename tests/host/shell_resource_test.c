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

static bool test_kernel_resource_diff_mask(void)
{
    static struct elf_spawn_kernel_resources kb;
    static struct elf_spawn_kernel_resources kc;

    memset(&kb, 0, sizeof(kb));
    memset(&kc, 0, sizeof(kc));
    for (size_t s = 0U; s < GRANT_CAPACITY; ++s) {
        kb.grants.grants[s].state = GRANT_SLOT_FREE;
        kb.grants.grants[s].generation = 1U;
        kb.grants.grants[s].grantor_link.previous = GRANT_NONE;
        kb.grants.grants[s].grantor_link.next = GRANT_NONE;
        kb.grants.grants[s].grantee_link.previous = GRANT_NONE;
        kb.grants.grants[s].grantee_link.next = GRANT_NONE;
        kb.grants.grants[s].free_next = (s + 1U < GRANT_CAPACITY)
            ? ((1U << GRANT_SLOT_BITS) | (uint32_t)(s + 1U))
            : GRANT_NONE;
    }
    for (size_t p = 0U; p < PROCESS_CAPACITY; ++p) {
        kb.grants.participants[p].endpoint = ENDPOINT_NONE;
        kb.grants.participants[p].head = GRANT_NONE;
    }
    kb.grants.free_head = (1U << GRANT_SLOT_BITS) | 0U;
    kc = kb;
    EXPECT_TRUE(elf_spawn_kernel_resource_diff_mask(&kb, &kc) == 0U);
    EXPECT_TRUE(elf_spawn_same_kernel_resources(&kb, &kc));

    kc.objects.live_thread_count = 1U;
    EXPECT_TRUE((elf_spawn_kernel_resource_diff_mask(&kb, &kc) & (UINT32_C(1) << 0)) != 0U);
    kc.objects.live_thread_count = 0U;

    kc.allocator.free_frame_count = 1U;
    EXPECT_TRUE((elf_spawn_kernel_resource_diff_mask(&kb, &kc) & (UINT32_C(1) << 3)) != 0U);
    kc.allocator.free_frame_count = 0U;

    kc.table_count = 1U;
    EXPECT_TRUE((elf_spawn_kernel_resource_diff_mask(&kb, &kc) & (UINT32_C(1) << 7)) != 0U);
    EXPECT_TRUE(!elf_spawn_same_kernel_resources(&kb, &kc));
    return true;
}

static bool test_resource_copy_and_compare_alignments(void)
{
    _Alignas(8) uint8_t src[64];
    _Alignas(8) uint8_t dst[64];

    for (size_t i = 0U; i < sizeof(src); ++i) {
        src[i] = (uint8_t)(i * 17U + 3U);
    }
    for (size_t src_off = 0U; src_off < 8U; ++src_off) {
        for (size_t dst_off = 0U; dst_off < 8U; ++dst_off) {
            for (size_t len = 0U; len <= 33U; ++len) {
                memset(dst, 0xA5, sizeof(dst));
                elf_spawn_resource_copy(dst + dst_off, src + src_off, len);
                EXPECT_TRUE(elf_spawn_resource_bytes_equal(dst + dst_off, src + src_off, len));
                if (len != 0U) {
                    dst[dst_off + len / 2U] ^= 0x01U;
                    EXPECT_TRUE(!elf_spawn_resource_bytes_equal(dst + dst_off, src + src_off, len));
                    dst[dst_off + len / 2U] ^= 0x01U;
                }
            }
        }
    }
    return true;
}

int main(void)
{
    if (
        !test_empty_head_normalization()
        || !test_live_tty_state_is_not_hidden()
        || !test_vfs_async_monotonic_counters()
        || !test_kernel_resource_diff_mask()
        || !test_resource_copy_and_compare_alignments()
    ) {
        return 1;
    }
    printf("shell resource comparison tests passed\n");
    return 0;
}

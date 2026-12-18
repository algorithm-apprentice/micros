#include "kernel/tests/ipc/ipc_filter_test.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/mmu.h"
#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/ipc/ipc_async.h"
#include "kernel/ipc/ipc_async_runtime.h"
#include "kernel/ipc/ipc_filter.h"
#include "kernel/ipc/ipc_filter_runtime.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/tests/ipc/ipc_filter_test_image.h"
#include "micros/endpoint.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/ipc_core.h"
#include "micros/kernel_memory_map.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_address_space.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/scheduler.h"
#include "micros/scheduler_core.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"
#include "micros/user_execution.h"
#include "tests/qemu/ipc_filter_protocol.h"

#define MICROS_IPC_FILTER_TEST_BREAKPOINT UINT64_C(3)
#define MICROS_IPC_FILTER_TEST_TIMER_INTERVAL UINT64_C(0x00000000000186a0)

struct ipc_filter_test_state {
    struct micros_process_handle processes[MICROS_IPC_FILTER_ACTOR_COUNT];
    struct micros_thread_handle threads[MICROS_IPC_FILTER_ACTOR_COUNT];
    micros_endpoint_t endpoints[MICROS_IPC_FILTER_ACTOR_COUNT];
    uint64_t image_vas[MICROS_IPC_FILTER_ACTOR_COUNT][32];
    size_t image_page_counts[MICROS_IPC_FILTER_ACTOR_COUNT];
    bool peer_closed;
    size_t baseline_owned;
    size_t baseline_free;
    uintptr_t saved_sp;
    uint64_t hart_id;
};

static struct ipc_filter_test_state test_state;

static const struct micros_privilege_profile test_profiles[] = {
    {
        .id = MICROS_PRIVILEGE_PROFILE_RS,
        .name = "RS",
        .operations = MICROS_PRIVILEGE_OPERATION_DEFINED_MASK,
        .call_targets = (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS)
            | (UINT32_C(1) << 1) | (UINT32_C(1) << 2) | (UINT32_C(1) << 3),
        .send_targets = (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS)
            | (UINT32_C(1) << 1) | (UINT32_C(1) << 2) | (UINT32_C(1) << 3),
        .notify_targets = (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS)
            | (UINT32_C(1) << 1) | (UINT32_C(1) << 2) | (UINT32_C(1) << 3),
    },
    {
        .id = 1,
        .name = "PEER",
        .operations = MICROS_PRIVILEGE_OPERATION_DEFINED_MASK,
        .call_targets = (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS)
            | (UINT32_C(1) << 1) | (UINT32_C(1) << 2),
        .send_targets = (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS)
            | (UINT32_C(1) << 1) | (UINT32_C(1) << 2),
        .notify_targets = (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS)
            | (UINT32_C(1) << 1) | (UINT32_C(1) << 2),
    },
    {
        .id = 2,
        .name = "NOISE",
        .operations = MICROS_PRIVILEGE_OPERATION_DEFINED_MASK
            & ~MICROS_PRIVILEGE_OPERATION_IPC_FILTER,
        .call_targets = (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS) | (UINT32_C(1) << 1),
        .send_targets = (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS) | (UINT32_C(1) << 1),
        .notify_targets = (UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS) | (UINT32_C(1) << 1),
    },
    {
        .id = 3,
        .name = "UNPRIV",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_SEND
            | MICROS_PRIVILEGE_OPERATION_CALL,
        .call_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS,
        .send_targets = UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_RS,
    },
};

static void zero_bytes(void *dst, size_t n)
{
    uint8_t *p = dst;

    for (size_t i = 0; i < n; ++i) {
        p[i] = 0;
    }
}

static void copy_bytes(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    for (size_t i = 0; i < n; ++i) {
        d[i] = s[i];
    }
}

static uint32_t segment_sv39_permissions(uint32_t flags)
{
    uint32_t perms = 0;

    if ((flags & MICROS_BOOTSTRAP_IMAGE_READ) != 0) {
        perms |= MICROS_SV39_PERMISSION_READ;
    }
    if ((flags & MICROS_BOOTSTRAP_IMAGE_WRITE) != 0) {
        perms |= MICROS_SV39_PERMISSION_WRITE;
    }
    if ((flags & MICROS_BOOTSTRAP_IMAGE_EXECUTE) != 0) {
        perms |= MICROS_SV39_PERMISSION_EXECUTE;
    }
    return perms;
}

static bool load_actor_image(size_t actor)
{
    struct micros_process_handle proc = test_state.processes[actor];
    const struct micros_bootstrap_image *img = &micros_ipc_filter_probe_image;
    uint64_t stack_va = MICROS_USER_VIRTUAL_END - MICROS_SV39_PAGE_SIZE;
    uint64_t pa = 0;
    uint32_t perms = 0;
    size_t contig = 0;
    struct micros_ipc_filter_test_config cfg;

    if (micros_user_address_space_create(proc) != MICROS_USER_ADDRESS_SPACE_OK) {
        return false;
    }
    for (size_t s = 0; s < img->segment_count; ++s) {
        const struct micros_bootstrap_image_segment *seg = &img->segments[s];
        uint64_t base = seg->virtual_address & ~(uint64_t)(MICROS_SV39_PAGE_SIZE - 1U);
        uint64_t end = (seg->virtual_address + seg->memory_size + MICROS_SV39_PAGE_SIZE - 1U)
            & ~(uint64_t)(MICROS_SV39_PAGE_SIZE - 1U);
        uint32_t seg_perms = segment_sv39_permissions(seg->flags);

        for (uint64_t va = base; va < end; va += MICROS_SV39_PAGE_SIZE) {
            uint64_t frame_pa = 0;
            uint64_t seg_end_file = seg->virtual_address + seg->file_size;

            if (test_state.image_page_counts[actor] >= 32
                || micros_user_address_space_allocate_page(proc, va, seg_perms, &frame_pa)
                    != MICROS_USER_ADDRESS_SPACE_OK) {
                return false;
            }
            test_state.image_vas[actor][test_state.image_page_counts[actor]++] = va;
            zero_bytes(micros_phys_to_virt(frame_pa), MICROS_SV39_PAGE_SIZE);
            if (va < seg_end_file && va + MICROS_SV39_PAGE_SIZE > seg->virtual_address) {
                uint64_t copy_start = va > seg->virtual_address ? va : seg->virtual_address;
                uint64_t copy_end = va + MICROS_SV39_PAGE_SIZE < seg_end_file
                    ? va + MICROS_SV39_PAGE_SIZE : seg_end_file;
                size_t file_off = (size_t)(copy_start - seg->virtual_address);
                size_t page_off = (size_t)(copy_start - va);

                copy_bytes(
                    (uint8_t *)micros_phys_to_virt(frame_pa) + page_off,
                    seg->file_bytes + file_off,
                    (size_t)(copy_end - copy_start)
                );
            }
        }
    }
    if (micros_user_address_space_allocate_page(
            proc, stack_va,
            MICROS_SV39_PERMISSION_READ | MICROS_SV39_PERMISSION_WRITE, &pa
        ) != MICROS_USER_ADDRESS_SPACE_OK) {
        return false;
    }
    zero_bytes(micros_phys_to_virt(pa), MICROS_SV39_PAGE_SIZE);

    if (micros_user_address_space_translate(
            proc, micros_ipc_filter_config_address, &pa, &perms, &contig
        ) != MICROS_USER_ADDRESS_SPACE_OK
        || contig < sizeof(cfg)
        || (perms & MICROS_SV39_PERMISSION_WRITE) == 0) {
        return false;
    }
    cfg = (struct micros_ipc_filter_test_config){
        .role = (uint32_t)actor,
        .self_endpoint = test_state.endpoints[actor],
        .rs_endpoint = test_state.endpoints[MICROS_IPC_FILTER_ACTOR_RS],
        .peer_endpoint = test_state.endpoints[MICROS_IPC_FILTER_ACTOR_PEER],
        .noise_endpoint = test_state.endpoints[MICROS_IPC_FILTER_ACTOR_NOISE],
        .unpriv_endpoint = test_state.endpoints[MICROS_IPC_FILTER_ACTOR_UNPRIV],
    };
    copy_bytes(micros_phys_to_virt(pa), &cfg, sizeof(cfg));
    return true;
}

_Noreturn void micros_ipc_filter_test_run(uint64_t hart_id)
{
    static const uint8_t actor_profiles[MICROS_IPC_FILTER_ACTOR_COUNT] = {
        MICROS_PRIVILEGE_PROFILE_RS, 1U, 2U, 3U
    };
    static const uint8_t actor_priorities[MICROS_IPC_FILTER_ACTOR_COUNT] = {7U, 10U, 9U, 8U};
    struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry;
    const struct micros_frame_ownership *ledger = micros_frame_ownership_runtime_ledger();

    zero_bytes(&test_state, sizeof(test_state));
    test_state.hart_id = hart_id;
    if (objects == NULL || ledger == NULL) {
        MICROS_PANIC(hart_id, "ipc-filter-test-prereqs");
    }
    test_state.baseline_owned = ledger->owned_frame_count;
    test_state.baseline_free = ledger->allocator->free_frame_count;

    if (micros_ipc_runtime_initialize(
            test_profiles, sizeof(test_profiles) / sizeof(test_profiles[0])
        ) != MICROS_ENDPOINT_OK) {
        MICROS_PANIC(hart_id, "ipc-filter-test-init");
    }
    registry = micros_ipc_runtime_authoritative_registry();

    for (size_t i = 0; i < MICROS_IPC_FILTER_ACTOR_COUNT; ++i) {
        if (micros_process_create(objects, &test_state.processes[i]) != MICROS_KERNEL_OBJECT_OK
            || micros_endpoint_reserve(
                registry, objects, test_state.processes[i], &test_state.endpoints[i]
            ) != MICROS_ENDPOINT_OK
            || micros_endpoint_install_profile(
                registry, objects, test_state.processes[i], actor_profiles[i]
            ) != MICROS_ENDPOINT_OK
            || micros_endpoint_activate(registry, objects, test_state.endpoints[i])
                != MICROS_ENDPOINT_OK) {
            MICROS_PANIC(hart_id, "ipc-filter-test-proc");
        }
    }
    for (size_t i = 0; i < MICROS_IPC_FILTER_ACTOR_COUNT; ++i) {
        struct micros_user_context ctx;

        if (!load_actor_image(i)
            || micros_thread_create(objects, test_state.processes[i], &test_state.threads[i])
                != MICROS_KERNEL_OBJECT_OK) {
            MICROS_PANIC(hart_id, "ipc-filter-test-load");
        }
        zero_bytes(&ctx, sizeof(ctx));
        ctx.sp = MICROS_USER_VIRTUAL_END;
        ctx.sepc = micros_ipc_filter_probe_image.entry;
        if (micros_user_execution_prepare(test_state.threads[i], &ctx)
                != MICROS_USER_EXECUTION_OK) {
            MICROS_PANIC(hart_id, "ipc-filter-test-exec-prep");
        }
    }
    __asm__ volatile("fence.i" ::: "memory");
    if (micros_scheduler_initialize(MICROS_IPC_FILTER_TEST_TIMER_INTERVAL)
            != MICROS_SCHEDULER_OK) {
        MICROS_PANIC(hart_id, "ipc-filter-test-sched-init");
    }
    for (size_t i = 0; i < MICROS_IPC_FILTER_ACTOR_COUNT; ++i) {
        if (micros_scheduler_admit(
                test_state.threads[i], actor_priorities[i], UINT64_MAX
            ) != MICROS_SCHEDULER_OK) {
            MICROS_PANIC(hart_id, "ipc-filter-test-admit");
        }
    }
    if (micros_ipc_runtime_validate() != MICROS_ENDPOINT_OK
        || !micros_ipc_async_runtime_validate()
        || !micros_ipc_filter_runtime_validate()) {
        MICROS_PANIC(hart_id, "ipc-filter-test-validate");
    }
    __asm__ volatile("mv %0, sp" : "=r"(test_state.saved_sp));
    (void)micros_scheduler_start();
    MICROS_PANIC(hart_id, "ipc-filter-test-returned");
}

static bool hold_non_current(struct micros_kernel_objects *objects, size_t actor)
{
    const struct micros_thread *t = NULL;

    if (micros_thread_resolve(objects, test_state.threads[actor], &t)
            != MICROS_KERNEL_OBJECT_OK) {
        return false;
    }
    if (t->runtime_flags == 0) {
        return micros_thread_scheduler_hold(objects, test_state.threads[actor])
            == MICROS_KERNEL_OBJECT_OK;
    }
    if ((t->runtime_flags & MICROS_THREAD_RTS_INACTIVE) == 0) {
        return micros_thread_runtime_flags_set(
                   objects, test_state.threads[actor], MICROS_THREAD_RTS_INACTIVE
               ) == MICROS_KERNEL_OBJECT_OK;
    }
    return true;
}

static _Noreturn void finish_and_cleanup_on_boot_stack(void)
{
    struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry =
        micros_ipc_runtime_authoritative_registry();
    const struct micros_ipc_async_registry *async_reg =
        micros_ipc_async_runtime_registry();
    const struct micros_ipc_filter_registry *filter_reg =
        micros_ipc_filter_runtime_registry();
    const struct micros_frame_ownership *ledger = micros_frame_ownership_runtime_ledger();
    const struct micros_kernel_address_space_report *kernel_as =
        micros_kernel_address_space_report();
    struct micros_scheduler_current_ipc_guard guard = {0};
    uint64_t released = 0;

    if (kernel_as == NULL) {
        MICROS_PANIC(test_state.hart_id, "ipc-filter-test-kernel-as");
    }
    (void)micros_riscv_activate_sv39(kernel_as->root_physical_address);

    if (micros_scheduler_begin_current_ipc(
            objects, micros_kernel_object_runtime_boot_hart_handle(), &guard
        ) != MICROS_KERNEL_OBJECT_OK) {
        MICROS_PANIC(test_state.hart_id, "ipc-filter-test-hold-current");
    }
    for (size_t i = 0; i < MICROS_IPC_FILTER_ACTOR_COUNT; ++i) {
        if (i != MICROS_IPC_FILTER_ACTOR_RS && !hold_non_current(objects, i)) {
            MICROS_PANIC(test_state.hart_id, "ipc-filter-test-hold-other");
        }
        if (!(i == MICROS_IPC_FILTER_ACTOR_PEER && test_state.peer_closed)) {
            if (!micros_ipc_async_runtime_close_endpoint(test_state.endpoints[i])
                || !micros_ipc_filter_runtime_close_endpoint(test_state.endpoints[i])
                || micros_ipc_endpoint_close(registry, objects, test_state.endpoints[i])
                    != MICROS_IPC_OK) {
                MICROS_PANIC(test_state.hart_id, "ipc-filter-test-close-all");
            }
        }
        if (micros_thread_scheduler_remove(objects, test_state.threads[i])
                != MICROS_KERNEL_OBJECT_OK
            || micros_user_execution_detach(test_state.threads[i])
                != MICROS_USER_EXECUTION_OK
            || micros_thread_release(objects, test_state.threads[i])
                != MICROS_KERNEL_OBJECT_OK) {
            MICROS_PANIC(test_state.hart_id, "ipc-filter-test-thread-cleanup");
        }
        for (size_t p = 0; p < test_state.image_page_counts[i]; ++p) {
            if (micros_user_address_space_release_page(
                    test_state.processes[i], test_state.image_vas[i][p], &released
                ) != MICROS_USER_ADDRESS_SPACE_OK) {
                MICROS_PANIC(test_state.hart_id, "ipc-filter-test-page-cleanup");
            }
        }
        if (micros_user_address_space_release_page(
                test_state.processes[i],
                MICROS_USER_VIRTUAL_END - MICROS_SV39_PAGE_SIZE,
                &released
            ) != MICROS_USER_ADDRESS_SPACE_OK
            || micros_user_address_space_destroy(test_state.processes[i])
                != MICROS_USER_ADDRESS_SPACE_OK
            || micros_frame_ownership_runtime_release_process(
                objects, test_state.processes[i]
            ) != MICROS_KERNEL_OBJECT_OK) {
            MICROS_PANIC(test_state.hart_id, "ipc-filter-test-as-cleanup");
        }
    }
    if (ledger == NULL
        || ledger->owned_frame_count != test_state.baseline_owned
        || ledger->allocator->free_frame_count != test_state.baseline_free
        || objects->live_process_count != 0
        || objects->live_thread_count != 0
        || async_reg->active_count != 0
        || filter_reg->active_count != 0
        || filter_reg->armed_bitmap != 0
        || micros_ipc_runtime_validate() != MICROS_ENDPOINT_OK) {
        MICROS_PANIC(test_state.hart_id, "ipc-filter-test-baseline");
    }
    uart_write(MICROS_IPC_FILTER_TEST_PASS_MARKER);
    uart_flush();
    (void)sbi_system_reset(SBI_RESET_TYPE_SHUTDOWN, SBI_RESET_REASON_NONE);
    MICROS_PANIC(test_state.hart_id, "ipc-filter-test-shutdown");
}

bool micros_ipc_filter_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    struct micros_kernel_objects *objects =
        micros_kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry =
        micros_ipc_runtime_authoritative_registry();
    const struct micros_ipc_filter_registry *filter_reg =
        micros_ipc_filter_runtime_registry();

    if (hart == NULL || frame == NULL || objects == NULL || registry == NULL
        || frame->scause != MICROS_IPC_FILTER_TEST_BREAKPOINT) {
        return false;
    }
    if (frame->sepc == micros_ipc_filter_close_address
        && frame->a0 == MICROS_IPC_FILTER_TEST_CLOSE_MAGIC) {
        size_t peer = MICROS_IPC_FILTER_ACTOR_PEER;

        if (test_state.peer_closed
            || !hold_non_current(objects, peer)
            || !micros_ipc_async_runtime_close_endpoint(test_state.endpoints[peer])
            || !micros_ipc_filter_runtime_close_endpoint(test_state.endpoints[peer])
            || micros_ipc_endpoint_close(registry, objects, test_state.endpoints[peer])
                != MICROS_IPC_OK
            || filter_reg == NULL
            || filter_reg->active_count != 0
            || filter_reg->armed_bitmap != 0
            || micros_ipc_runtime_validate() != MICROS_ENDPOINT_OK
            || !micros_ipc_async_runtime_validate()
            || !micros_ipc_filter_runtime_validate()) {
            MICROS_TRAP_PANIC(hart->hardware_id, "ipc-filter-test-close", frame);
        }
        test_state.peer_closed = true;
        frame->sepc += 4U;
        if (micros_user_execution_store_context(
                test_state.threads[MICROS_IPC_FILTER_ACTOR_RS],
                (const struct micros_user_context *)frame
            ) != MICROS_USER_EXECUTION_OK
            || micros_scheduler_select_user_return(hart, frame) != MICROS_SCHEDULER_OK) {
            MICROS_TRAP_PANIC(hart->hardware_id, "ipc-filter-test-close-return", frame);
        }
        return true;
    }
    if (frame->sepc != micros_ipc_filter_report_address) {
        return false;
    }
    if (frame->a0 != MICROS_IPC_FILTER_TEST_PASS_MAGIC) {
        uart_write("MICROS_IPC_FILTER_TEST_FAIL code=");
        uart_write_hex64(frame->a0);
        uart_write(" detail=");
        uart_write_hex64(frame->a1);
        uart_write("\n");
        uart_flush();
        MICROS_TRAP_PANIC(hart->hardware_id, "ipc-filter-test-probe-failed", frame);
    }
    if (micros_ipc_runtime_validate() != MICROS_ENDPOINT_OK
        || !micros_ipc_async_runtime_validate()
        || !micros_ipc_filter_runtime_validate()
        || filter_reg == NULL
        || filter_reg->active_count != 0
        || filter_reg->armed_bitmap != 0) {
        MICROS_TRAP_PANIC(hart->hardware_id, "ipc-filter-test-post-validate", frame);
    }

    (void)riscv_irq_save();
    __asm__ volatile(
        "mv sp, %0\n"
        "jr %1\n"
        :
        : "r"(test_state.saved_sp), "r"(finish_and_cleanup_on_boot_stack)
        : "memory"
    );
    __builtin_unreachable();
}

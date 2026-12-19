#include "kernel/tests/ipc/ipc_async_test.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/riscv64/interrupt.h"
#include "arch/riscv64/mmu.h"
#include "arch/riscv64/platform.h"
#include "arch/riscv64/trap_context.h"
#include "kernel/ipc/ipc_async.h"
#include "kernel/ipc/ipc_async_runtime.h"
#include "kernel/ipc/ipc_runtime_internal.h"
#include "kernel/objects/kernel_object_runtime_internal.h"
#include "kernel/tests/ipc/ipc_async_test_image.h"
#include "micros/endpoint.h"
#include "micros/frame_ownership_runtime.h"
#include "micros/ipc_core.h"
#include "micros/ipc_runtime.h"
#include "micros/kernel_address_space.h"
#include "micros/kernel_memory_map.h"
#include "micros/kernel_object_runtime.h"
#include "micros/panic.h"
#include "micros/scheduler.h"
#include "micros/scheduler_core.h"
#include "micros/sv39.h"
#include "micros/user_address_space.h"
#include "micros/user_execution.h"
#include "tests/qemu/ipc_async_protocol.h"

#define IPC_ASYNC_TEST_BREAKPOINT UINT64_C(3)
#define IPC_ASYNC_TEST_TIMER_INTERVAL UINT64_C(0x00000000000186a0)

struct ipc_async_test_state {
    struct micros_process_handle processes[IPC_ASYNC_ACTOR_COUNT];
    struct micros_thread_handle threads[IPC_ASYNC_ACTOR_COUNT];
    endpoint_t endpoints[IPC_ASYNC_ACTOR_COUNT];
    uint64_t image_vas[IPC_ASYNC_ACTOR_COUNT][32];
    size_t image_page_counts[IPC_ASYNC_ACTOR_COUNT];
    bool ephemeral_closed;
    size_t baseline_owned;
    size_t baseline_free;
    uintptr_t saved_sp;
    uint64_t hart_id;
};

static struct ipc_async_test_state test_state;

static const struct micros_privilege_profile test_profiles[] = {
    {
        .id = 1,
        .name = "FULL",
        .operations = MICROS_PRIVILEGE_OPERATION_DEFINED_MASK,
        .call_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2),
        .send_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2),
        .notify_targets = (UINT32_C(1) << 1) | (UINT32_C(1) << 2),
    },
    {
        .id = 2,
        .name = "RECV_ONLY",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_CALL
            | MICROS_PRIVILEGE_OPERATION_REPLY
            | MICROS_PRIVILEGE_OPERATION_REPLY_RECEIVE
            | MICROS_PRIVILEGE_OPERATION_SENDNB,
        .call_targets = UINT32_C(1) << 1,
        .send_targets = UINT32_C(1) << 1,
    },
    {
        .id = 3,
        .name = "FORBIDDEN",
        .operations = MICROS_PRIVILEGE_OPERATION_RECEIVE,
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

    if ((flags & BOOTSTRAP_IMAGE_READ) != 0) {
        perms |= SV39_PERMISSION_READ;
    }
    if ((flags & BOOTSTRAP_IMAGE_WRITE) != 0) {
        perms |= SV39_PERMISSION_WRITE;
    }
    if ((flags & BOOTSTRAP_IMAGE_EXECUTE) != 0) {
        perms |= SV39_PERMISSION_EXECUTE;
    }
    return perms;
}

static bool load_actor_image(size_t actor)
{
    struct micros_process_handle proc = test_state.processes[actor];
    const struct micros_bootstrap_image *img = &micros_ipc_async_probe_image;
    uint64_t stack_va = USER_VIRTUAL_END - SV39_PAGE_SIZE;
    uint64_t pa = 0;
    uint32_t perms = 0;
    size_t contig = 0;
    struct micros_ipc_async_test_config cfg;

    if (user_address_space_create(proc) != USER_ADDRESS_SPACE_OK) {
        return false;
    }
    for (size_t s = 0; s < img->segment_count; ++s) {
        const struct bootstrap_image_segment *seg = &img->segments[s];
        uint64_t base = seg->virtual_address & ~(uint64_t)(SV39_PAGE_SIZE - 1U);
        uint64_t end = (seg->virtual_address + seg->memory_size + SV39_PAGE_SIZE - 1U)
            & ~(uint64_t)(SV39_PAGE_SIZE - 1U);
        uint32_t seg_perms = segment_sv39_permissions(seg->flags);

        for (uint64_t va = base; va < end; va += SV39_PAGE_SIZE) {
            if (test_state.image_page_counts[actor] >= 32
                || user_address_space_allocate_page(proc, va, seg_perms, &pa)
                    != USER_ADDRESS_SPACE_OK) {
                return false;
            }
            test_state.image_vas[actor][test_state.image_page_counts[actor]++] = va;
            zero_bytes(micros_phys_to_virt(pa), SV39_PAGE_SIZE);
            if (va < seg->virtual_address + seg->file_size) {
                uint64_t copy_start = va > seg->virtual_address ? va : seg->virtual_address;
                uint64_t seg_file_end = seg->virtual_address + seg->file_size;
                uint64_t page_end = va + SV39_PAGE_SIZE;
                uint64_t copy_end = page_end < seg_file_end ? page_end : seg_file_end;
                size_t len = (size_t)(copy_end - copy_start);
                size_t page_off = (size_t)(copy_start - va);
                size_t file_off = (size_t)(copy_start - seg->virtual_address);

                copy_bytes((uint8_t *)micros_phys_to_virt(pa) + page_off, seg->file_bytes + file_off, len);
            }
        }
    }
    if (user_address_space_allocate_page(
            proc, stack_va, SV39_PERMISSION_READ | SV39_PERMISSION_WRITE, &pa
        ) != USER_ADDRESS_SPACE_OK) {
        return false;
    }
    zero_bytes(micros_phys_to_virt(pa), SV39_PAGE_SIZE);

    cfg = (struct micros_ipc_async_test_config){
        .role = (uint32_t)actor,
        .self_endpoint = test_state.endpoints[actor],
        .sender_endpoint = test_state.endpoints[IPC_ASYNC_ACTOR_SENDER],
        .receiver_endpoint = test_state.endpoints[IPC_ASYNC_ACTOR_RECEIVER],
        .forbidden_endpoint = test_state.endpoints[IPC_ASYNC_ACTOR_FORBIDDEN],
        .ephemeral_endpoint = test_state.endpoints[IPC_ASYNC_ACTOR_EPHEMERAL],
    };
    if (user_address_space_translate(
            proc, micros_ipc_async_config_address, &pa, &perms, &contig
        ) != USER_ADDRESS_SPACE_OK
        || contig < sizeof(cfg)
        || (perms & SV39_PERMISSION_WRITE) == 0) {
        return false;
    }
    copy_bytes(micros_phys_to_virt(pa), &cfg, sizeof(cfg));
    return true;
}

_Noreturn void ipc_async_test_run(uint64_t hart_id)
{
    struct micros_kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    const struct micros_frame_ownership *ledger = frame_ownership_runtime_ledger();
    struct micros_endpoint_registry *registry;
    static const uint8_t actor_profiles[IPC_ASYNC_ACTOR_COUNT] = {1, 2, 3, 1};
    static const uint8_t actor_priorities[IPC_ASYNC_ACTOR_COUNT] = {8, 7, 9, 8};

    zero_bytes(&test_state, sizeof(test_state));
    if (objects == NULL || ledger == NULL) {
        MICROS_PANIC(hart_id, "ipc-async-test-runtime");
    }
    test_state.baseline_owned = ledger->owned_frame_count;
    test_state.baseline_free = ledger->allocator->free_frame_count;
    test_state.hart_id = hart_id;

    if (ipc_runtime_initialize(
            test_profiles, sizeof(test_profiles) / sizeof(test_profiles[0])
        ) != ENDPOINT_OK) {
        MICROS_PANIC(hart_id, "ipc-async-test-ipc-init");
    }
    registry = ipc_runtime_authoritative_registry();
    for (size_t i = 0; i < IPC_ASYNC_ACTOR_COUNT; ++i) {
        if (process_create(objects, &test_state.processes[i]) != KERNEL_OBJECT_OK
            || endpoint_reserve(
                   registry, objects, test_state.processes[i], &test_state.endpoints[i]
               ) != ENDPOINT_OK
            || endpoint_install_profile(
                   registry, objects, test_state.processes[i], actor_profiles[i]
               ) != ENDPOINT_OK
            || endpoint_activate(registry, objects, test_state.endpoints[i])
                != ENDPOINT_OK) {
            MICROS_PANIC(hart_id, "ipc-async-test-identity");
        }
    }
    for (size_t i = 0; i < IPC_ASYNC_ACTOR_COUNT; ++i) {
        struct micros_user_context ctx;

        if (!load_actor_image(i)
            || thread_create(objects, test_state.processes[i], &test_state.threads[i])
                != KERNEL_OBJECT_OK) {
            MICROS_PANIC(hart_id, "ipc-async-test-load");
        }
        zero_bytes(&ctx, sizeof(ctx));
        ctx.sp = USER_VIRTUAL_END;
        ctx.sepc = micros_ipc_async_probe_image.entry;
        if (user_execution_prepare(test_state.threads[i], &ctx)
                != USER_EXECUTION_OK) {
            MICROS_PANIC(hart_id, "ipc-async-test-exec-prep");
        }
    }
    __asm__ volatile("fence.i" ::: "memory");
    if (scheduler_initialize(IPC_ASYNC_TEST_TIMER_INTERVAL)
            != SCHEDULER_OK) {
        MICROS_PANIC(hart_id, "ipc-async-test-sched-init");
    }
    for (size_t i = 0; i < IPC_ASYNC_ACTOR_COUNT; ++i) {
        if (scheduler_admit(
                test_state.threads[i], actor_priorities[i], UINT64_MAX
            ) != SCHEDULER_OK) {
            MICROS_PANIC(hart_id, "ipc-async-test-admit");
        }
    }
    if (ipc_runtime_validate() != ENDPOINT_OK
        || !ipc_async_runtime_validate()) {
        MICROS_PANIC(hart_id, "ipc-async-test-validate");
    }
    __asm__ volatile("mv %0, sp" : "=r"(test_state.saved_sp));
    (void)scheduler_start();
    MICROS_PANIC(hart_id, "ipc-async-test-returned");
}

static bool hold_non_current(struct micros_kernel_objects *objects, size_t actor)
{
    const struct micros_thread *t = NULL;

    if (thread_resolve(objects, test_state.threads[actor], &t)
            != KERNEL_OBJECT_OK) {
        return false;
    }
    if (t->runtime_flags == 0) {
        return thread_scheduler_hold(objects, test_state.threads[actor])
            == KERNEL_OBJECT_OK;
    }
    if ((t->runtime_flags & THREAD_RTS_INACTIVE) == 0) {
        return thread_runtime_flags_set(
                   objects, test_state.threads[actor], THREAD_RTS_INACTIVE
               ) == KERNEL_OBJECT_OK;
    }
    return true;
}

static _Noreturn void finish_and_cleanup_on_boot_stack(void)
{
    struct micros_kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry =
        ipc_runtime_authoritative_registry();
    const struct ipc_async_registry *async_reg =
        ipc_async_runtime_registry();
    const struct micros_frame_ownership *ledger = frame_ownership_runtime_ledger();
    const struct kernel_address_space_report *kernel_as =
        kernel_address_space_report();
    struct scheduler_current_ipc_guard guard = {0};
    uint64_t released = 0;

    if (kernel_as == NULL) {
        MICROS_PANIC(test_state.hart_id, "ipc-async-test-kernel-as");
    }
    (void)micros_riscv_activate_sv39(kernel_as->root_physical_address);

    if (scheduler_begin_current_ipc(
            objects, kernel_object_runtime_boot_hart_handle(), &guard
        ) != KERNEL_OBJECT_OK) {
        MICROS_PANIC(test_state.hart_id, "ipc-async-test-hold-current");
    }
    for (size_t i = 0; i < IPC_ASYNC_ACTOR_COUNT; ++i) {
        if (i != IPC_ASYNC_ACTOR_SENDER && !hold_non_current(objects, i)) {
            MICROS_PANIC(test_state.hart_id, "ipc-async-test-hold-other");
        }
        if (!(i == IPC_ASYNC_ACTOR_EPHEMERAL && test_state.ephemeral_closed)) {
            if (!ipc_async_runtime_close_endpoint(test_state.endpoints[i])
                || ipc_endpoint_close(registry, objects, test_state.endpoints[i])
                    != IPC_OK) {
                MICROS_PANIC(test_state.hart_id, "ipc-async-test-close-all");
            }
        }
        if (thread_scheduler_remove(objects, test_state.threads[i])
                != KERNEL_OBJECT_OK
            || user_execution_detach(test_state.threads[i])
                != USER_EXECUTION_OK
            || thread_release(objects, test_state.threads[i])
                != KERNEL_OBJECT_OK) {
            MICROS_PANIC(test_state.hart_id, "ipc-async-test-thread-cleanup");
        }
        for (size_t p = 0; p < test_state.image_page_counts[i]; ++p) {
            if (user_address_space_release_page(
                    test_state.processes[i], test_state.image_vas[i][p], &released
                ) != USER_ADDRESS_SPACE_OK) {
                MICROS_PANIC(test_state.hart_id, "ipc-async-test-page-cleanup");
            }
        }
        if (user_address_space_release_page(
                test_state.processes[i],
                USER_VIRTUAL_END - SV39_PAGE_SIZE,
                &released
            ) != USER_ADDRESS_SPACE_OK
            || user_address_space_destroy(test_state.processes[i])
                != USER_ADDRESS_SPACE_OK
            || frame_ownership_runtime_release_process(
                objects, test_state.processes[i]
            ) != KERNEL_OBJECT_OK) {
            MICROS_PANIC(test_state.hart_id, "ipc-async-test-as-cleanup");
        }
    }
    if (ledger == NULL
        || ledger->owned_frame_count != test_state.baseline_owned
        || ledger->allocator->free_frame_count != test_state.baseline_free
        || objects->live_process_count != 0
        || objects->live_thread_count != 0
        || async_reg->active_count != 0
        || ipc_runtime_validate() != ENDPOINT_OK) {
        MICROS_PANIC(test_state.hart_id, "ipc-async-test-baseline");
    }
    uart_write(IPC_ASYNC_TEST_PASS_MARKER);
    uart_flush();
    (void)sbi_system_reset(SBI_RESET_TYPE_SHUTDOWN, SBI_RESET_REASON_NONE);
    MICROS_PANIC(test_state.hart_id, "ipc-async-test-shutdown");
}

bool ipc_async_test_handle_trap(
    struct micros_hart *hart,
    struct micros_trap_frame *frame
)
{
    struct micros_kernel_objects *objects =
        kernel_object_runtime_authoritative_registry();
    struct micros_endpoint_registry *registry =
        ipc_runtime_authoritative_registry();
    const struct ipc_async_registry *async_reg =
        ipc_async_runtime_registry();

    if (hart == NULL || frame == NULL || objects == NULL || registry == NULL
        || frame->scause != IPC_ASYNC_TEST_BREAKPOINT) {
        return false;
    }
    if (frame->sepc == micros_ipc_async_close_address
        && frame->a0 == IPC_ASYNC_TEST_CLOSE_MAGIC) {
        size_t eph = IPC_ASYNC_ACTOR_EPHEMERAL;

        if (test_state.ephemeral_closed
            || !hold_non_current(objects, eph)
            || !ipc_async_runtime_close_endpoint(test_state.endpoints[eph])
            || ipc_endpoint_close(registry, objects, test_state.endpoints[eph])
                != IPC_OK
            || ipc_runtime_validate() != ENDPOINT_OK
            || !ipc_async_runtime_validate()) {
            TRAP_PANIC(hart->hardware_id, "ipc-async-test-close", frame);
        }
        test_state.ephemeral_closed = true;
        frame->sepc += 4U;
        if (user_execution_store_context(
                test_state.threads[IPC_ASYNC_ACTOR_SENDER],
                (const struct micros_user_context *)frame
            ) != USER_EXECUTION_OK
            || scheduler_select_user_return(hart, frame) != SCHEDULER_OK) {
            TRAP_PANIC(hart->hardware_id, "ipc-async-test-close-return", frame);
        }
        return true;
    }
    if (frame->sepc != micros_ipc_async_report_address) {
        return false;
    }
    if (frame->a0 != IPC_ASYNC_TEST_PASS_MAGIC || frame->a1 != 0) {
        uart_write("MICROS_IPC_ASYNC_TEST_FAIL code=");
        uart_write_hex64(frame->a0);
        uart_write(" detail=");
        uart_write_hex64(frame->a1);
        uart_write("\n");
        uart_flush();
        TRAP_PANIC(hart->hardware_id, "ipc-async-test-reported-failure", frame);
    }
    if (!test_state.ephemeral_closed
        || async_reg == NULL
        || async_reg->active_count != 0
        || ipc_runtime_validate() != ENDPOINT_OK
        || !ipc_async_runtime_validate()
        || micros_scheduler_core_validate(objects) != KERNEL_OBJECT_OK
        || frame_ownership_runtime_validate_metadata(objects)
            != FRAME_OWNERSHIP_OK) {
        TRAP_PANIC(hart->hardware_id, "ipc-async-test-final-state", frame);
    }
    __asm__ volatile(
        "mv sp, %0\n"
        "jr %1\n"
        :
        : "r"(test_state.saved_sp), "r"(finish_and_cleanup_on_boot_stack)
        : "memory"
    );
    __builtin_unreachable();
}

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/pm.h"
#include "micros/runtime.h"
#include "micros/vfs.h"
#include "micros/vm_dynamic.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static struct micros_application_client client;

static bool str_eq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static void write_u32_le(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value & 0xffU);
    out[1] = (uint8_t)((value >> 8) & 0xffU);
    out[2] = (uint8_t)((value >> 16) & 0xffU);
    out[3] = (uint8_t)((value >> 24) & 0xffU);
}

static uint32_t read_u32_le(const uint8_t *in)
{
    return (uint32_t)in[0]
        | ((uint32_t)in[1] << 8)
        | ((uint32_t)in[2] << 16)
        | ((uint32_t)in[3] << 24);
}

static bool write_stdout(const char *text)
{
    size_t len = 0;
    enum micros_vfs_result vfs_res;

    while (text[len] != '\0') {
        ++len;
    }
    return micros_application_write_all(
        &client, 1, (const uint8_t *)text, len, &vfs_res
    ) == MICROS_APPLICATION_CLIENT_OK && vfs_res == MICROS_VFS_RESULT_OK;
}

static bool write_via_direct_mmap_grant(uint64_t mapped_addr, const char *text)
{
    volatile uint8_t *dst = (volatile uint8_t *)(uintptr_t)mapped_addr;
    size_t len = 0;
    micros_grant_t grant = 0;
    struct micros_ipc_message msg = {0};
    micros_runtime_result_t status;

    while (text[len] != '\0') {
        dst[len] = (uint8_t)text[len];
        ++len;
    }
    if (micros_runtime_grant_create(
        micros_application_vfs_endpoint, (uintptr_t)mapped_addr, len,
        MICROS_GRANT_PERMISSION_READ, &grant
    ) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    msg.type = MICROS_VFS_MESSAGE_WRITE;
    write_u32_le(&msg.payload[0], MICROS_VFS_PROTOCOL_VERSION);
    write_u32_le(&msg.payload[8], 1);
    write_u32_le(&msg.payload[12], grant);
    write_u32_le(&msg.payload[24], (uint32_t)len);
    status = micros_runtime_call(micros_application_vfs_endpoint, &msg);
    if (micros_runtime_grant_revoke(grant) != MICROS_SYSCALL_ABI_OK) {
        return false;
    }
    return status == MICROS_SYSCALL_ABI_OK
        && msg.source == micros_application_vfs_endpoint
        && msg.type == MICROS_VFS_MESSAGE_RESULT
        && (int32_t)read_u32_le(&msg.payload[8]) == MICROS_VFS_RESULT_OK;
}

static bool run_child_expect(
    const char *mode,
    enum micros_pm_exit_kind expected_kind,
    int32_t expected_code
)
{
    const char *argv[2] = {"vmfault", mode};
    const char *envp[1] = {"PATH=/bin"};
    struct micros_application_pm_result res;
    uint64_t child_pid;

    if (micros_application_spawn(
        &client, "/sbin/vmfault", argv, 2, envp, 1, NULL, 0, &res
    ) != MICROS_APPLICATION_CLIENT_OK || res.result != MICROS_PM_RESULT_OK) {
        return false;
    }
    child_pid = res.pid;
    return micros_application_wait(child_pid, &res) == MICROS_APPLICATION_CLIENT_OK
        && res.result == MICROS_PM_RESULT_OK
        && res.pid == child_pid
        && res.exit_kind == expected_kind
        && res.exit_code == expected_code;
}

static int run_child_mode(const char *mode)
{
    struct micros_application_vm_result vm;

    if (str_eq(mode, "null")) {
        volatile uint64_t *bad = (volatile uint64_t *)(uintptr_t)0x10;
        return (int)(*bad);
    }
    if (str_eq(mode, "ro-write")) {
        if (micros_application_mmap(
            0, MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm
        ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
            return 2;
        }
        volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)vm.address;
        p[0] = 0x42;
        if (micros_application_mprotect(
            vm.address, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ, &vm
        ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
            return 3;
        }
        p[0] = 0x99; /* Store Page Fault (scause=15) */
        return 4;
    }
    if (str_eq(mode, "none-read")) {
        if (micros_application_mmap(
            0, MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm
        ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
            return 2;
        }
        volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)vm.address;
        p[0] = 0x77;
        if (micros_application_mprotect(
            vm.address, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_NONE, &vm
        ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
            return 3;
        }
        return (int)p[0]; /* Load Page Fault (scause=13) with VM_HIDDEN frame active! */
    }
    if (str_eq(mode, "nx-exec")) {
        if (micros_application_mmap(
            0, MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm
        ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
            return 2;
        }
        volatile uint32_t *code = (volatile uint32_t *)(uintptr_t)vm.address;
        code[0] = UINT32_C(0x00008067); /* ret */
        void (*fn)(void) = (void (*)(void))(uintptr_t)vm.address;
        fn(); /* Instruction Page Fault (scause=12) */
        return 4;
    }
    if (str_eq(mode, "bad-sp")) {
        if (micros_application_mmap(
            0, MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm
        ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
            return 2;
        }
        /*
         * Corrupt sp to an unmapped/unaligned address (0x1008), then fault in a
         * valid demand-zero mmap page (must resume without panicking kernel!),
         * then store to [sp - 8] so Sv39 cleanly faults with Store Page Fault (15).
         */
        __asm__ volatile(
            "mv sp, %1\n"
            "ld t0, 0(%0)\n"
            "sd t0, -8(sp)\n"
            :
            : "r"(vm.address), "r"(UINT64_C(0x1008))
            : "t0", "memory"
        );
        return 4;
    }
    if (str_eq(mode, "exit-clean")) {
        uint64_t a = 0;
        uint64_t b = 0;
        if (micros_application_mmap(
            0, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_POPULATE, &vm
        ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
            return 2;
        }
        a = vm.address;
        if (micros_application_mmap(
            MICROS_VM_DYNAMIC_BASE + UINT64_C(0x200000), 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
            MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
            MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_POPULATE, &vm
        ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
            return 3;
        }
        b = vm.address;
        ((volatile uint8_t *)(uintptr_t)a)[0] = 0x11;
        ((volatile uint8_t *)(uintptr_t)b)[0] = 0x22;
        if (micros_application_mprotect(
            a, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_NONE, &vm
        ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
            return 4;
        }
        /* Exit with active dynamic pages, 2 L0 tables, and 1 VM_HIDDEN page! */
        return 0;
    }
    return 99;
}

static bool test_demand_and_multi_table(uint64_t *base1_out, uint64_t *base2_out)
{
    struct micros_application_vm_result vm;
    const uint64_t second_l0_va = MICROS_VM_DYNAMIC_BASE + UINT64_C(0x200000);

    /* Reject W^X and write-only. */
    if (micros_application_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE | MICROS_VM_PROT_EXEC,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_ACCESS) {
        return false;
    }
    if (micros_application_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_ACCESS) {
        return false;
    }

    /* Map 4 demand-zero pages in L0 window #1. */
    if (micros_application_mmap(
        0, 4 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    *base1_out = vm.address;

    /* First load triggers Load Page Fault (13) -> verify zero-initialized! */
    volatile uint8_t *p0 = (volatile uint8_t *)(uintptr_t)(*base1_out);
    volatile uint8_t *p3 = (volatile uint8_t *)(uintptr_t)(*base1_out + 3 * MICROS_VM_DYNAMIC_PAGE_SIZE);
    for (size_t i = 0; i < MICROS_VM_DYNAMIC_PAGE_SIZE; ++i) {
        if (p0[i] != 0 || p3[i] != 0) {
            return false;
        }
    }
    /* Write distinct magic bytes to all 4 pages (pages 1 & 2 trigger Store Page Faults!). */
    for (size_t page = 0; page < 4; ++page) {
        volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)(*base1_out + page * MICROS_VM_DYNAMIC_PAGE_SIZE);
        for (size_t i = 0; i < 64; ++i) {
            p[i] = (uint8_t)(0x30 + page * 16 + i);
        }
    }

    /* Map 2 pages at fixed address in L0 window #2 (> 2 MiB away). */
    if (micros_application_mmap(
        second_l0_va, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_FIXED, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK
        || vm.address != second_l0_va) {
        return false;
    }
    *base2_out = vm.address;

    /* Overlapping FIXED mapping must return EXISTS. */
    if (micros_application_mmap(
        second_l0_va, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS | MICROS_VM_MAP_FIXED, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_EXISTS) {
        return false;
    }
    volatile uint8_t *q = (volatile uint8_t *)(uintptr_t)(*base2_out);
    q[0] = 0xAA;
    q[MICROS_VM_DYNAMIC_PAGE_SIZE] = 0xBB;
    return q[0] == 0xAA && q[MICROS_VM_DYNAMIC_PAGE_SIZE] == 0xBB
        && write_stdout("MICROS_VM_FAULT_DEMAND_PASS\n");
}

static bool test_mprotect_and_partial_munmap(uint64_t base1, uint64_t base2)
{
    struct micros_application_vm_result vm;

    /* Hide middle pages [1..3) with PROT_NONE. */
    if (micros_application_mprotect(
        base1 + MICROS_VM_DYNAMIC_PAGE_SIZE, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_NONE, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    /* Pages 0 and 3 remain intact. */
    volatile uint8_t *p0 = (volatile uint8_t *)(uintptr_t)base1;
    volatile uint8_t *p3 = (volatile uint8_t *)(uintptr_t)(base1 + 3 * MICROS_VM_DYNAMIC_PAGE_SIZE);
    if (p0[0] != 0x30 || p3[0] != 0x60) {
        return false;
    }
    /* Restore middle pages [1..3) to PROT_READ -> lazy restore must preserve exact bytes! */
    if (micros_application_mprotect(
        base1 + MICROS_VM_DYNAMIC_PAGE_SIZE, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    for (size_t page = 1; page <= 2; ++page) {
        volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)(base1 + page * MICROS_VM_DYNAMIC_PAGE_SIZE);
        for (size_t i = 0; i < 64; ++i) {
            if (p[i] != (uint8_t)(0x30 + page * 16 + i)) {
                return false;
            }
        }
    }
    /* Partial munmap of [1..3) -> mprotect across whole [0..4) must fail NOT_MAPPED! */
    if (micros_application_munmap(
        base1 + MICROS_VM_DYNAMIC_PAGE_SIZE, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    if (micros_application_mprotect(
        base1, 4 * MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_READ, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_NOT_MAPPED) {
        return false;
    }
    if (p0[0] != 0x30 || p3[0] != 0x60) {
        return false;
    }
    /* Unmap remaining regions (including gaps across base1). */
    if (micros_application_munmap(base1, 4 * MICROS_VM_DYNAMIC_PAGE_SIZE, &vm)
            != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK
        || micros_application_munmap(base2, 2 * MICROS_VM_DYNAMIC_PAGE_SIZE, &vm)
            != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    return write_stdout("MICROS_VM_FAULT_MPROTECT_PASS\n");
}

static bool test_exec_and_fence_i(void)
{
    struct micros_application_vm_result vm;

    if (micros_application_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    uint64_t code_va = vm.address;
    volatile uint32_t *code = (volatile uint32_t *)(uintptr_t)code_va;
    code[0] = UINT32_C(0x02a00513); /* addi a0, zero, 42 */
    code[1] = UINT32_C(0x00008067); /* ret */

    /* RW -> RX exercises PROT_EXEC + fence.i on do_protect_page. */
    if (micros_application_mprotect(
        code_va, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_EXEC, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    int (*fn)(void) = (int (*)(void))(uintptr_t)code_va;
    if (fn() != 42) {
        return false;
    }

    /* RX -> PROT_NONE -> RX exercises Instruction Page Fault restore + fence.i! */
    if (micros_application_mprotect(
        code_va, MICROS_VM_DYNAMIC_PAGE_SIZE, MICROS_VM_PROT_NONE, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    if (micros_application_mprotect(
        code_va, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_EXEC, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    if (fn() != 42) {
        return false;
    }
    if (micros_application_munmap(code_va, MICROS_VM_DYNAMIC_PAGE_SIZE, &vm)
            != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    return write_stdout("MICROS_VM_FAULT_EXEC_PASS\n");
}

static bool test_fault_containment(void)
{
    struct micros_application_vm_result vm;

    /* Parent holds its own dynamic page across all child faults. */
    if (micros_application_mmap(
        0, MICROS_VM_DYNAMIC_PAGE_SIZE,
        MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE,
        MICROS_VM_MAP_PRIVATE | MICROS_VM_MAP_ANONYMOUS, &vm
    ) != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    uint64_t parent_va = vm.address;
    volatile uint8_t *sentinel = (volatile uint8_t *)(uintptr_t)parent_va;
    for (size_t i = 0; i < 64; ++i) {
        sentinel[i] = (uint8_t)(0x5A ^ i);
    }

    if (!run_child_expect("null", MICROS_PM_EXIT_FAULT, 13)
        || !run_child_expect("ro-write", MICROS_PM_EXIT_FAULT, 15)
        || !run_child_expect("none-read", MICROS_PM_EXIT_FAULT, 13)
        || !run_child_expect("nx-exec", MICROS_PM_EXIT_FAULT, 12)
        || !run_child_expect("bad-sp", MICROS_PM_EXIT_FAULT, 15)
        || !run_child_expect("exit-clean", MICROS_PM_EXIT_NORMAL, 0)) {
        return false;
    }

    for (size_t i = 0; i < 64; ++i) {
        if (sentinel[i] != (uint8_t)(0x5A ^ i)) {
            return false;
        }
    }
    if (micros_application_munmap(parent_va, MICROS_VM_DYNAMIC_PAGE_SIZE, &vm)
            != MICROS_APPLICATION_CLIENT_OK || vm.result != MICROS_VM_USER_RESULT_OK) {
        return false;
    }
    return write_stdout("MICROS_VM_FAULT_CONTAINMENT_PASS\n");
}

int micros_application_main(int argc, char *argv[], char *envp[])
{
    uint64_t base1 = 0;
    uint64_t base2 = 0;

    (void)envp;
    if (argc >= 2) {
        return run_child_mode(argv[1]);
    }
    if (!test_demand_and_multi_table(&base1, &base2)
        || !write_via_direct_mmap_grant(base2, "MICROS_VM_FAULT_GRANT_PASS\n")
        || !test_mprotect_and_partial_munmap(base1, base2)
        || !test_exec_and_fence_i()
        || !test_fault_containment()) {
        (void)write_stdout("MICROS_VM_FAULT_PROBE_FAIL\n");
        return 1;
    }
    return 0;
}

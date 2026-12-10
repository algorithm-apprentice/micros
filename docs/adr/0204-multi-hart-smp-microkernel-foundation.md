# ADR-0204: Multi-Hart SMP Microkernel Foundation (OpenSBI HSM/sIPI/RFENCE, Kernel Spinlock, Remote TLB Shootdown, and Work-Stealing)

- Status: Accepted
- Date: 2026-12-10
- Related: ADR-0009, ADR-0033, ADR-0081, ADR-0147, ADR-0185, ADR-0203

## Context

With [ADR-0203](0203-posix-2024-libintl-message-utilities-and-complete-conformance.md)
merged, `micros` achieves full audited IEEE Std 1003.1-2024 Base conformance
(`conformance_scope: "posix_2024_complete"`, `SOM-01`..`SOM-28` complete).

From first principles, the remaining work separating `micros` from a
general-purpose, multi-core, networked microkernel operating system orders
naturally from hardest/most foundational to easiest:

1. **Stage A (Kernel Concurrency & Execution)**: Multi-hart SMP bring-up and
   synchronization (this ADR), followed by true 1:1 preemptive kernel-scheduled
   `<pthread.h>` threads.
2. **Stage B (External Networking)**: User-space VirtIO-Net driver and
   user-space `NET` TCP/IP/UDP/ICMP/ARP/DNS stack integrated into VFS sockets
   (`FUT-01`, `OPT-03`).
3. **Stage C (Scaling Ceilings & Unified Persistent-Root OS)**: Large
   demand-paged ELF images beyond 31 pages, dynamic `argv`/`envp` capacity, and
   one unified persistent MFS bootable OS image containing all servers, `/bin/sh`,
   and all mandatory utilities together.
4. **Stage D (Microkernel Hot-Path Closure)**: Remaining 15 B09-B12 MINIX
   baseline audit items (`TTY03`, `RAM01`-`RAM05`, `VFS01`-`VFS05`,
   `LIFE01`-`LIFE02`).
5. **Stage E (High-Value Optional POSIX Groups & XSI)**: `OPT-01`..`OPT-05`
   (`<spawn.h>`, `fdatasync`, `mlock`, CPU clock IDs, `make`, `vi`) and `XSI-01`.

`micros` already keeps process, thread, endpoint, and hart objects distinct
(`MICROS_HART_CAPACITY = 8`, `MICROS_THREAD_CAPACITY = 128`), stores per-hart
trap stacks, per-hart ready queues, per-hart timer state, and per-hart
accounting inside `struct micros_hart`, and routes S-mode traps via per-hart
`sscratch`/`tp`. The single-hart limitation was intentionally enforced as a
checked policy (`max_harts = 1`) rather than a structural collapse.

## Decision

Deliver Stage A1: a single unified SMP-capable RISC-V64 microkernel that runs
identically on `-smp 1` (zero regressions on all existing single-hart gates)
and brings up all discovered secondary harts (up to `MICROS_HART_CAPACITY = 8`)
on `-smp 2..8`:

1. **FDT `/cpus` Hart Discovery**:
   - Extend `include/micros/fdt.h` and `kernel/platform/fdt.c` so
     `micros_fdt_parse_memory_map()` scans `/cpus/cpu@*` nodes (`device_type =
     "cpu"`, `reg`, optional `status != "disabled"`), deduplicating hardware
     hart IDs, and populates `cpu_count` and `cpu_hart_ids[MICROS_FDT_MAX_CPUS]`
     (up to `MICROS_HART_CAPACITY`).
   - On `-smp 1`, `max_harts` remains `1`, preserving exact `MICROS_OBJECTS_READY`
     compatibility across all existing single-hart tests. On `-smp N` (`N > 1`),
     `max_harts = N` and all secondary harts are registered in `kernel_objects`
     with dedicated 16 KiB primary and 4 KiB emergency trap stacks.

2. **OpenSBI v1.0 HSM, sIPI, and RFENCE Extensions**:
   - Extend `arch/riscv64/platform.h` and `arch/riscv64/sbi.c` with:
     - `sbi_hart_start(hartid, start_addr, opaque)` (`SBI_EXT_HSM = 0x48534d`)
     - `sbi_send_ipi(hart_mask, hart_mask_base)` (`SBI_EXT_IPI = 0x735049`)
     - `sbi_remote_fence_i(hart_mask, hart_mask_base)`
       (`SBI_EXT_RFENCE = 0x52464e43`, FID `0`)
     - `sbi_remote_sfence_vma(hart_mask, hart_mask_base, start_addr, size)`
       (`SBI_EXT_RFENCE = 0x52464e43`, FID `1`)
   - Add `micros_secondary_hart_entry` in `arch/riscv64/boot.S` which loads the
     per-hart primary stack, activates the shared kernel Sv39 `satp`, and enters
     `micros_smp_secondary_main(hart_id, hart_ptr)` to install per-hart `stvec`/
     `sscratch`/`tp`, enable `STIE | SSIE`, publish its online bit, and enter
     `micros_scheduler_idle_pivot(hart)`.

3. **Kernel SMP Synchronization (IRQ-Disabled Ticket Spinlock)**:
   - Implement a portable, host-tested ticket spinlock (`kernel/smp/smp_core.{h,c}`)
     using RISC-V RV64A acquire/release atomics (`__atomic_fetch_add` /
     `__atomic_load_n` / `__atomic_store_n`).
   - Because all servers (VM, PM, VFS, MFS, BLK, TTY, DS, SCHED, RS) and user
     applications execute concurrently in U-mode across harts, a single
     IRQ-disabled Big Kernel Spinlock (`micros_smp_kernel_lock`) acquired on
     S-mode trap entry (`micros_trap_dispatch`) and idle selection
     (`micros_scheduler_idle_select`), and released right before U-mode `sret`
     or `wfi` idle (`publish_idle_return`, `micros_scheduler_idle_select`,
     `micros_trap_dispatch` return), provides linearizable, deadlock-free
     protection of all kernel tables with zero lock-order inversions.
   - Move `selected_context` and `selected_root` in `scheduler_runtime_context`
     to per-hart slots indexed by `hart_slot` so concurrent U-mode returns never
     alias.

4. **Supervisor Software Interrupt (`SSIP`) & Remote Sv39 TLB Shootdown**:
   - Extend `arch/riscv64/interrupt.h` with `MICROS_RISCV_SIE_SSIE` and
     `MICROS_RISCV_SIP_SSIP`, and `kernel/trap/trap_route_core.{h,c}` with
     `MICROS_TRAP_INTERRUPT_USER_SOFTWARE` and
     `MICROS_TRAP_INTERRUPT_SUPERVISOR_SOFTWARE`.
   - When `SSIP` fires, clear `sip.SSIP`, mark `hart->reschedule_pending = true`,
     and transition idle harts from `IDLE` to `KERNEL` accounting so `idle_wait`
     immediately runs `micros_scheduler_idle_select(hart)`.
   - On every page-table publish (`micros_riscv_publish_page_table()` and
     `micros_riscv_publish_page_table_address(vaddr)`), when more than one hart
     is online, broadcast `sbi_remote_sfence_vma()` to all other online harts.
     Because OpenSBI RFENCE executes via M-mode software interrupts (which
     preempt S-mode even when `sstatus.SIE == 0`), issuing RFENCE under
     `micros_smp_kernel_lock` is deadlock-free.

5. **Per-Hart Context Resolution & Multi-Hart Work-Stealing**:
   - Replace hardcoded `boot_hart_handle` lookups in `syscall_context.c`,
     `trap_fault.c`, `scheduler_{return,idle,interrupt}.c`, `vm_dynamic_syscall.c`,
     `user_execution*.c`, `pm_control_*.c`, `panic_trace.c`, and
     `shell_test_runtime.c` with current-hart resolution from `hart` / `tp`.
   - Lift `registered_hart_count != 1` gates where multi-hart execution is valid.
   - When a hart's local ready queue is empty before entering idle, steal the
     highest-priority runnable thread from another online hart (`ready_count > 0`,
     updating `thread->scheduler_hart` cleanly under `micros_smp_kernel_lock`).
   - Whenever a thread becomes runnable while any other online hart is idle,
     kick an idle hart via `sbi_send_ipi()`.
   - External PLIC interrupts remain routed to hardware hart 0 S-mode
     (PLIC context 1, verified online during SMP initialization, with PLIC
     re-initialized after OpenSBI secondary-hart warm init and `sie.SEIE`
     synced across harts), while all harts handle local `STIP` timers and
     `SSIP` IPIs.
   - Executable code writes broadcast remote I-cache synchronization via
     `micros_riscv_publish_instructions()` (`fence.i` + `sbi_remote_fence_i`).
   - Propagate the live online hart count to user space (`struct micros_load_info`
     / `sysconf(_SC_NPROCESSORS_CONF)` and `sysconf(_SC_NPROCESSORS_ONLN)`).

6. **Verification**:
   - Host unit tests: `fdt-parser` (`/cpus` parsing), `trap-route` (`SSIP`
     routing), and new `smp-core` (multi-threaded ticket-spinlock contention
     stress test under ASan/UBSan + hart-mask and work-stealing model tests).
   - RISC-V64 QEMU SMP gate (`test-qemu-smp`, `-smp 4`): boots 4 harts via
     OpenSBI HSM, verifies `MICROS_SMP_READY harts=0x...04 online=0x...04`,
     verifies `sysconf(_SC_NPROCESSORS_ONLN) == 4`, runs 4 concurrent user
     processes performing a lock-free shared-memory atomic barrier and
     1000-round cache-line ping-pong (proving true hardware parallelism),
     exercises concurrent `fork()` + COW store-fault + `mprotect()` remote TLB
     shootdown across harts, and verifies exact `resources=baseline` teardown.

## Consequences

- `micros` executes user processes and user-space servers in true parallel
  across multiple RISC-V64 harts on QEMU `virt` (`-smp 2..8`) with hardware
  TLB coherence and work-stealing scheduling.
- Single-hart `-smp 1` behavior and all existing native and QEMU test contracts
  remain completely unchanged.
- Establishes the exact concurrency foundation required by Stage A2 (true 1:1
  kernel-scheduled preemptive POSIX threads).

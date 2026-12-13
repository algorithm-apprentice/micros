# ADR-0243: Multi-Hart Kernel Statistical Profiler and Live VM/Scheduler Telemetry

- Status: Accepted
- Date: 2026-12-13
- Related:
  - [ADR-0204](0204-multi-hart-smp-microkernel-foundation.md)
  - [ADR-0220](0220-vfs-character-devices-and-procfs.md)
  - [ADR-0223](0223-unified-11-service-resilient-control-plane.md)
  - [ADR-0230](0230-proc-net-and-system-introspection-utilities.md)
  - [ADR-0235](0235-vfs-chroot-and-sticky-directory-protections.md)
  - [ADR-0240](0240-live-syscall-tracing-wx-text-patching-and-debugging-toolchain.md)

## Context

`micros` boots a 4-hart RISC-V64 SMP microkernel with 11 isolated services,
dynamic virtual memory (`mmap`, COW `fork`, file-backed shared mappings), and a
debugging toolchain (`strace`, `mdb`, `readelf`, `objdump`). However, the
system lacks live kernel performance monitoring and statistical CPU profiling:

1. Kernel hot paths record only aggregate load averages (`micros_load_info`)
   with no per-hart CPU time split (`user`/`kernel`/`idle`), no interrupt or
   TLB-shootdown counters, no hardware context-switch totals, and no syscall
   ABI operation histogram.
2. The kernel has no timer-interrupt statistical instruction-pointer (`sepc`)
   and caller (`ra`) sampler, so engineers cannot profile hot functions across
   multi-hart workloads.
3. The isolated `VM` server tracks dynamic regions, demand-zero pages, COW
   splits, and shared mappings internally, but does not export live fault or
   memory-pressure telemetry to `/proc`.
4. Userland has no `perf` statistical profiler or `vmstat` virtual-memory
   telemetry utility.

## Decision

### 1. Kernel Performance Counters and Statistical Timer Sampler (`kernel/perf/`)

Add a bounded, zero-allocation, O(1) kernel performance subsystem
(`kernel/perf/perf_core.{h,c}`) executing under the existing serialized trap
big-kernel-lock (`smp_kernel_lock`):

- **Per-hart counters** (`struct micros_perf_hart_info`, 96 bytes, indexed by
  hart slot `0..MICROS_HART_CAPACITY - 1`): `user_ticks`, `kernel_ticks`,
  `idle_ticks`, `timer_irqs`, `ext_irqs`, `soft_irqs`, `syscalls`,
  `context_switches`, `page_faults`, and `tlb_shootdowns`.
- **Global syscall ABI histogram** (`syscall_counts[32]`): indexed by
  `enum micros_syscall_abi_operation` (`0` for out-of-range operations,
  `1..26` for defined kernel ABI operations), incremented in
  `trap_handle_user_ecall`.
- **Statistical timer-interrupt PC/RA sampler**:
  - Static 512-entry circular ring buffer of `struct micros_perf_sample`
    (40 bytes each: monotonic `seq`, `timestamp_ns`, `pc = frame->sepc`,
    `ra = frame->ra`, `endpoint`, `hart_id`, `thread_slot`, and mode `flags`
    bitmask `USER | KERNEL | IDLE`).
  - Disabled by default (near-zero overhead when inactive). When enabled,
    records a sample every `period_ticks` (`[1, 1000]`) per hart, filtered by
    `sampler_flags` and `target_endpoint` (`MICROS_ENDPOINT_ANY` or a
    canonical process endpoint).
  - On ring overflow, overwrites the oldest unread entry and increments
    `dropped_samples` so sampling never stalls or allocates.
  - On supervisor timer interrupts, idle vs. active kernel mode is classified
    from `hart->accounting_owner` prior to transitioning accounting state.

### 2. Acyclic Telemetry Control Plane (`SCHED_CONTROL`, `SCHED`, and `VM`)

No new kernel syscall numbers or kernel privilege bits are added:

- Extend `MICROS_SYSCALL_ABI_SCHED_CONTROL` (exclusively authorized to
  `SCHED`) with three subcommands:
  - `MICROS_SCHED_CONTROL_PERF_QUERY` (`6`): copies
    `struct micros_perf_snapshot` (1120 bytes) to `SCHED`.
  - `MICROS_SCHED_CONTROL_PERF_CONTROL` (`7`): validates and applies
    `START`, `STOP`, or `RESET` directly from syscall register arguments.
  - `MICROS_SCHED_CONTROL_PERF_DRAIN` (`8`): atomically peeks up to
    `MICROS_PERF_DRAIN_MAX` (`32`) samples into
    `struct micros_perf_sample_batch` (1312 bytes), copies to `SCHED`, and
    commits the ring tail advance only on `MICROS_SYSCALL_ABI_OK`.
- Extend `SCHED` IPC (`include/micros/sched.h`) with
  `MICROS_SCHED_MESSAGE_PERF_QUERY` (`0x00070007`),
  `MICROS_SCHED_MESSAGE_PERF_CONTROL` (`0x00070008`), and
  `MICROS_SCHED_MESSAGE_PERF_DRAIN` (`0x00070009`).
- Permit `VFS` to call `SCHED` in `FULL_OS` manifests (`optional_vfs` already
  allows `SCHED` in non-MFS profiles; mirror that optional edge for
  `mfs_root`). Because `SCHED` calls only `DS`, `VFS -> SCHED -> DS`
  preserves the strictly acyclic synchronous IPC graph. `VFS` resolves and
  caches `service.sched` through `DS` and transparently re-resolves on dead
  endpoint errors so `RS` restarts of `SCHED` recover automatically.
- Extend `VM` dynamic user IPC (`include/micros/vm_dynamic.h`) with
  `MICROS_VM_MESSAGE_QUERY_STATS` (`0x0005001b`), authorized exclusively to
  `VFS` (`is_vfs_endpoint`), copying `struct micros_vm_stats_snapshot`
  (168 bytes) via a `VFS` write grant.

### 3. `/proc` Performance and VM Telemetry Surface (`servers/vfs/`)

Expose live procfs endpoints inside `VFS`:

- `/proc/stat` (`0444`): aggregate and per-hart `cpu`/`cpu<N>` tick rows,
  `intr`, `ctxt`, `syscalls`, `page_faults`, `tlb_shootdowns`,
  `procs_running`, and `procs_blocked`.
- `/proc/vmstat` (`0444`): live `VM` frame gauges (`nr_total_pages`,
  `nr_free_pages`, `nr_wired_pages`, `nr_dynamic_pages`,
  `nr_page_table_pages`, `nr_active_regions`, `nr_shared_objects`,
  `nr_shared_pages`) and monotonic fault/operation counters (`pgfault`,
  `pgalloc_zero`, `pgcow_split`, `pgcow_promote`, `pgfault_file`,
  `pgfault_shared`, `pgfault_kill`, `vm_mmap`, `vm_munmap`, `vm_mprotect`).
- `/proc/meminfo` (`0444`): preserves existing `Vfs*` keys and appends live
  `MemTotal`, `MemFree`, `MemWired`, and `MemDynamic` kB rows when `VM` stats
  are available.
- `/proc/perf/` (`0555`):
  - `/proc/perf/stat` (`0444`): sampler configuration, buffer/drop totals, and
    the full kernel syscall ABI operation histogram.
  - `/proc/perf/samples` (`0400`, **root-only**, `euid == 0` enforced on both
    `open` and `read`, blocked inside `chroot`): enforces single-active-open
    exclusion (`EBUSY` on concurrent opens; `dup`/`fork` share the open file)
    and drains buffered PC/RA samples in bounded streaming batches
    (`seq ts_ns pid ep_hex hart tid mode pc ra`) with residual buffering so
    arbitrary short `read()` sizes never drop or corrupt lines and every `open`
    terminates cleanly.
  - `/proc/perf/ctl` (`0200`, **root-only**, `euid == 0` enforced on both
    `open` and `write`, blocked inside `chroot`): canonical ASCII control
    parser (`servers/vfs/vfs_perf_ctl.c`) accepting
    `start [period=<1..1000>] [pid=<0|pid>] [mode=all|user|kernel|idle]`,
    `stop`, and `reset`.

### 4. Pure-POSIX Userland Utilities (`/bin/perf` and `/bin/vmstat`)

Extend `/bin/dbgutils` (`user/posix_dbg_utils/`, reusing its existing ELF64
`.symtab` loader and symbol resolver with zero code duplication) with two pure
POSIX utilities (expanding `/bin` from 165 to 167 utilities):

- `/bin/perf`:
  - `perf list`: enumerates supported hardware, software, VM, and IPC events.
  - `perf stat [-- cmd args...]`: snapshots `/proc/stat`, `/proc/vmstat`, and
    `/proc/perf/stat` before and after running `cmd`, reporting per-hart CPU
    ticks, interrupts, context switches, page faults, COW splits, TLB
    shootdowns, and top syscall ABI operations.
  - `perf record [-c period] [-p pid] [-m all|user|kernel|idle] [-o file] [-e elf] [-d ms] [-- cmd args...]`:
    drives `/proc/perf/ctl` and drains `/proc/perf/samples` continuously to a
    structured `perf.data` trace file.
  - `perf report [-i file] [-e elf] [-g] [-n topN]`: resolves sampled `pc`
    (and caller `ra` under `-g`) against ELF64 `.symtab` symbols and prints a
    descending overhead table.
  - `perf top [-d ms] [-n topN] [-e elf] [-p pid] [-c period]`: bounded live
    profiling window with immediate symbol-resolved summary.
- `/bin/vmstat`:
  - `vmstat [delay [count]]`: periodic virtual-memory, fault, interrupt,
    context-switch, and CPU tabular monitor.
  - `vmstat -s`: detailed event counter summary.
  - `vmstat -c`: per-hart CPU and interrupt breakdown.

## Consequences

- `micros` gains production-grade SMP performance observability and
  symbol-resolved statistical profiling with zero new kernel syscall numbers
  and zero privilege-escalation paths to unprivileged or chrooted processes.
- Kernel trap hot-path overhead is O(1) counter increments when profiling is
  disabled, and bounded ring insertion when enabled.
- All new subsystems (`kernel/perf/`, `servers/sched/`, `servers/vm/`,
  `servers/vfs/vfs_perf_ctl.c`, `user/posix_dbg_utils/dbg_{perf,vmstat}.c`)
  have dedicated host ASan/UBSan unit and randomized model tests as well as
  4-hart QEMU full-OS end-to-end validation.

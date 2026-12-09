# ADR-0185: Runnable-Load Accounting, History, and System-Wide Process/Service Inspection (SOM-21, SOM-22)

- Status: Accepted
- Date: 2026-12-09
- Advances: `SOM-21` (Runnable-load accounting, history, and public query), `SOM-22` (System-wide process/service inspection)

## Context

`micros` tracks per-thread CPU ticks, voluntary/involuntary switches, and
kernel/idle hart ticks (`SOM-26`, ADR-0183), and exposes a PM-owned user
process snapshot via `MICROS_PM_MESSAGE_PROCESS_LIST` for `/bin/ps`. However,
two staged omissions remain in `docs/research/posix-staged-omission-manifest.md`:

- **`SOM-21` (Runnable-load accounting, history, and public query):** There is
  no O(1) runnable-thread counter, no periodic MINIX `kloadinfo`-style circular
  load-history ring, no exponentially weighted moving load average (1m/5m/15m),
  no `SCHED`/`DS` load publication, and no public `<stdlib.h>` `getloadavg()` or
  `<sys/sysinfo.h>` query path.
- **`SOM-22` (System-wide process/service inspection):** `/bin/ps` lists
  PM-owned user applications only. Bootstrap and system services (`vm`, `pm`,
  `tty`, `ramfs`, `vfs`, `ds`, `sched`, `rs`, `blk`, `mfs`) and live kernel
  thread/priority/CPU/RSS attributes are invisible to process inspection, and
  `RS` supports single-label `QUERY` but not full service enumeration (`LIST`).

## Decision

### 1. Kernel Mechanism: O(1) Ready Count and Circular Load History (`SOM-21`)

All policy stays in user space; the kernel provides bounded, O(1) accounting
and strictly gated read-only export mechanisms:

- **O(1) Ready Count (`struct micros_hart.ready_count`):**
  - Maintained incrementally on every ready-queue enqueue (`++hart->ready_count`)
    and dequeue (`--hart->ready_count`) in `kernel/scheduler/scheduler_core_queue.c`
    and validated against exact priority-queue lengths in
    `kernel/scheduler/scheduler_core_validate.c`.
  - Avoids scanning ready queues or process tables on timer interrupts.
- **Circular Load-History Ring (`kernel/scheduler/load_accounting.c`):**
  - Fixed-size state (`MICROS_LOAD_HISTORY_SLOTS = 64`, `uint16_t history[64]`)
    sampled from `micros_scheduler_handle_user_timer()` at a fixed cadence
    (`MICROS_LOAD_SAMPLE_INTERVAL_TICKS = 1000000`, i.e., `100 ms` on the
    `10 MHz` RISC-V timebase).
  - Multi-interval gaps (such as idle `wfi` periods) advance cleanly using a
    bounded step count (`<= MICROS_LOAD_HISTORY_SLOTS`), ensuring deterministic
    history rollover and fresh timestamps without spinning.
  - Updates 1-minute, 5-minute, and 15-minute exponentially weighted moving
    averages internally in Q32.32 integer fixed-point (eliminating Q16.16
    steady-state rounding deadzones with zero floating-point operations in the
    kernel), exporting Q16.16 (`MICROS_LOAD_FIXED_SCALE = 65536`, matching
    `SI_LOAD_SHIFT = 16`):
    - `ALPHA_1M_Q32 = 7152317` (`round((1 - exp(-0.1 / 60)) * 2^32)`)
    - `ALPHA_5M_Q32 = 1431417` (`round((1 - exp(-0.1 / 300)) * 2^32)`)
    - `ALPHA_15M_Q32 = 477192` (`round((1 - exp(-0.1 / 900)) * 2^32)`)
  - Exports `struct micros_load_info` (256 bytes, `_Static_assert` locked):
    `version`, `size`, `fixed_scale`, `history_capacity`, `current_runnable`
    (live instantaneous sum of `ready_count` across live harts at query time),
    `last_slot`, `live_processes`, `live_threads`, `sample_count`,
    `sample_interval_ticks`, `last_sample_counter`, `uptime_ns`, `idle_ns`,
    `kernel_ns`, `avg_1m`, `avg_5m`, `avg_15m`, and `history[64]`.
- **Gated Kernel Export Syscalls:**
  - `MICROS_SCHED_CONTROL_QUERY_LOAD = 5` (under `SCHED_CONTROL`, strictly
    post-seal, callable only by `MICROS_KERNEL_OPERATION_SCHED_CONTROL`).
  - `MICROS_PM_CONTROL_QUERY_LOAD = 24` (under `PM_CONTROL`, strictly
    post-seal, callable only by `MICROS_PRIVILEGE_PROFILE_PM`).

### 2. Kernel Mechanism: Atomic System Process/Service Snapshot (`SOM-22`)

- **`MICROS_PM_CONTROL_SYSTEM_SNAPSHOT = 25` (under `PM_CONTROL`, strictly post-seal, PM-only):**
  - Captures an atomic read-only snapshot of every live process slot in
    `struct micros_kernel_objects` (0..63) enriched with canonical bootstrap
    service names from `bootstrap_state->manifest` into PM's user buffer as
    `struct micros_kernel_system_snapshot` (`64 + 64 * 56 = 3648 <= 4096` bytes):
    - Header: `version`, `size`, `record_count`, `live_threads`, `uptime_ns`.
    - Per-process entry (`struct micros_kernel_process_info`, 56 bytes):
      `endpoint`, `privilege_profile`, `runtime_flags`, `priority`,
      `thread_count`, `ready_linked`, `name_length`, `cpu_ms`, `rss_kib`,
      `voluntary_switches`, `involuntary_switches`, `name[16]`.
  - Contains factual kernel state only; all formatting, sorting, POSIX PID/UID
    merging, and access policy stay in PM and user utilities.

### 3. User Services: `SCHED`/`DS`, `RS`, and `PM`

- **`SCHED` (`servers/sched/`):**
  - Adds `MICROS_SCHED_MESSAGE_QUERY_LOAD = 0x00070006` (grant-copies
    `struct micros_load_info` to caller) and, on balance ticks
    (`MICROS_KERNEL_EVENT_SCHED_BALANCE`), publishes `"sched.load.runnable"`
    and `"sched.load.samples"` (`u64`) to `DS` when `DS` is bound.
- **`RS` (`servers/rs/rs_core.c`):**
  - Adds `MICROS_RS_MESSAGE_LIST = 0x0008000b`: copies all active managed RS
    service records (`struct micros_rs_service_info`, 64 bytes per service:
    label, endpoint, state, restart_count, instance_id, priority, quantum) into
    a caller write grant, returning the count in `payload[32]`.
- **`PM` (`servers/pm/`):**
  - Adds `MICROS_PM_MESSAGE_LOAD_INFO = 0x00010020`: calls
    `MICROS_PM_CONTROL_QUERY_LOAD` and grant-copies `struct micros_load_info`
    to the calling application.
  - Extends `MICROS_PM_MESSAGE_PROCESS_LIST` (`0x00010006`):
    - `flags == 0`: preserves existing 64-byte `struct micros_pm_process_snapshot_record`
      PM-only application snapshot byte-for-byte.
    - `flags == MICROS_PM_PROCESS_LIST_FLAG_SYSTEM (0x1)`: calls
      `MICROS_PM_CONTROL_SYSTEM_SNAPSHOT`, merges live kernel system services
      and PM-owned processes (including zombies, PIDs, PPIDs, PGIDs, UIDs,
      live kernel priority, thread count, READY/SERVICE/REAPER/TTY flags,
      `cpu_ms`, and `rss_kib`) into sorted 64-byte
      `struct micros_pm_system_snapshot_record` entries (up to 64 records =
      4096 bytes) using PM's existing `process_snapshot_page`.

### 4. Public POSIX/BSD Library and Userland Utilities

- **Public Headers & Freestanding Libc (`lib/posix/posix_sysinfo.c`):**
  - `include/posix/stdlib.h`: declares `int getloadavg(double loadavg[], int nelem);`.
    Converts Q16.16 fixed-point load averages into bit-exact IEEE-754 binary64
    `double` bit patterns using pure integer operations (zero soft-float /
    `libgcc` helpers required on `-march=rv64imac`).
  - `include/posix/sys/sysinfo.h`: defines `SI_LOAD_SHIFT = 16`,
    `struct sysinfo`, `int sysinfo(struct sysinfo *info)`, and
    `int getloadinfo(struct micros_load_info *info)`.
  - `include/micros/application_client.h`: adds `micros_application_load_info()`
    and `micros_application_system_process_list()`.
- **Utilities (`/bin/ps` and `uptime`):**
  - `user/commands/ps.c`: keeps 0-argument `ps` output (`PID PPID STATE COMMAND`)
    100% backwards-compatible, and adds POSIX options `-e`, `-A`, `-f`,
    `-p <pid>`, and `-o <fields>` (`pid,ppid,pgid,uid,pri,rss,time,stat,comm,args`)
    backed by `MICROS_PM_PROCESS_LIST_FLAG_SYSTEM` so `-e`/`-A` exposes live
    bootstrap/system services (`[vm]`, `[pm]`, `[tty]`, `[ramfs]`, `[vfs]`, ...)
    coherently alongside user processes (`init`, `sh`, applications).
  - `user/posix_utils/pu_sys.c`: adds `uptime` displaying uptime, live process
    count, and Q16.16 1m/5m/15m load averages via `sysinfo()`.

## Consequences

- Zero policy enters kernel mode; `ready_count` updates are O(1) on scheduler
  hot paths and load sampling uses bounded O(1) work per timer tick.
- `micros-pm-service.elf` remains within its 32-page resident limit and
  existing `ps` / `test-qemu-shell` transcripts remain unchanged.
- Both `SOM-21` and `SOM-22` reach full native and real RISC-V64 QEMU closure.

## Verification

- Native host tests (ASan/UBSan): `load-accounting` (O(1) `ready_count`,
  100 ms cadence, 64-slot history rollover, multi-interval catch-up, EWMA
  convergence, query freshness), `pm-lifecycle` (`QUERY_LOAD`, `SYSTEM_SNAPSHOT`),
  `sched-control` / `sched-core` (`QUERY_LOAD` + DS publication), `rs-core`
  (`RS_MESSAGE_LIST`), `pm-service-requests` / `pm-protocol` (`LOAD_INFO` +
  `PROCESS_LIST_FLAG_SYSTEM`), `application-client`, `posix-libc`
  (`getloadavg`, `sysinfo`, `getloadinfo`), `init-shell-user` (`ps -e/-f/-o`),
  and `posix-utils` (`uptime`).
- RISC-V64 QEMU end-to-end gate (`test-qemu-sysinfo`): verifies live
  `sysinfo()`, `getloadinfo()`, and `getloadavg()`, deterministic CPU-load
  burst raising `current_runnable`, advancing `sample_count` and `history[]`,
  and returning to baseline after child exit, plus `ps -e` / `ps -ef` /
  `ps -o` showing live system services and user processes coherently alongside
  unchanged default `ps` and clean post-init resource restoration.

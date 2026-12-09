# ADR-0184: Production Shutdown and Reboot Policy (SOM-27)

- Status: Accepted
- Date: 2026-12-09
- Advances: `SOM-27` (Production shutdown and reboot policy), Milestone 7 / Step 16 closure and Milestone 9/10 system lifecycle

## Context

`micros` currently powers down QEMU only from test-only kernel harness hooks
(such as `init_shell_test_process_report` in `kernel/tests/shell/shell_test_report.c`)
after authenticated test markers complete. There is no production shutdown or
reboot authority, no root-credential authorization gate for shutdown requests,
no ordered user-process quiesce (`SIGTERM` grace timeout followed by `SIGKILL`
escalation), no VFS/MFS clean-unmount flush path, no Reincarnation Server (`RS`)
reverse-dependency service-shutdown request, and no privileged kernel reset
mechanism reachable by production `PM`.

`docs/research/posix-staged-omission-manifest.md` tracks this boundary under
`SOM-27`:

> Authenticated shutdown authority, authorization failures under the current
> identity policy, ordered process/service quiesce, timeout/failure policy,
> and final reboot/poweroff.

Since `SOM-01` (`DS`/`RS`), `SOM-05` (`MFS`/`BLK`), `SOM-09` (POSIX signals),
`SOM-10` (PM hardware timers), `SOM-11` (real/effective credentials), and
`SOM-17` (public POSIX headers and freestanding libc) are already complete,
`SOM-27` can deliver a clean, least-privilege, end-to-end production shutdown
and reboot design without placing policy in the kernel.

## Decision

### 1. Kernel Mechanism: `MICROS_PM_CONTROL_SHUTDOWN` (Command 23)

All shutdown policy (credentials, process signaling, grace timing, service
quiesce) stays in user space (`PM`, `VFS`, `RS`, `MFS`, `BLK`). The kernel
adds one strictly bounded, PM-exclusive mechanism under `PM_CONTROL`
(operation 13):

- `MICROS_PM_CONTROL_SHUTDOWN = 23`:
  - `a1 = reset_mode`:
    - `MICROS_PM_SHUTDOWN_POWEROFF = 1`
    - `MICROS_PM_SHUTDOWN_REBOOT = 2`
    - `MICROS_PM_SHUTDOWN_HALT = 3`
  - `a2..a6 = 0`.
- **Authority & Gate:**
  - Exclusively callable by `MICROS_PRIVILEGE_PROFILE_PM` (enforced by existing
    `PM_CONTROL` profile check; all other services and applications receive
    `MICROS_SYSCALL_ABI_UNAUTHORIZED`).
  - Strictly post-seal: `bootstrap->phase == MICROS_BOOTSTRAP_PHASE_SEALED`
    (pre-seal calls fail with `MICROS_SYSCALL_ABI_STATE`).
  - Invalid `reset_mode` or nonzero `a2..a6` fails with
    `MICROS_SYSCALL_ABI_ARGUMENT` with zero state mutation.
- **Commit Behavior (Irreversible):**
  1. Disables supervisor timer interrupts (`riscv_timer_interrupt_disable()`)
     and invokes `micros_panic_seize()` to mask interrupts, disable PLIC and
     dynamic IRQ routes, and transition UART0 safely to polled kernel mode.
  2. Emits a single canonical status line (`MICROS_SYSTEM_SHUTDOWN mode=poweroff`,
     `mode=reboot`, or `mode=halt`) and drains UART0 (`uart_flush()`).
  3. Invokes OpenSBI SRST (`sbi_system_reset()`):
     - `POWEROFF`: `SBI_RESET_TYPE_SHUTDOWN (0)`, `SBI_RESET_REASON_NONE (0)`
     - `REBOOT`: `SBI_RESET_TYPE_COLD_REBOOT (1)`, `SBI_RESET_REASON_NONE (0)`
     - `HALT`: remains in an interrupts-disabled `wfi` halt loop.
  4. If `sbi_system_reset()` unexpectedly returns, enters an interrupts-disabled
     `wfi` halt loop rather than returning to user space.

### 2. VFS Quiesce & Sync (`MICROS_VFS_CONTROL_QUIESCE` = 17, `MICROS_VFS_MESSAGE_SYNC`)

- **`MICROS_VFS_CONTROL_QUIESCE = 17` (PM-only VFS control command):**
  - Marks VFS `quiescing = true` so subsequent mutating user calls fail with
    `MICROS_VFS_RESULT_READ_ONLY` (`EROFS`) if any race occurs.
  - Drains console output via TTY (`MICROS_VFS_TTY_DRAIN`) when TTY is bound.
  - On MFS root (`state->mfs_root == true`), releases remaining active user
    process/open-file/vnode references cleanly and issues `MICROS_VFS_RAMFS_UNMOUNT`
    -> `MICROS_MFS_MESSAGE_UNMOUNT`, which commits the journal, marks the
    superblock `MICROS_MFS_STATE_CLEAN`, and flushes `BLK` (`MICROS_BLK_MESSAGE_FLUSH`)
    so the next cold boot mounts cleanly without dirty recovery.
  - On RAMFS root (`!state->mfs_root`), locks mutating operations read-only
    (`EROFS`), drains TTY, and replies `MICROS_VFS_CONTROL_RESULT_OK`.
- **`MICROS_VFS_MESSAGE_SYNC` (`0x00040029`, application-callable `sync()`):**
  - On MFS root, invokes whole-volume `MICROS_VFS_RAMFS_FSYNC` (`node = 0` ->
    `mfs_fsync` -> `commit_volume(false)` + `BLK_FLUSH`).
  - On RAMFS root, succeeds cleanly as a no-op.

### 3. RS Ordered Service Quiesce (`MICROS_RS_MESSAGE_SHUTDOWN` = `0x0008000a`)

- Authorized strictly to `state->admin_endpoint` (all other peers receive
  `MICROS_RS_RESULT_ACCESS`).
- Sets `state->shutting_down = true` so `UP`, `READY`, `CRASH_REPORT`, and
  heartbeat recovery never restart services during shutdown
  (`MICROS_RS_RESULT_STATE`).
- Stops all active managed services in **reverse dependency order** (stopping
  services with no active dependent subscribers first, with deterministic
  reverse-slot fallback if a subscriber cycle exists), calling `sched_stop`,
  `ds_purge_owner`, `ds_unpublish`, and `rs_notify_dependencies(..., DOWN)` for
  each service, and returns the stopped-service count in the reply.

### 4. PM Shutdown Coordinator (`MICROS_PM_MESSAGE_SHUTDOWN` = `0x0001001f`)

- **Request Wire Format:**
  - `payload[0..3]`: `MICROS_PM_PROTOCOL_VERSION` (1)
  - `payload[4..7]`: `action` (`POWEROFF = 1`, `REBOOT = 2`, `HALT = 3`)
  - `payload[8..11]`: `flags` (`MICROS_PM_SHUTDOWN_FLAG_IMMEDIATE = 0x1`)
  - `payload[12..15]`: `grace_ms` (`0` uses default `200` ms; max `5000` ms)
  - `payload[16..47]`: must be zero.
- **Authorization & Validation:**
  - Requires active `RUNNING` caller (`MICROS_PM_RESULT_CALLER` otherwise).
  - Requires `caller->euid == MICROS_CRED_UID_ROOT` (`0`); non-root callers
    receive `MICROS_PM_RESULT_ACCESS` (`EPERM`) with zero side effects.
  - Rejects duplicate concurrent shutdown requests with `MICROS_PM_RESULT_BUSY`
    (`EBUSY`).
  - Rejects invalid `action`, unknown `flags`, `grace_ms > 5000`, or nonzero
    reserved bytes with `MICROS_PM_RESULT_MALFORMED` (`EINVAL`).
- **Non-Blocking State Machine (stored in `struct micros_pm_coordinator`):**
  1. `GRACE_TERM` (when `!(flags & IMMEDIATE)`): holds the caller's reply token
     (so `reboot()` never returns on success), posts `SIGTERM` to every
     `RUNNING` non-reaper, non-caller process, and arms PM's hardware timer for
     `now_ns + grace_ms * 1000000ULL`. If no non-reaper/non-caller processes
     remain running (either initially or as soon as the last one exits), PM
     immediately advances to `QUIESCE_SERVICES` without waiting for the full
     timeout.
  2. `FORCE_KILL` (on grace deadline expiry or immediately under `IMMEDIATE`):
     force-terminates every remaining `RUNNING` non-reaper, non-caller process
     with `SIGKILL` (including processes that catch/ignore `SIGTERM`, are
     job-control stopped, or are ptrace-stopped), then advances to
     `QUIESCE_SERVICES`.
  3. `QUIESCE_SERVICES`: sends `MICROS_VFS_CONTROL_QUIESCE` to VFS (recording
     any VFS quiesce failure without aborting an already-committed teardown so
     the system never stalls in a half-dead state with zero user processes),
     then calls `MICROS_PM_CONTROL_SHUTDOWN(action)`.

### 5. Public POSIX/BSD Interface

- `include/posix/sys/reboot.h`: defines `RB_AUTOBOOT`, `RB_POWER_OFF`,
  `RB_HALT_SYSTEM`, `RB_NOSYNC`, and `int reboot(int howto);` (implemented in
  `lib/posix/posix_reboot.c` over `micros_application_shutdown()`).
- `include/posix/unistd.h`: declares `void sync(void);` (implemented over
  `micros_application_sync()`).

## Consequences

- Kernel stays free of credential, process, timeout, and filesystem policy.
- `struct micros_pm_table` does not grow; shutdown state lives in
  `struct micros_pm_coordinator`, keeping `micros-pm-service.elf` within its
  32-page resident limit.
- Existing test-only kernel shutdown hooks (`shell_test_report.c`, etc.) remain
  untouched for existing baseline-equality tests, while `test-qemu-shutdown`
  exercises the complete production shutdown and live OpenSBI cold-reboot path.

## Verification

- Native host tests (ASan/UBSan): `pm-lifecycle` (`PM_CONTROL_SHUTDOWN`
  preflight/post-seal/mode validation), `vfs-core` / `vfs-service-core` /
  `vfs-mfs` (`VFS_CONTROL_QUIESCE`, `VFS_MESSAGE_SYNC`, MFS clean unmount with
  zero dirty recovery on remount), `rs-core` (`RS_MESSAGE_SHUTDOWN` reverse
  dependency order, admin auth, restart suppression), `pm-coordinator` (non-root
  `EPERM`, `EINVAL`, `EBUSY`, `SIGTERM` grace exit, timeout `SIGKILL`
  escalation, `IMMEDIATE`, VFS quiesce + failure policy), `application-client`,
  and `posix-libc`.
- RISC-V64 QEMU end-to-end gate (`test-qemu-shutdown`): verifies non-root
  `EPERM`, invalid `EINVAL`, graceful `SIGTERM` handler exit, `SIG_IGN` grace
  timer -> `SIGKILL` escalation, `sync()`, VFS quiesce, `RB_POWER_OFF`
  (`SBI_RESET_TYPE_SHUTDOWN`), and live `RB_AUTOBOOT` (`SBI_RESET_TYPE_COLD_REBOOT`
  rebooting QEMU through OpenSBI a second time).
